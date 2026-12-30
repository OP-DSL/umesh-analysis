//===- LoopAccessAnalysis.cpp - Intraprocedural HLFIR loop & array analysis ===//

#include "FUA/Analysis/LoopAccessAnalysis.h"
#include "FUA/Analysis/UpdatePattern.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/Math/IR/Math.h"
#include "mlir/IR/Builders.h"
#include "mlir/Pass/Pass.h"

#include <algorithm>
#include <map>
#include <cmath>
#include <set>
#include <unordered_set>

namespace fua {

namespace {

constexpr int64_t kMaxSmallFixedArity = 16;

// Merge two AccessModes conservatively (read + write -> rw; read + inc -> rw;
// inc + inc -> inc).
mlir::op2map::AccessMode mergeAccessModes(mlir::op2map::AccessMode a,
                                          mlir::op2map::AccessMode b) {
  using M = mlir::op2map::AccessMode;
  if (a == b)
    return a;
  if (a == M::unknown)
    return b;
  if (b == M::unknown)
    return a;
  // Loads that only feed `x = x + ...` are dropped before they get here, so a
  // read next to an inc/min/max is a genuine read and the pair is a conflict.
  if (a == M::argmin || b == M::argmin)
    return M::argmin;
  if (a == M::argmax || b == M::argmax)
    return M::argmax;
  if ((a == M::read && b == M::write) || (a == M::write && b == M::read))
    return M::rw;
  if (a == M::rw || b == M::rw)
    return M::rw;
  return M::rw;
}

bool isKnownPureIntrinsicOrMath(llvm::StringRef sym) {
  if (sym.starts_with("llvm.") || sym.starts_with("_FortranAMath") ||
      sym.starts_with("sin") || sym.starts_with("cos") ||
      sym.starts_with("sqrt") || sym.starts_with("exp") ||
      sym.starts_with("log") || sym.starts_with("atan") ||
      sym.starts_with("pow") || sym.starts_with("fabs") ||
      sym.starts_with("floor") || sym.starts_with("ceil"))
    return true;
  return false;
}

bool isKnownIgnorableRuntimeCall(llvm::StringRef sym) {
  // Pure helper runtime calls (bounds/shape queries, char trims, etc.)
  return sym.starts_with("_FortranAAdjust") ||
         sym.starts_with("_FortranAIndex") ||
         sym.starts_with("_FortranAScan") ||
         sym.starts_with("_FortranAVerify") ||
         sym.starts_with("_FortranAAllocatableSetBounds") ||
         sym.starts_with("_FortranAIsContiguous");
}

void addIssueUnique(std::vector<DiagnosticItem> &issues,
                    DiagnosticItem item) {
  for (const auto &ex : issues) {
    if (ex.code == item.code && ex.detail == item.detail)
      return;
  }
  issues.push_back(std::move(item));
}

// Local symbolic evaluation context for analyzing a loop nest.
class LoopBodyAnalyzer {
public:
  LoopBodyAnalyzer(const FunctionInventory &inv,
                   const LoopAnalysisOptions &opts, AnalyzedLoop &result,
                   int primaryLoopId)
      : inv_(inv), opts_(opts), result_(result), primaryLoopId_(primaryLoopId) {}

  void bindIV(mlir::Value ssaVal, ExprPtr ivExpr) {
    if (ssaVal)
      ssaEnv_[ssaVal.getAsOpaquePointer()] = ivExpr;
  }

  void bindSlot(mlir::Value slotVal, ExprPtr expr) {
    if (slotVal)
      slotEnv_[slotVal.getAsOpaquePointer()] = expr;
  }

  void setSkippedNestedLoops(
      const std::unordered_set<mlir::Operation *> *skipped) {
    skipNested_ = skipped;
  }

  // Accesses are merged per (array, map chain). Two entries for one array, or a
  // read next to an indirect increment, still mean that iterations interact.
  void addCrossAccessConflicts() {
    using M = mlir::op2map::AccessMode;
    auto alreadyReported = [&](const std::string &name) {
      for (const auto &iss : result_.issues)
        if ((iss.code == diag::E_INDIRECT_WRITE_CONFLICT ||
             iss.code == diag::E_INDIRECT_RW_CONFLICT ||
             iss.code == diag::E_PERMUTATION_INDIRECT_WRITE ||
             iss.code == diag::E_LOOP_CARRIED_DEP ||
             iss.code == diag::E_STENCIL_SHIFTED_INDEX) &&
            iss.detail.find("'" + name + "'") != std::string::npos)
          return true;
      return false;
    };
    auto isArray = [](const AnalyzedAccess &a) {
      return a.targetKind == "dat" ||
             (a.targetKind == "global" && (a.rank > 0 || a.isAssumedSize));
    };
    const auto &acc = result_.accesses;
    for (size_t i = 0; i < acc.size(); ++i) {
      if (!isArray(acc[i]) || alreadyReported(acc[i].targetName))
        continue;
      if (acc[i].indirectionDepth >= 1 && acc[i].mode == M::rw) {
        addIssueUnique(result_.issues,
                       {diag::E_INDIRECT_RW_CONFLICT, DiagnosticSeverity::Error,
                        "Indirectly incremented array '" + acc[i].targetName +
                            "' is also read in the loop (order dependent)",
                        "hlfir.assign"});
        continue;
      }
      for (size_t j = 0; j < acc.size(); ++j) {
        if (i == j || !isArray(acc[j]) ||
            acc[i].targetKey != acc[j].targetKey ||
            !sameInstance(acc[i], acc[j]) || acc[i].mode == M::read)
          continue;
        bool commuting = acc[i].mode == acc[j].mode &&
                         (acc[i].mode == M::inc || acc[i].mode == M::min ||
                          acc[i].mode == M::max);
        if (commuting)
          continue;
        addIssueUnique(
            result_.issues,
            {diag::E_INDIRECT_RW_CONFLICT, DiagnosticSeverity::Error,
             "Array '" + acc[i].targetName +
                 "' is updated and also accessed through a different index "
                 "path in the loop",
             "hlfir.assign"});
        break;
      }
    }
  }

  // Components are keyed by type, so `u % n` and `v % n` share a key although
  // they are different arrays.
  static bool sameInstance(const AnalyzedAccess &a, const AnalyzedAccess &b) {
    return a.targetName == b.targetName ||
           !llvm::StringRef(a.targetKey).starts_with("component:");
  }

  void markIVSlot(mlir::Value slotVal, int loopId) {
    if (slotVal)
      ivSlots_[slotVal.getAsOpaquePointer()] = loopId;
  }

  // Evaluate an SSA integer/index expression into a SymbolicExpr.
  ExprPtr evalVal(mlir::Value v, int depth = 0) {
    if (!v || depth > 24)
      return SymbolicExpr::makeUnknown("eval_depth");
    if (auto it = ssaEnv_.find(v.getAsOpaquePointer()); it != ssaEnv_.end())
      return it->second;
    if (auto c = tryEvalConstInt(v))
      return SymbolicExpr::makeConst(*c);

    mlir::Operation *def = v.getDefiningOp();
    if (!def) {
      if (const auto *var = inv_.lookupVar(v)) {
        auto mapped = remapScalar(var->canonicalKey, var->shortName);
        return mapped;
      }
      return SymbolicExpr::makeUnknown("block_arg");
    }

    if (auto conv = llvm::dyn_cast<fir::ConvertOp>(def))
      return evalVal(conv.getValue(), depth + 1);
    if (auto nr = llvm::dyn_cast<hlfir::NoReassocOp>(def))
      return evalVal(nr.getVal(), depth + 1);
    if (auto ext = llvm::dyn_cast<mlir::arith::ExtSIOp>(def))
      return evalVal(ext.getIn(), depth + 1);
    if (auto trunc = llvm::dyn_cast<mlir::arith::TruncIOp>(def))
      return evalVal(trunc.getIn(), depth + 1);
    if (auto ic = llvm::dyn_cast<mlir::arith::IndexCastOp>(def))
      return evalVal(ic.getIn(), depth + 1);

    // Flang shape non-negative clamp select
    if (auto sel = llvm::dyn_cast<mlir::arith::SelectOp>(def)) {
      if (auto cmp = sel.getCondition().getDefiningOp<mlir::arith::CmpIOp>()) {
        if (cmp.getPredicate() == mlir::arith::CmpIPredicate::sgt &&
            sel.getTrueValue() == cmp.getLhs()) {
          auto rhsC = tryEvalConstInt(cmp.getRhs());
          auto falseC = tryEvalConstInt(sel.getFalseValue());
          if (rhsC && *rhsC == 0 && falseC && *falseC == 0)
            return evalVal(cmp.getLhs(), depth + 1);
        }
      }
    }

    if (auto add = llvm::dyn_cast<mlir::arith::AddIOp>(def))
      return SymbolicExpr::add(evalVal(add.getLhs(), depth + 1),
                               evalVal(add.getRhs(), depth + 1));
    if (auto sub = llvm::dyn_cast<mlir::arith::SubIOp>(def))
      return SymbolicExpr::sub(evalVal(sub.getLhs(), depth + 1),
                               evalVal(sub.getRhs(), depth + 1));
    if (auto mul = llvm::dyn_cast<mlir::arith::MulIOp>(def))
      return SymbolicExpr::mul(evalVal(mul.getLhs(), depth + 1),
                               evalVal(mul.getRhs(), depth + 1));
    if (auto div = llvm::dyn_cast<mlir::arith::DivSIOp>(def))
      return SymbolicExpr::makeBinary(BinaryOp::Div,
                                      evalVal(div.getLhs(), depth + 1),
                                      evalVal(div.getRhs(), depth + 1));
    if (auto rem = llvm::dyn_cast<mlir::arith::RemSIOp>(def))
      return SymbolicExpr::makeBinary(BinaryOp::Mod,
                                      evalVal(rem.getLhs(), depth + 1),
                                      evalVal(rem.getRhs(), depth + 1));
    if (auto absOp = llvm::dyn_cast<mlir::math::AbsIOp>(def))
      return SymbolicExpr::makeBinary(BinaryOp::Abs,
                                      evalVal(absOp.getOperand(), depth + 1));
    if (auto minOp = llvm::dyn_cast<mlir::arith::MinSIOp>(def))
      return SymbolicExpr::makeBinary(BinaryOp::Min,
                                      evalVal(minOp.getLhs(), depth + 1),
                                      evalVal(minOp.getRhs(), depth + 1));
    if (auto maxOp = llvm::dyn_cast<mlir::arith::MaxSIOp>(def))
      return SymbolicExpr::makeBinary(BinaryOp::Max,
                                      evalVal(maxOp.getLhs(), depth + 1),
                                      evalVal(maxOp.getRhs(), depth + 1));

    if (auto ld = llvm::dyn_cast<fir::LoadOp>(def)) {
      mlir::Value addr = ld.getMemref();
      // Check local scalar slot environment first!
      if (auto it = slotEnv_.find(addr.getAsOpaquePointer());
          it != slotEnv_.end())
        return it->second;
      // Check array element read via hlfir.designate!
      if (auto des = addr.getDefiningOp<hlfir::DesignateOp>()) {
        if (!des.getIndices().empty()) {
          auto baseInfo = resolveDesignateBase(des);
          if (baseInfo.has_value()) {
            std::vector<ExprPtr> subs = evalDesignateSubscripts(des, depth + 1);
            return SymbolicExpr::makeArrayRead(baseInfo->key, baseInfo->name,
                                               std::move(subs));
          }
        }
        // Derived-type component scalar load (e.g. sizes%nel)
        return evalExtentExpr(v, inv_, depth + 1);
      }
      if (const auto *var = inv_.lookupVar(addr))
        return remapScalar(var->canonicalKey, var->shortName);
      return evalExtentExpr(v, inv_, depth + 1);
    }

    return SymbolicExpr::makeUnknown(def->getName().getStringRef().str());
  }

  void analyzeDoLoopRegion(fir::DoLoopOp doLoop, int loopId,
                           bool isPrimaryLoop, int blockDepth = 0) {
    if (!doLoop || doLoop.getRegion().empty() || blockDepth > 128)
      return;
    mlir::Block &body = doLoop.getRegion().front();

    // Register loop IV SSA value + iter_args + Flang stack-slot store.
    ExprPtr ivExpr;
    auto lbC = tryEvalConstInt(doLoop.getLowerBound());
    auto ubC = tryEvalConstInt(doLoop.getUpperBound());
    bool isFixedSmall =
        !isPrimaryLoop && lbC && ubC && (*ubC >= *lbC) &&
        ((*ubC - *lbC + 1) <= kMaxSmallFixedArity);

    std::string ivName = isPrimaryLoop ? "iv" : ("k" + std::to_string(loopId));
    mlir::Value ivSlot = nullptr;

    // Look at the first ops in the body for Flang's `fir.store %iterArg to %ivSlot`.
    mlir::Value iterArg =
        doLoop.getRegionIterArgs().empty() ? mlir::Value()
                                           : doLoop.getRegionIterArgs().front();
    for (mlir::Operation &op : body) {
      if (auto st = llvm::dyn_cast<fir::StoreOp>(&op)) {
        if (st.getValue() == iterArg || st.getValue() == doLoop.getInductionVar()) {
          ivSlot = st.getMemref();
          if (const auto *var = inv_.lookupVar(ivSlot))
            ivName = var->shortName;
          break;
        }
      }
      // Only check top of block before control flow
      if (op.getNumRegions() > 0)
        break;
    }

    ivExpr = SymbolicExpr::makeLoopIV(loopId, ivName, isFixedSmall,
                                      lbC.value_or(1), ubC.value_or(-1));
    bindIV(doLoop.getInductionVar(), ivExpr);
    if (iterArg)
      bindIV(iterArg, ivExpr);
    if (ivSlot) {
      bindSlot(ivSlot, ivExpr);
      markIVSlot(ivSlot, loopId);
    }

    // Pre-scan local scalar slots in primary loop to identify loop-carried scalars vs reductions.
    if (isPrimaryLoop)
      detectLoopCarriedScalars(doLoop.getRegion());

    // Walk operations in body.
    analyzeBlockOps(body, loopId, /*stopBefore=*/nullptr, blockDepth);
  }

  void analyzeBlockOps(mlir::Block &block, int currentLoopId,
                       mlir::Operation *stopBefore = nullptr,
                       int blockDepth = 0) {
    if (blockDepth > 128)
      return;
    for (mlir::Operation &op : block) {
      if (&op == stopBefore)
        break;
      if (!op.isRegistered()) {
        addIssueUnique(result_.issues,
                       {diag::E_UNSUPPORTED_HLFIR_OP,
                        DiagnosticSeverity::Warning,
                        "Unregistered op: " + op.getName().getStringRef().str(),
                        op.getName().getStringRef().str()});
        continue;
      }

      // Nested fir.do_loop
      if (auto nestedLoop = llvm::dyn_cast<fir::DoLoopOp>(&op)) {
        handleNestedDoLoop(nestedLoop, currentLoopId, blockDepth + 1);
        continue;
      }

      // fir.if (check for guarded reductions / argmin / argmax / early cycle)
      if (auto ifOp = llvm::dyn_cast<fir::IfOp>(&op)) {
        handleIfOp(ifOp, currentLoopId, blockDepth + 1);
        continue;
      }

      // Local scalar writes: update scalar forwarding env
      if (auto st = llvm::dyn_cast<fir::StoreOp>(&op)) {
        handleScalarOrArrayWrite(st.getMemref(), st.getValue(), &op);
        continue;
      }
      if (auto asgn = llvm::dyn_cast<hlfir::AssignOp>(&op)) {
        handleAssignOp(asgn);
        continue;
      }

      // Array element reads via fir.load of hlfir.designate
      if (auto ld = llvm::dyn_cast<fir::LoadOp>(&op)) {
        if (auto des = ld.getMemref().getDefiningOp<hlfir::DesignateOp>()) {
          // The load of `x` in `x = x + ...` belongs to the increment.
          if (!des.getIndices().empty() && !findConsumingUpdate(&op) &&
              !isGuardedExtremumLoad(&op))
            recordDesignateAccess(des, mlir::op2map::AccessMode::read, &op);
        }
        continue;
      }

      // Whole-array operations inside the loop (e.g. cnfx(1:4, iel) = ..., hlfir.elemental, hlfir.minval)
      if (auto elem = llvm::dyn_cast<hlfir::ElementalOp>(&op)) {
        if (mlir::Block *eb = elem.getBody())
          analyzeBlockOps(*eb, currentLoopId, /*stopBefore=*/nullptr,
                          blockDepth + 1);
        continue;
      }

      // Transformational intrinsics (dot_product, matmul, sum, maxval, ...).
      if (llvm::isa<hlfir::DotProductOp, hlfir::MatmulOp,
                    hlfir::MatmulTransposeOp, hlfir::TransposeOp, hlfir::SumOp,
                    hlfir::ProductOp, hlfir::MinvalOp, hlfir::MaxvalOp,
                    hlfir::MinlocOp, hlfir::MaxlocOp, hlfir::CountOp,
                    hlfir::AnyOp, hlfir::AllOp, hlfir::CShiftOp,
                    hlfir::EOShiftOp, hlfir::ReshapeOp, hlfir::AsExprOp>(&op)) {
        for (mlir::Value operand : op.getOperands())
          recordArrayOperandRead(operand, &op);
        continue;
      }

      // Calls inside loop body
      if (auto call = llvm::dyn_cast<fir::CallOp>(&op)) {
        handleCallInsideLoop(
            &op,
            call.getCalleeAttr()
                ? call.getCalleeAttr().getRootReference().str()
                : "",
            !call.getCalleeAttr(),
            llvm::SmallVector<mlir::Value>(call.getArgs().begin(),
                                           call.getArgs().end()));
        continue;
      }
      if (auto fcall = llvm::dyn_cast<mlir::func::CallOp>(&op)) {
        handleCallInsideLoop(
            &op, fcall.getCallee().str(), false,
            llvm::SmallVector<mlir::Value>(fcall.getOperands().begin(),
                                           fcall.getOperands().end()));
        continue;
      }

      if (auto disp = llvm::dyn_cast<fir::DispatchOp>(&op)) {
        addIssueUnique(result_.issues,
                       {diag::E_INDIRECT_PROC_PTR_CALL,
                        DiagnosticSeverity::Error,
                        "Type-bound call '" + disp.getMethod().str() +
                            "' with several possible targets inside loop",
                        "fir.dispatch"});
        continue;
      }

      // `minval(f(x(:, i)))`: the result of f is built in a nested region.
      if (auto mem = llvm::dyn_cast<hlfir::EvaluateInMemoryOp>(&op)) {
        for (mlir::Block &blk : mem.getBody())
          analyzeBlockOps(blk, currentLoopId, /*stopBefore=*/nullptr,
                          blockDepth + 1);
        continue;
      }

      // Early return inside loop
      if (llvm::isa<mlir::func::ReturnOp>(&op)) {
        addIssueUnique(result_.issues,
                       {diag::E_EARLY_EXIT_OR_RETURN, DiagnosticSeverity::Error,
                        "Early return inside loop body", "func.return"});
        continue;
      }

      // Non-temporary heap allocation inside loop
      if (auto alloc = llvm::dyn_cast<fir::AllocMemOp>(&op)) {
        auto uniq = alloc.getUniqName();
        if (!uniq || !uniq->starts_with(".tmp")) {
          addIssueUnique(result_.issues,
                         {diag::E_DYNAMIC_ALLOC_IN_LOOP,
                          DiagnosticSeverity::Error,
                          "Dynamic allocation inside loop", "fir.allocmem"});
        }
        continue;
      }
    }
  }

  // Called for standalone whole-array ops outside explicit DO loops.
  void analyzeWholeArrayOp(mlir::Operation *op) {
    if (auto asgn = llvm::dyn_cast<hlfir::AssignOp>(op)) {
      // LHS array write
      recordWholeArrayTarget(asgn.getLhs(), mlir::op2map::AccessMode::write, op);
      // Inspect RHS for array reads / elemental / vector subscripts
      inspectWholeArrayRHS(asgn.getRhs(), op);
    } else if (auto elem = llvm::dyn_cast<hlfir::ElementalOp>(op)) {
      if (mlir::Block *eb = elem.getBody())
        analyzeBlockOps(*eb, primaryLoopId_);
    } else if (llvm::isa<hlfir::SumOp, hlfir::MinvalOp, hlfir::MaxvalOp,
                         hlfir::CountOp, hlfir::AnyOp, hlfir::AllOp,
                         hlfir::ProductOp>(op)) {
      if (op->getNumOperands() > 0)
        recordWholeArrayTarget(op->getOperand(0), mlir::op2map::AccessMode::read,
                               op);
      // Record scalar global reduction output
      AnalyzedAccess red;
      red.targetKey = "reduction_result:" + op->getName().getStringRef().str();
      red.targetName = op->getName().getStringRef().str();
      red.targetKind = "global";
      red.mode = llvm::isa<hlfir::MinvalOp>(op)
                     ? mlir::op2map::AccessMode::min
                 : llvm::isa<hlfir::MaxvalOp>(op)
                     ? mlir::op2map::AccessMode::max
                     : mlir::op2map::AccessMode::inc;
      mergeOrInsertAccess(std::move(red));
    } else if (auto whereOp = llvm::dyn_cast<hlfir::WhereOp>(op)) {
      for (mlir::Region &reg : whereOp->getRegions()) {
        for (mlir::Block &blk : reg)
          analyzeBlockOps(blk, primaryLoopId_);
      }
    }
  }

private:
  struct BaseArrayRef {
    std::string key;
    std::string name;
    std::string localExpr;
    int dummyArgIdx = -1;
    bool isGlobal = false;
    bool isLocalArray = false;
    bool isOptional = false;
    bool isAssumedSize = false;
    ArrayTypeInfo typeInfo;
    std::vector<ExprPtr> declaredExtents;
  };

  static int computeElemBytes(mlir::Type ty) {
    if (!ty)
      return 0;
    if (ty.isF64())
      return 8;
    if (ty.isF32())
      return 4;
    if (ty.isF16() || ty.isBF16())
      return 2;
    if (ty.isF128())
      return 16;
    if (auto ity = llvm::dyn_cast<mlir::IntegerType>(ty))
      return static_cast<int>((ity.getWidth() + 7) / 8);
    if (auto lty = llvm::dyn_cast<fir::LogicalType>(ty))
      return static_cast<int>(lty.getFKind());
    if (auto cty = llvm::dyn_cast<mlir::ComplexType>(ty))
      return 2 * computeElemBytes(cty.getElementType());
    return 0;
  }

  static void populateAccessMetadata(const BaseArrayRef &base,
                                     AnalyzedAccess &acc) {
    acc.localExpr = base.localExpr;
    acc.elementType = base.typeInfo.elementType;
    acc.elemBytes = computeElemBytes(base.typeInfo.elementType);
    acc.rank = static_cast<int>(base.typeInfo.staticShape.size());
    acc.isInteger = base.typeInfo.elementType &&
                    llvm::isa<mlir::IntegerType>(base.typeInfo.elementType);
    acc.isAllocatable = base.typeInfo.isAllocatable;
    acc.isPointer = base.typeInfo.isPointer;
    acc.isOptional = base.isOptional;
    acc.isAssumedSize = base.isAssumedSize;
    acc.isGlobal = base.isGlobal;
  }

  // Build an in-scope Fortran expression for `val` in the enclosing procedure
  // (without dereferencing local pointer aliases or applying interprocedural remaps).
  std::string buildLocalFortranExpr(mlir::Value val) const {
    if (!val)
      return "";
    if (const auto *directVar = inv_.lookupVar(val))
      return directVar->shortName;
    mlir::Value cur = unwrapHLFIRValue(val);
    if (!cur)
      return "";
    if (const auto *curVar = inv_.lookupVar(cur))
      return curVar->shortName;

    bool curIsArray = inspectFortranType(cur.getType()).isArray;
    std::vector<std::string> fields;
    mlir::Value walk = cur;
    int guard = 0;
    while (walk && guard++ < 12) {
      if (const auto *v = inv_.lookupVar(walk)) {
        // Fortran C618 (Intel #6159): a component cannot be an array if the
        // encompassing structure is also an array (`sendbuf(p)%buf` cannot be
        // written as standalone `sendbuf%buf`).
        if (!fields.empty() && v->typeInfo.isArray && curIsArray)
          return "";
        std::reverse(fields.begin(), fields.end());
        std::string out = v->shortName;
        for (const auto &f : fields)
          out += "%" + f;
        return out;
      }
      if (auto d = walk.getDefiningOp<hlfir::DesignateOp>()) {
        if (!fields.empty() && !d.getIndices().empty())
          return "";
        if (d.getComponent().has_value())
          fields.push_back(d.getComponent()->str());
        walk = unwrapHLFIRValue(d.getMemref());
        continue;
      }
      break;
    }
    return "";
  }

  ExprPtr remapScalar(const std::string &key, const std::string &name) const {
    if (auto it = opts_.scalarBindings.find(key);
        it != opts_.scalarBindings.end())
      return it->second;
    std::string outKey = key;
    std::string outName = name;
    if (auto it = opts_.varKeyRemap.find(key); it != opts_.varKeyRemap.end())
      outKey = it->second;
    if (auto it = opts_.varNameRemap.find(key); it != opts_.varNameRemap.end())
      outName = it->second;
    return SymbolicExpr::makeScalar(outKey, outName);
  }

  std::optional<BaseArrayRef> resolveArrayValue(mlir::Value val,
                                                int depth = 0) const {
    if (!val || depth > 12)
      return std::nullopt;
    // Preserve the local in-scope Fortran expression before following local pointer alias.
    mlir::Value resolved = inv_.resolveLocalPointer(val);
    if (resolved && resolved != val) {
      auto sub = resolveArrayValue(resolved, depth + 1);
      if (sub) {
        std::string le = buildLocalFortranExpr(val);
        if (!le.empty()) {
          sub->localExpr = le;
          const DeclaredVarInfo *pv = inv_.lookupVar(val);
          if (!pv)
            pv = inv_.lookupVar(unwrapHLFIRValue(val));
          if (pv) {
            sub->typeInfo.isPointer = pv->isPointer;
            sub->typeInfo.isAllocatable = pv->isAllocatable;
            sub->isOptional = pv->isOptional;
            sub->isAssumedSize = pv->isAssumedSize;
          }
        }
      }
      return sub;
    }

    mlir::Value cur = unwrapHLFIRValue(val);
    if (!cur)
      return std::nullopt;
    if (cur != val) {
      mlir::Value curResolved = inv_.resolveLocalPointer(cur);
      if (curResolved && curResolved != cur)
        return resolveArrayValue(curResolved, depth + 1);
    }
    // Unwrap nested slice hlfir.designate (e.g. inside hlfir.elemental indexing `elarray(:, iel)`).
    if (auto des = cur.getDefiningOp<hlfir::DesignateOp>()) {
      if (!des.getIndices().empty() && !des.getComponent().has_value())
        return resolveArrayValue(des.getMemref(), depth + 1);
    }
    // Check component designation of array component: e.g. hydro%kappareg or Grid%faces_c
    if (auto des = cur.getDefiningOp<hlfir::DesignateOp>()) {
      if (des.getComponent().has_value() && des.getIndices().empty()) {
        std::vector<std::string> path;
        mlir::Value root = cur;
        std::string stoppedPtrRecType;
        int guard = 0;
        while (root && guard++ < 12) {
          mlir::Value pr = inv_.resolveLocalPointer(root);
          if (pr && pr != root) {
            root = pr;
            continue;
          }
          if (auto d = root.getDefiningOp<hlfir::DesignateOp>()) {
            if (d.getComponent().has_value())
              path.push_back(d.getComponent()->str());
            // If `d`'s memref was loaded from a pointer-to-derived-type component
            // (e.g., `Flow % pnt_grid % faces_c` where `pnt_grid` is `type(Grid_Type), pointer`),
            // stop at the pointed-to Grid_Type so all pointers to the shared Grid unify!
            mlir::Value rawMem = d.getMemref();
            if (auto ptrLd = rawMem.getDefiningOp<fir::LoadOp>()) {
              auto ptrMemInfo = inspectFortranType(ptrLd.getMemref().getType());
              if (ptrMemInfo.isPointer && ptrMemInfo.isDerivedType &&
                  !ptrMemInfo.derivedTypeName.empty()) {
                mlir::Value ptrSrc = unwrapHLFIRValue(ptrLd.getMemref());
                if (auto pDes = ptrSrc.getDefiningOp<hlfir::DesignateOp>();
                    pDes && pDes.getComponent().has_value()) {
                  stoppedPtrRecType = ptrMemInfo.derivedTypeName;
                  break;
                }
              }
            }
            root = unwrapHLFIRValue(rawMem);
            continue;
          }
          break;
        }
        std::reverse(path.begin(), path.end());
        BaseArrayRef ref;
        ref.typeInfo = inspectFortranType(des.getType());
        ref.localExpr = buildLocalFortranExpr(val);
        std::string origVarKey;
        if (!stoppedPtrRecType.empty()) {
          ref.key = "component:" + stoppedPtrRecType;
          std::string shortRec = demangleFlangSymbol(stoppedPtrRecType);
          auto sep = shortRec.rfind("::");
          if (sep != std::string::npos)
            shortRec = shortRec.substr(sep + 2);
          ref.name = shortRec;
        } else if (const auto *baseVar = inv_.lookupVar(root)) {
          origVarKey = baseVar->canonicalKey;
          ref.name = baseVar->shortName;
          ref.dummyArgIdx = baseVar->dummyArgIdx;
          ref.isGlobal = baseVar->isGlobal;
          // Canonicalize non-global derived-type component keys by root RecordType
          // so `Grid % faces_c` unifies across all procedures regardless of dummy arg name!
          if (!baseVar->isGlobal && baseVar->typeInfo.isDerivedType &&
              !baseVar->typeInfo.derivedTypeName.empty()) {
            ref.key = "component:" + baseVar->typeInfo.derivedTypeName;
          } else {
            ref.key = baseVar->canonicalKey;
          }
        }
        // Check if the root variable itself was remapped by InterproceduralBinding
        std::string rootRemappedKey;
        if (!origVarKey.empty()) {
          if (auto it = opts_.varKeyRemap.find(origVarKey);
              it != opts_.varKeyRemap.end())
            rootRemappedKey = it->second;
        }
        if (!rootRemappedKey.empty())
          ref.key = rootRemappedKey;

        for (const auto &f : path) {
          if (!ref.key.empty())
            ref.key += "%";
          ref.key += f;
          if (!ref.name.empty())
            ref.name += "%";
          ref.name += f;
        }
        if (auto it = opts_.varKeyRemap.find(ref.key);
            it != opts_.varKeyRemap.end())
          ref.key = it->second;
        if (auto it = opts_.varNameRemap.find(ref.key);
            it != opts_.varNameRemap.end())
          ref.name = it->second;
        return ref;
      }
    }

    const DeclaredVarInfo *var = inv_.lookupVar(val);
    if (!var)
      var = inv_.lookupVar(cur);
    if (!var)
      return std::nullopt;
    if (!var->typeInfo.isArray)
      return std::nullopt;

    BaseArrayRef ref;
    ref.key = var->canonicalKey;
    ref.name = var->shortName;
    ref.localExpr = var->shortName;
    ref.dummyArgIdx = var->dummyArgIdx;
    ref.isGlobal = var->isGlobal;
    ref.isLocalArray = (!var->isGlobal && var->dummyArgIdx < 0);
    ref.isOptional = var->isOptional;
    ref.isAssumedSize = var->isAssumedSize;
    ref.typeInfo = var->typeInfo;
    ref.typeInfo.isAllocatable = ref.typeInfo.isAllocatable || var->isAllocatable;
    ref.typeInfo.isPointer = ref.typeInfo.isPointer || var->isPointer;
    ref.declaredExtents = var->declaredExtents;

    if (auto it = opts_.varKeyRemap.find(ref.key);
        it != opts_.varKeyRemap.end())
      ref.key = it->second;
    if (auto it = opts_.varNameRemap.find(var->canonicalKey);
        it != opts_.varNameRemap.end())
      ref.name = it->second;
    return ref;
  }

  std::optional<BaseArrayRef> resolveDesignateBase(hlfir::DesignateOp des) const {
    return resolveArrayValue(des.getMemref());
  }

  std::vector<ExprPtr> evalDesignateSubscripts(hlfir::DesignateOp des,
                                               int depth = 0) {
    if (!des || depth > 16)
      return {};
    // If designating an element of a parent slice designate (e.g. inside hlfir.elemental
    // operating on `elarray(:, imxel(imx))`), substitute element indices into parent's triplet slots!
    mlir::Value parentVal = unwrapHLFIRValue(des.getMemref());
    if (auto parentDes =
            parentVal ? parentVal.getDefiningOp<hlfir::DesignateOp>()
                      : hlfir::DesignateOp()) {
      if (!parentDes.getIndices().empty() && !parentDes.getComponent().has_value()) {
        std::vector<ExprPtr> parentSubs =
            evalDesignateSubscripts(parentDes, depth + 1);
        auto innerSubs = [&]() {
          std::vector<ExprPtr> v;
          for (mlir::Value idx : des.getIndices())
            v.push_back(evalVal(idx, depth + 1));
          return v;
        }();
        size_t innerPos = 0;
        auto parentTriplets = parentDes.getIsTriplet();
        for (size_t d = 0; d < parentSubs.size() && d < parentTriplets.size();
             ++d) {
          if (parentTriplets[d] && innerPos < innerSubs.size()) {
            parentSubs[d] = innerSubs[innerPos++];
          }
        }
        return parentSubs;
      }
    }
    std::vector<ExprPtr> subs;
    auto isTriplet = des.getIsTriplet();
    auto indices = des.getIndices();
    size_t idxPos = 0;
    for (size_t dim = 0; dim < isTriplet.size(); ++dim) {
      if (isTriplet[dim]) {
        // Triplet consumes 3 operands (lb, ub, step).
        ExprPtr lb = idxPos < indices.size() ? evalVal(indices[idxPos], depth + 1)
                                             : SymbolicExpr::makeConst(1);
        ExprPtr ub = idxPos + 1 < indices.size()
                         ? evalVal(indices[idxPos + 1], depth + 1)
                         : SymbolicExpr::makeUnknown("slice_ub");
        idxPos += 3;
        bool smallFixed =
            lb && ub && lb->kind == ExprKind::ConstInt &&
            ub->kind == ExprKind::ConstInt &&
            (ub->constVal - lb->constVal + 1) <= kMaxSmallFixedArity;
        subs.push_back(SymbolicExpr::makeLoopIV(
            -100 - static_cast<int>(dim), ":", smallFixed,
            lb && lb->kind == ExprKind::ConstInt ? lb->constVal : 1,
            ub && ub->kind == ExprKind::ConstInt ? ub->constVal : -1));
      } else {
        if (idxPos < indices.size())
          subs.push_back(evalVal(indices[idxPos++], depth + 1));
      }
    }
    return subs;
  }

  void detectLoopCarriedScalars(mlir::Region &loopRegion) {
    // Single-pass iterative O(N) scan of all local scalar slots inside this loop
    // (avoids both recursive mlir::Region::walk stack overflow and O(slots * ops) scans).
    std::unordered_set<const void *> seenWrite;
    std::unordered_set<const void *> readBeforeWrite;
    walkOpsIterative(loopRegion, [&](mlir::Operation *op) {
      if (auto ld = llvm::dyn_cast<fir::LoadOp>(op)) {
        const void *p = ld.getMemref().getAsOpaquePointer();
        slotLoads_[p].push_back(op);
        if (!seenWrite.count(p))
          readBeforeWrite.insert(p);
      } else if (auto st = llvm::dyn_cast<fir::StoreOp>(op)) {
        mlir::Value m = st.getMemref();
        if (!ivSlots_.count(m.getAsOpaquePointer()) &&
            !m.getDefiningOp<hlfir::DesignateOp>())
          seenWrite.insert(m.getAsOpaquePointer());
      } else if (auto asgn = llvm::dyn_cast<hlfir::AssignOp>(op)) {
        mlir::Value lhs = asgn.getLhs();
        if (!ivSlots_.count(lhs.getAsOpaquePointer()) &&
            !lhs.getDefiningOp<hlfir::DesignateOp>() &&
            !inspectFortranType(lhs.getType()).isArray)
          seenWrite.insert(lhs.getAsOpaquePointer());
      }
    });

    for (const void *ptr : seenWrite) {
      if (readBeforeWrite.count(ptr))
        loopCarriedSlots_.insert(ptr);
    }
  }

  void handleNestedDoLoop(fir::DoLoopOp nestedLoop, int parentLoopId,
                          int blockDepth = 0) {
    if (!nestedLoop || blockDepth > 128)
      return;
    if (skipNested_ && skipNested_->count(nestedLoop.getOperation()))
      return;
    int nestedId = ++nextNestedLoopId_;
    ExprPtr lbExpr = evalVal(nestedLoop.getLowerBound());
    ExprPtr ubExpr = evalVal(nestedLoop.getUpperBound());
    auto lbC = tryEvalConstInt(nestedLoop.getLowerBound());
    auto ubC = tryEvalConstInt(nestedLoop.getUpperBound());

    bool isFixedSmall = lbC && ubC && (*ubC >= *lbC) &&
                        ((*ubC - *lbC + 1) <= kMaxSmallFixedArity);

    // Check if nested loop bound depends on an ArrayRead indexed by outer loop -> CSR variable arity!
    bool boundIsArrayRead =
        (ubExpr && ubExpr->indirectionDepth() >= 1 &&
         ubExpr->dependsOnLoopIV(primaryLoopId_)) ||
        (lbExpr && lbExpr->indirectionDepth() >= 1 &&
         lbExpr->dependsOnLoopIV(primaryLoopId_));

    if ((ubExpr && ubExpr->dependsOnLoopIV(primaryLoopId_)) ||
        (lbExpr && lbExpr->dependsOnLoopIV(primaryLoopId_)))
      result_.nest.innerBoundUsesIV = true;

    if (boundIsArrayRead) {
      std::string detail = "Variable-arity inner loop bound: " +
                           (lbExpr ? lbExpr->toString() : "?") + ".." +
                           (ubExpr ? ubExpr->toString() : "?");
      addIssueUnique(result_.issues,
                     {diag::E_VARIABLE_ARITY_CSR, DiagnosticSeverity::Error,
                      detail, "fir.do_loop"});
      if (llvm::none_of(result_.variableArityLoops, [&](const auto &v) {
            return v.op == nestedLoop.getOperation();
          }))
        result_.variableArityLoops.push_back(
            {nestedLoop.getOperation(), lbExpr, ubExpr, primaryLoopId_});
      // Record reads of the CSR count/offset arrays!
      if (ubExpr)
        recordImplicitArrayReadsFromExpr(ubExpr, nestedLoop);
      if (lbExpr)
        recordImplicitArrayReadsFromExpr(lbExpr, nestedLoop);
    } else if (!isFixedSmall) {
      // Non-constant inner loop bound (could be 2D structured nest or dynamic bound)
      std::string detail = "Non-constant inner loop bound: " +
                           (lbExpr ? lbExpr->toString() : "?") + ".." +
                           (ubExpr ? ubExpr->toString() : "?");
      addIssueUnique(result_.issues,
                     {diag::E_UNDERDEFINED_LOOP_BOUND,
                      DiagnosticSeverity::Warning, detail, "fir.do_loop"});
    }

    auto savedSlotEnv = slotEnv_;
    analyzeDoLoopRegion(nestedLoop, nestedId, /*isPrimaryLoop=*/false,
                        blockDepth);
    // Keep any loop-carried updates invalidated cleanly after nested loop.
    slotEnv_ = savedSlotEnv;
  }

  void recordImplicitArrayReadsFromExpr(const ExprPtr &expr,
                                        mlir::Operation *anchor) {
    if (!expr)
      return;
    std::vector<SymbolicExpr::ArrayReadRef> chain;
    expr->collectArrayReadChain(chain);
    for (const auto &r : chain) {
      AnalyzedAccess acc;
      acc.targetKey = r.arrayKey;
      acc.targetName = r.arrayName;
      acc.targetKind = "dat";
      acc.mode = mlir::op2map::AccessMode::read;
      acc.indirectionDepth =
          r.node ? std::max(0, r.node->indirectionDepth() - 1) : 0;
      mergeOrInsertAccess(std::move(acc));
    }
  }

  void checkIfConditionalMinMax(fir::IfOp ifOp) {
    // Check for MIN/MAX / ARGMIN/ARGMAX conditional reduction pattern!
    // Pattern: IF (cand < best) THEN best = cand [; best_idx = iv] END IF
    if (auto cmpF = ifOp.getCondition().getDefiningOp<mlir::arith::CmpFOp>()) {
      checkConditionalMinMax(ifOp, cmpF.getLhs(), cmpF.getRhs(),
                             cmpF.getPredicate() ==
                                     mlir::arith::CmpFPredicate::OLT ||
                                 cmpF.getPredicate() ==
                                     mlir::arith::CmpFPredicate::OLE ||
                                 cmpF.getPredicate() ==
                                     mlir::arith::CmpFPredicate::ULT ||
                                 cmpF.getPredicate() ==
                                     mlir::arith::CmpFPredicate::ULE,
                             cmpF.getPredicate() ==
                                     mlir::arith::CmpFPredicate::OGT ||
                                 cmpF.getPredicate() ==
                                     mlir::arith::CmpFPredicate::OGE ||
                                 cmpF.getPredicate() ==
                                     mlir::arith::CmpFPredicate::UGT ||
                                 cmpF.getPredicate() ==
                                     mlir::arith::CmpFPredicate::UGE);
    } else if (auto cmpI =
                   ifOp.getCondition().getDefiningOp<mlir::arith::CmpIOp>()) {
      checkConditionalMinMax(ifOp, cmpI.getLhs(), cmpI.getRhs(),
                             cmpI.getPredicate() ==
                                     mlir::arith::CmpIPredicate::slt ||
                                 cmpI.getPredicate() ==
                                     mlir::arith::CmpIPredicate::sle,
                             cmpI.getPredicate() ==
                                     mlir::arith::CmpIPredicate::sgt ||
                                 cmpI.getPredicate() ==
                                     mlir::arith::CmpIPredicate::sge);
    }
  }

  void handleIfOp(fir::IfOp rootIf, int currentLoopId, int blockDepth = 0) {
    if (!rootIf || blockDepth > 128)
      return;
    // Unwrap linear `if / else if / else if / ... / else` chains iteratively so
    // deeply nested chains use O(1) C++ stack frames and O(1) environment copies.
    auto initialEnv = slotEnv_;
    std::unordered_map<const void *, ExprPtr> joinedEnv;
    bool hasFirstBranch = false;
    bool hasFinalElse = false;

    auto mergeBranchIntoJoined =
        [&](const std::unordered_map<const void *, ExprPtr> &branchEnv) {
          if (!hasFirstBranch) {
            joinedEnv = branchEnv;
            hasFirstBranch = true;
            return;
          }
          for (auto it = joinedEnv.begin(); it != joinedEnv.end();) {
            auto bIt = branchEnv.find(it->first);
            if (bIt != branchEnv.end() && it->second && bIt->second &&
                it->second->equals(*bIt->second)) {
              ++it;
            } else {
              it = joinedEnv.erase(it);
            }
          }
        };

    fir::IfOp curIf = rootIf;
    while (curIf) {
      checkIfConditionalMinMax(curIf);

      // Analyze THEN branch
      slotEnv_ = initialEnv;
      if (!curIf.getThenRegion().empty())
        analyzeBlockOps(curIf.getThenRegion().front(), currentLoopId,
                        /*stopBefore=*/nullptr, blockDepth);
      mergeBranchIntoJoined(slotEnv_);

      // Inspect ELSE region: if it ends with a chained `fir.if` (`else if`)
      // followed only by cleanup/terminator ops (e.g. `hlfir.end_associate`,
      // `hlfir.destroy`, `fir.freemem`, `fir.result`), advance iteratively!
      if (curIf.getElseRegion().empty()) {
        hasFinalElse = false;
        curIf = nullptr;
        break;
      }

      mlir::Block &elseBlk = curIf.getElseRegion().front();
      fir::IfOp nextChainIf = nullptr;
      for (mlir::Operation &eop : elseBlk) {
        if (auto innerIf = llvm::dyn_cast<fir::IfOp>(&eop)) {
          bool onlyTrailingCleanup = true;
          for (mlir::Operation *after = eop.getNextNode(); after;
               after = after->getNextNode()) {
            if (after == elseBlk.getTerminator() ||
                llvm::isa<hlfir::EndAssociateOp, hlfir::DestroyOp,
                          fir::FreeMemOp>(after))
              continue;
            onlyTrailingCleanup = false;
            break;
          }
          if (onlyTrailingCleanup) {
            nextChainIf = innerIf;
            break;
          }
        }
      }

      slotEnv_ = initialEnv;
      if (nextChainIf) {
        analyzeBlockOps(elseBlk, currentLoopId, nextChainIf.getOperation(),
                        blockDepth);
        curIf = nextChainIf;
      } else {
        hasFinalElse = true;
        analyzeBlockOps(elseBlk, currentLoopId, /*stopBefore=*/nullptr,
                        blockDepth);
        mergeBranchIntoJoined(slotEnv_);
        curIf = nullptr;
      }
    }

    if (!hasFinalElse)
      mergeBranchIntoJoined(initialEnv);
    slotEnv_ = std::move(joinedEnv);
  }

  void checkConditionalMinMax(fir::IfOp ifOp, mlir::Value lhs, mlir::Value rhs,
                              bool isLess, bool isGreater) {
    if (!isLess && !isGreater)
      return;
    if (ifOp.getThenRegion().empty())
      return;

    // Look for scalar or array slot updated inside `then` region AND optional index capture `ii = iel`!
    mlir::Value updatedValSlot = nullptr;
    hlfir::DesignateOp updatedArrayDes = nullptr;
    bool updatesIndexWithIV = false;
    bool rhsMatchesBest = false;
    bool lhsMatchesBest = false;

    auto extractMemref = [](mlir::Value v) -> mlir::Value {
      if (!v)
        return nullptr;
      if (auto ld = v.getDefiningOp<fir::LoadOp>())
        return ld.getMemref();
      return nullptr;
    };
    mlir::Value lhsMem = extractMemref(lhs);
    mlir::Value rhsMem = extractMemref(rhs);

    for (mlir::Operation &op : ifOp.getThenRegion().front()) {
      mlir::Value target = nullptr;
      mlir::Value assigned = nullptr;
      if (auto asgn = llvm::dyn_cast<hlfir::AssignOp>(&op)) {
        target = asgn.getLhs();
        assigned = asgn.getRhs();
      } else if (auto st = llvm::dyn_cast<fir::StoreOp>(&op)) {
        target = st.getMemref();
        assigned = st.getValue();
      }
      if (!target)
        continue;

      // Check if assigning loop IV (or -IV) to an index scalar -> ARGMIN/ARGMAX!
      ExprPtr assignedExpr = evalVal(assigned);
      if (assignedExpr && assignedExpr->dependsOnLoopIV(primaryLoopId_) &&
          assignedExpr->indirectionDepth() == 0 &&
          !target.getDefiningOp<hlfir::DesignateOp>()) {
        updatesIndexWithIV = true;
        handledReductionSlots_.insert(target.getAsOpaquePointer());
      }

      if (auto des = target.getDefiningOp<hlfir::DesignateOp>()) {
        // Guarded array element MIN/MAX (e.g., flag_pmn(iflag) = MIN(flag_pmn(iflag), p))
        if (lhsMem && lhsMem.getDefiningOp<hlfir::DesignateOp>()) {
          if (sameDesignate(des, lhsMem.getDefiningOp<hlfir::DesignateOp>())) {
            updatedArrayDes = des;
            lhsMatchesBest = true;
          }
        }
        if (rhsMem && rhsMem.getDefiningOp<hlfir::DesignateOp>()) {
          if (sameDesignate(des, rhsMem.getDefiningOp<hlfir::DesignateOp>())) {
            updatedArrayDes = des;
            rhsMatchesBest = true;
          }
        }
      } else {
        if (target == rhsMem) {
          updatedValSlot = target;
          rhsMatchesBest = true;
        } else if (target == lhsMem) {
          updatedValSlot = target;
          lhsMatchesBest = true;
        }
      }
    }

    // Also handle `IF (arr(iel) < arr(ii)) ii = iel` (pure ARGMIN/ARGMAX without separate scalar best!)
    if (!updatedValSlot && !updatedArrayDes && updatesIndexWithIV &&
        lhsMem && rhsMem &&
        lhsMem.getDefiningOp<hlfir::DesignateOp>() &&
        rhsMem.getDefiningOp<hlfir::DesignateOp>()) {
      mlir::op2map::AccessMode mode = isLess ? mlir::op2map::AccessMode::argmin
                                             : mlir::op2map::AccessMode::argmax;
      AnalyzedAccess acc;
      acc.targetKey = "scalar_arg_reduction";
      acc.targetName = isLess ? "argmin_idx" : "argmax_idx";
      acc.targetKind = "global";
      acc.mode = mode;
      mergeOrInsertAccess(std::move(acc));
      addIssueUnique(result_.issues,
                     {diag::E_ARGMIN_ARGMAX_REDUCTION,
                      DiagnosticSeverity::Warning,
                      "Loop performs ARGMIN/ARGMAX index capture (not pure OP2 MIN/MAX)",
                      "fir.if"});
      return;
    }

    if (updatedValSlot || updatedArrayDes) {
      // Determine min vs max:
      // If `cand < best` (isLess && rhsMatchesBest) or `best > cand` (isGreater && lhsMatchesBest) -> MIN
      // If `cand > best` (isGreater && rhsMatchesBest) or `best < cand` (isLess && lhsMatchesBest) -> MAX
      bool isMin = (isLess && rhsMatchesBest) || (isGreater && lhsMatchesBest);
      mlir::op2map::AccessMode mode;
      if (updatesIndexWithIV) {
        mode = isMin ? mlir::op2map::AccessMode::argmin
                     : mlir::op2map::AccessMode::argmax;
        addIssueUnique(result_.issues,
                       {diag::E_ARGMIN_ARGMAX_REDUCTION,
                        DiagnosticSeverity::Warning,
                        "Loop performs MIN/MAX with ARGMIN/ARGMAX index capture",
                        "fir.if"});
      } else {
        mode = isMin ? mlir::op2map::AccessMode::min
                     : mlir::op2map::AccessMode::max;
      }

      if (updatedValSlot) {
        handledReductionSlots_.insert(updatedValSlot.getAsOpaquePointer());
        AnalyzedAccess acc;
        if (const auto *var = inv_.lookupVar(updatedValSlot)) {
          acc.targetKey = var->canonicalKey;
          acc.targetName = var->shortName;
          acc.dummyArgIdx = var->dummyArgIdx;
          acc.elementType = var->typeInfo.elementType;
        } else {
          acc.targetKey = "scalar_reduction";
          acc.targetName = isMin ? "min_val" : "max_val";
        }
        acc.targetKind = "global";
        acc.mode = mode;
        mergeOrInsertAccess(std::move(acc));
      }
      if (updatedArrayDes) {
        guardedArrayMinMax_[updatedArrayDes.getOperation()] = mode;
      }
    }
  }

  bool sameDesignate(hlfir::DesignateOp a, hlfir::DesignateOp b) {
    if (!a || !b)
      return false;
    auto baseA = resolveDesignateBase(a);
    auto baseB = resolveDesignateBase(b);
    if (!baseA || !baseB || baseA->key != baseB->key)
      return false;
    auto subsA = evalDesignateSubscripts(a);
    auto subsB = evalDesignateSubscripts(b);
    if (subsA.size() != subsB.size())
      return false;
    for (size_t i = 0; i < subsA.size(); ++i) {
      if (!subsA[i] || !subsB[i] || !subsA[i]->equals(*subsB[i]))
        return false;
    }
    return true;
  }

  // Read of an array variable or section passed by address to an HLFIR op.
  void recordArrayOperandRead(mlir::Value v, mlir::Operation *op) {
    if (!v || llvm::isa<hlfir::ExprType>(v.getType()) ||
        !inspectFortranType(v.getType()).isArray)
      return;
    mlir::Value cur = unwrapHLFIRValue(v);
    auto des = cur ? cur.getDefiningOp<hlfir::DesignateOp>()
                   : hlfir::DesignateOp();
    if (des && !des.getIndices().empty())
      recordDesignateAccess(des, mlir::op2map::AccessMode::read, op);
    else
      recordWholeArrayTarget(v, mlir::op2map::AccessMode::read, op);
  }

  void handleAssignOp(hlfir::AssignOp asgn) {
    mlir::Value lhs = asgn.getLhs();
    mlir::Value rhs = asgn.getRhs();
    // `a(:,i) = b(:,i)`: Flang assigns the section directly, without a load.
    if (!rhs.getDefiningOp<fir::LoadOp>())
      recordArrayOperandRead(rhs, asgn);
    // Whole-array or slice assignment inside loop (e.g., cnmass(1:4, iel) = ...)
    if (auto des = lhs.getDefiningOp<hlfir::DesignateOp>()) {
      if (!des.getIndices().empty()) {
        auto mode = detectArrayWriteMode(des, rhs);
        recordDesignateAccess(des, mode, asgn);
        return;
      }
    }
    handleScalarOrArrayWrite(lhs, rhs, asgn);
  }

  mlir::op2map::AccessMode detectArrayWriteMode(hlfir::DesignateOp lhsDes,
                                                mlir::Value rhsVal) {
    if (!lhsDes || !rhsVal)
      return mlir::op2map::AccessMode::write;
    if (auto it = guardedArrayMinMax_.find(lhsDes.getOperation());
        it != guardedArrayMinMax_.end())
      return it->second;

    return matchSelfUpdate(lhsDes.getResult(), rhsVal).mode;
  }

  void handleScalarOrArrayWrite(mlir::Value lhs, mlir::Value rhs,
                                mlir::Operation *op) {
    if (!lhs)
      return;
    if (auto des = lhs.getDefiningOp<hlfir::DesignateOp>()) {
      if (!des.getIndices().empty()) {
        auto mode = detectArrayWriteMode(des, rhs);
        recordDesignateAccess(des, mode, op);
        return;
      }
    }

    // Ignore stores to the loop's own IV slot.
    if (ivSlots_.count(lhs.getAsOpaquePointer()))
      return;

    // Check if writing to a whole array (no indices).
    if (inspectFortranType(lhs.getType()).isArray) {
      if (auto base = resolveArrayValue(lhs); base && !base->isLocalArray)
        ++result_.nest.writesNotViaIV;
      recordWholeArrayTarget(lhs, mlir::op2map::AccessMode::write, op);
      return;
    }

    // Check if writing to a loop-carried scalar slot (reduction vs dependence).
    if (loopCarriedSlots_.count(lhs.getAsOpaquePointer())) {
      if (handledReductionSlots_.count(lhs.getAsOpaquePointer()))
        return;
      auto redMode = detectScalarReductionMode(lhs, rhs);
      auto [modeIt, firstUpdate] = reductionMode_.try_emplace(
          lhs.getAsOpaquePointer(),
          redMode.value_or(mlir::op2map::AccessMode::write));
      if (redMode.has_value() && modeIt->second == *redMode) {
        AnalyzedAccess acc;
        if (const auto *var = inv_.lookupVar(lhs)) {
          acc.targetKey = var->canonicalKey;
          acc.targetName = var->shortName;
          acc.dummyArgIdx = var->dummyArgIdx;
          acc.elementType = var->typeInfo.elementType;
        } else {
          acc.targetKey = "scalar_reduction";
          acc.targetName = "reduction";
        }
        acc.targetKind = "global";
        acc.mode = *redMode;
        mergeOrInsertAccess(std::move(acc));
      } else {
        std::string vname = "scalar";
        if (const auto *var = inv_.lookupVar(lhs))
          vname = var->shortName;
        addIssueUnique(result_.issues,
                       {diag::E_LOOP_CARRIED_DEP, DiagnosticSeverity::Error,
                        "Loop-carried scalar dependence on '" + vname + "'",
                        op->getName().getStringRef().str()});
      }
      slotEnv_.erase(lhs.getAsOpaquePointer());
      return;
    }

    // Otherwise, local temporary scalar (e.g. `iel = ielsort(kk)`, `ind = ielnd(jj, iel)`):
    // forward its symbolic expression!
    ExprPtr valExpr = evalVal(rhs);
    if (valExpr && valExpr->kind != ExprKind::Unknown) {
      bindSlot(lhs, valExpr);
    } else {
      slotEnv_.erase(lhs.getAsOpaquePointer());
    }

    // If writing to a non-local global/dummy scalar outside a reduction:
    if (const auto *var = inv_.lookupVar(lhs)) {
      if (var->isGlobal) {
        addIssueUnique(result_.issues,
                       {diag::E_GLOBAL_STATE_MUTATION,
                        DiagnosticSeverity::Error,
                        "Writes module global scalar '" + var->shortName + "'",
                        op->getName().getStringRef().str()});
      }
    }
  }

  std::optional<mlir::op2map::AccessMode>
  detectScalarReductionMode(mlir::Value slot, mlir::Value rhsVal) const {
    if (!slot || !rhsVal)
      return std::nullopt;
    UpdateMatch m = matchSelfUpdate(slot, rhsVal);
    if (!m.isUpdate())
      return std::nullopt;
    // Any other read of the scalar inside the loop makes the partial result
    // observable: a cursor (`icp = icp + 1; a(icp) = ...`) or a recurrence.
    if (auto it = slotLoads_.find(slot.getAsOpaquePointer());
        it != slotLoads_.end()) {
      for (mlir::Operation *ld : it->second)
        if (!llvm::is_contained(m.selfLoads, ld) && !findConsumingUpdate(ld))
          return std::nullopt;
    }
    return m.mode;
  }

  void recordDesignateAccess(hlfir::DesignateOp des,
                             mlir::op2map::AccessMode mode,
                             mlir::Operation *anchorOp) {
    auto baseOpt = resolveDesignateBase(des);
    if (!baseOpt) {
      // `phi % blends(1)`: a fixed-size member stored inside a scalar structure
      // is a parameter, like its scalar members.
      auto parent = unwrapHLFIRValue(des.getMemref())
                        .getDefiningOp<hlfir::DesignateOp>();
      if (mode == mlir::op2map::AccessMode::read &&
          des.getComponent().has_value() &&
          !(parent && !parent.getIndices().empty()))
        return;
      addIssueUnique(result_.issues,
                     {diag::E_UNDERDEFINED_BASE_ARRAY,
                      DiagnosticSeverity::Warning,
                      "Could not resolve base array for hlfir.designate",
                      "hlfir.designate"});
      return;
    }
    const BaseArrayRef &base = *baseOpt;
    std::vector<ExprPtr> subs = evalDesignateSubscripts(des);

    // Local small scratch arrays (e.g. `nodes(0:3)`, `psi1(4)`, `l1(2)`) inside a loop:
    // Not a mesh dat! Check only for loop-carried vector reduction (like `l1(1:2) = ... + l1(1:2)`).
    if (base.isLocalArray && !base.typeInfo.isAllocatable &&
        !base.typeInfo.isPointer) {
      bool allSmallStatic = !base.typeInfo.staticShape.empty();
      for (int64_t d : base.typeInfo.staticShape) {
        if (d <= 0 || d > kMaxSmallFixedArity)
          allSmallStatic = false;
      }
      if (allSmallStatic)
        return;
    }

    // Identify which subscript is the entity dimension vs component dimensions.
    int entityDim = -1;
    std::string compSelector = "static";
    std::vector<int64_t> perEntityShape;

    if (subs.size() == 1) {
      entityDim = 0;
      perEntityShape.push_back(1);
    } else if (subs.size() >= 2) {
      // Heuristic matching Fortran AoS/SoA conventions:
      // Prefer the dimension whose static shape is dynamic ('?') or whose declared extent matches loop bound,
      // OR the dimension that depends on primaryLoopId while other dims are small static / component selectors!
      int lastDepDim = -1;
      int dynamicDim = -1;
      for (size_t d = 0; d < subs.size(); ++d) {
        bool isSmallStaticDim =
            d < base.typeInfo.staticShape.size() &&
            base.typeInfo.staticShape[d] > 0 &&
            base.typeInfo.staticShape[d] <= kMaxSmallFixedArity;
        if (!isSmallStaticDim)
          dynamicDim = static_cast<int>(d);
        if (subs[d] && subs[d]->dependsOnLoopIV(primaryLoopId_) &&
            !subs[d]->isConstantOrFixedSmall()) {
          if (!isSmallStaticDim)
            lastDepDim = static_cast<int>(d);
        }
      }
      if (lastDepDim >= 0)
        entityDim = lastDepDim;
      else if (dynamicDim >= 0)
        entityDim = dynamicDim;
      else
        entityDim = static_cast<int>(subs.size()) - 1;

      for (size_t d = 0; d < subs.size(); ++d) {
        if (static_cast<int>(d) == entityDim)
          continue;
        if (d < base.typeInfo.staticShape.size() &&
            base.typeInfo.staticShape[d] > 0)
          perEntityShape.push_back(base.typeInfo.staticShape[d]);
        else
          perEntityShape.push_back(-1);

        // Check if a component dimension is indexed by a runtime array (like BookLeaf's `ielfc(s, iel)`)!
        if (subs[d] && subs[d]->indirectionDepth() >= 1) {
          std::vector<SymbolicExpr::ArrayReadRef> compReads;
          subs[d]->collectArrayReadChain(compReads);
          if (!compReads.empty()) {
            compSelector = "runtime:" + compReads.back().arrayName;
            addIssueUnique(result_.issues,
                           {diag::E_RUNTIME_COMPONENT_INDEX,
                            DiagnosticSeverity::Info,
                            "Component dimension indexed at runtime via '" +
                                compReads.back().arrayName + "'",
                            "hlfir.designate"});
          }
        }
      }
    }

    AnalyzedAccess acc;
    acc.targetKey = base.key;
    acc.targetName = base.name;
    acc.targetKind = "dat";
    populateAccessMetadata(base, acc);
    acc.perEntityShape = perEntityShape.empty()
                             ? std::vector<int64_t>{1}
                             : perEntityShape;
    acc.dummyArgIdx = base.dummyArgIdx;
    acc.mode = mode;
    acc.componentSelector = compSelector;
    acc.allSubscripts = subs;
    acc.targetDeclaredExtents = base.declaredExtents;

    if (entityDim < 0 || static_cast<size_t>(entityDim) >= subs.size() ||
        !subs[entityDim]) {
      addIssueUnique(result_.issues,
                     {diag::E_UNDERDEFINED_INDEX_EXPR,
                      DiagnosticSeverity::Warning,
                      "Missing entity subscript on '" + base.name + "'",
                      "hlfir.designate"});
      mergeOrInsertAccess(std::move(acc));
      return;
    }

    ExprPtr entExpr = subs[entityDim];
    acc.entityIndexExpr = entExpr;
    acc.indirectionDepth = entExpr->indirectionDepth();

    if (!base.isLocalArray || base.typeInfo.isAllocatable ||
        base.typeInfo.isPointer) {
      bool viaIV = entExpr->dependsOnLoopIV(primaryLoopId_);
      if (mode == mlir::op2map::AccessMode::read) {
        result_.nest.readsViaIV += viaIV;
      } else {
        ++(viaIV ? result_.nest.writesViaIV : result_.nest.writesNotViaIV);
        for (size_t d = 0; viaIV && d < subs.size(); ++d) {
          bool smallDim = d < base.typeInfo.staticShape.size() &&
                          base.typeInfo.staticShape[d] > 0 &&
                          base.typeInfo.staticShape[d] <= kMaxSmallFixedArity;
          if (static_cast<int>(d) != entityDim && !smallDim && subs[d] &&
              subs[d]->kind == ExprKind::LoopIV && subs[d]->loopId > 0 &&
              !subs[d]->isFixedSmallRange)
            ++result_.nest.denseInnerWrites;
        }
      }
    }

    if (entExpr->containsUnknown()) {
      addIssueUnique(result_.issues,
                     {diag::E_UNDERDEFINED_INDEX_EXPR,
                      DiagnosticSeverity::Warning,
                      "Unresolved index expression on '" + base.name + "': " +
                          entExpr->toString(),
                      "hlfir.designate"});
    } else if (acc.indirectionDepth == 0) {
      if (!entExpr->dependsOnLoopIV(primaryLoopId_)) {
        // Doesn't depend on primary loop IV!
        if (mode == mlir::op2map::AccessMode::read) {
          // Loop-invariant table/config read (e.g. `iflag`, constant param array)
          acc.targetKind = "global";
        } else {
          // Writing to an index independent of primary IV (e.g. `mxarray(icp) = ...`)
          addIssueUnique(result_.issues,
                         {diag::E_LOOP_CARRIED_DEP, DiagnosticSeverity::Error,
                          "Array '" + base.name +
                              "' written at index independent of primary loop IV: " +
                              entExpr->toString(),
                          anchorOp->getName().getStringRef().str()});
        }
      } else {
        auto aff = entExpr->extractAffineInIV(primaryLoopId_);
        if (!aff) {
          addIssueUnique(result_.issues,
                         {diag::E_NON_AFFINE_INDEX, DiagnosticSeverity::Warning,
                          "Non-affine direct index on '" + base.name + "': " +
                              entExpr->toString(),
                          "hlfir.designate"});
        } else if (aff->first != 1 || aff->second != 0) {
          addIssueUnique(result_.issues,
                         {diag::E_STENCIL_SHIFTED_INDEX,
                          DiagnosticSeverity::Error,
                          "Shifted/strided direct index on '" + base.name +
                              "': " + entExpr->toString(),
                          "hlfir.designate"});
        }
      }
    } else if (acc.indirectionDepth == 1) {
      // Single indirection: extract map & map column(s).
      std::vector<SymbolicExpr::ArrayReadRef> chain;
      entExpr->collectArrayReadChain(chain);
      if (!chain.empty()) {
        const auto &mapRef = chain.back();
        acc.mapChainKeys.push_back(mapRef.arrayKey);
        acc.mapChainNames.push_back(mapRef.arrayName);
        extractMapColumnInfo(mapRef.node, acc);
        // Check for signed dual-purpose map usage (`-ielmat(iel)` or `abs(ielreg(iel))`)
        if ((entExpr->kind == ExprKind::Affine && entExpr->affineScale < 0) ||
            (entExpr->kind == ExprKind::Binary &&
             (entExpr->binOp == BinaryOp::Neg ||
              entExpr->binOp == BinaryOp::Abs))) {
          addIssueUnique(result_.issues,
                         {diag::E_SIGNED_DUAL_PURPOSE_MAP,
                          DiagnosticSeverity::Warning,
                          "Indirection applies sign/abs transform to map '" +
                              mapRef.arrayName + "'",
                          "hlfir.designate"});
        }
      }
      // Check OP2 indirect write restrictions!
      // A 1-to-1 permutation map (e.g., `iel = ielsort(ii)`) writes a distinct
      // target per iteration -> no real race; treat as a permutation near-miss.
      bool mapIsPermutation = false;
      if (!chain.empty()) {
        const auto &mRef = chain.back();
        if (opts_.isPermutationMap &&
            opts_.isPermutationMap(mRef.arrayKey, mRef.arrayName)) {
          mapIsPermutation = true;
        } else {
          std::string low = llvm::StringRef(mRef.arrayName).lower();
          if (mRef.node && mRef.node->subscripts.size() == 1 &&
              (low.find("sort") != std::string::npos ||
               low.find("perm") != std::string::npos))
            mapIsPermutation = true;
        }
      }
      if (mode == mlir::op2map::AccessMode::write) {
        if (mapIsPermutation) {
          addIssueUnique(result_.issues,
                         {diag::E_PERMUTATION_INDIRECT_WRITE,
                          DiagnosticSeverity::Warning,
                          "Indirect WRITE to '" + base.name +
                              "' via permutation map '" +
                              (chain.empty() ? "?" : chain.back().arrayName) +
                              "' (bijective; drop permutation to make direct)",
                          anchorOp->getName().getStringRef().str()});
        } else {
          addIssueUnique(result_.issues,
                         {diag::E_INDIRECT_WRITE_CONFLICT,
                          DiagnosticSeverity::Error,
                          "Non-reduction indirect WRITE to '" + base.name +
                              "' (potential race)",
                          anchorOp->getName().getStringRef().str()});
        }
      } else if (mode == mlir::op2map::AccessMode::rw) {
        if (mapIsPermutation) {
          addIssueUnique(result_.issues,
                         {diag::E_PERMUTATION_INDIRECT_WRITE,
                          DiagnosticSeverity::Warning,
                          "Indirect RW on '" + base.name +
                              "' via permutation map '" +
                              (chain.empty() ? "?" : chain.back().arrayName) +
                              "' (bijective; drop permutation to make direct)",
                          anchorOp->getName().getStringRef().str()});
        } else {
          addIssueUnique(result_.issues,
                         {diag::E_INDIRECT_RW_CONFLICT,
                          DiagnosticSeverity::Error,
                          "Non-reduction indirect RW on '" + base.name +
                              "' (potential race)",
                          anchorOp->getName().getStringRef().str()});
        }
      }
    } else {
      // Depth >= 2: Double (or deeper) indirection!
      std::vector<SymbolicExpr::ArrayReadRef> chain;
      entExpr->collectArrayReadChain(chain);
      for (const auto &m : chain) {
        acc.mapChainKeys.push_back(m.arrayKey);
        acc.mapChainNames.push_back(m.arrayName);
      }
      bool outerIsPermutation = false;
      if (!chain.empty()) {
        if (opts_.isPermutationMap &&
            opts_.isPermutationMap(chain.front().arrayKey,
                                   chain.front().arrayName)) {
          outerIsPermutation = true;
        } else {
          // Structural heuristic: 1D array with "sort"/"perm" name when no global info yet.
          std::string low = llvm::StringRef(chain.front().arrayName).lower();
          if (chain.front().node && chain.front().node->subscripts.size() == 1 &&
              (low.find("sort") != std::string::npos ||
               low.find("perm") != std::string::npos))
            outerIsPermutation = true;
        }
      }
      if (outerIsPermutation && acc.indirectionDepth == 2) {
        addIssueUnique(result_.issues,
                       {diag::E_DOUBLE_INDIRECTION_PERMUTATION,
                        DiagnosticSeverity::Warning,
                        "Double indirection via permutation map '" +
                            chain.front().arrayName + "' -> '" +
                            chain.back().arrayName + "' on '" + base.name + "'",
                        "hlfir.designate"});
      } else {
        std::string chainStr;
        for (size_t i = 0; i < chain.size(); ++i) {
          if (i > 0)
            chainStr += " -> ";
          chainStr += chain[i].arrayName;
        }
        addIssueUnique(result_.issues,
                       {diag::E_DOUBLE_INDIRECTION, DiagnosticSeverity::Error,
                        "Indirection depth " +
                            std::to_string(acc.indirectionDepth) + " (" +
                            chainStr + ") on '" + base.name + "'",
                        "hlfir.designate"});
      }
    }

    mergeOrInsertAccess(std::move(acc));
  }

  void extractMapColumnInfo(const SymbolicExpr *mapNode, AnalyzedAccess &acc) {
    if (!mapNode || mapNode->kind != ExprKind::ArrayRead)
      return;
    if (mapNode->subscripts.size() == 1) {
      acc.mapCols.push_back(0);
      return;
    }
    for (const auto &sub : mapNode->subscripts) {
      if (!sub || sub->dependsOnLoopIV(primaryLoopId_))
        continue;
      if (sub->kind == ExprKind::ConstInt) {
        acc.mapCols.push_back(sub->constVal - 1); // 0-based
      } else if (sub->kind == ExprKind::LoopIV && sub->isFixedSmallRange) {
        acc.mapColsAll = true;
        for (int64_t c = sub->rangeLow; c <= sub->rangeHigh; ++c)
          acc.mapCols.push_back(c - 1);
      } else if (sub->isConstantOrFixedSmall()) {
        // e.g. MOD(jj, 4) + 1 covers all fixed small columns
        acc.mapColsAll = true;
      } else {
        acc.mapColsDynamic = true;
      }
    }
  }

  void handleCallInsideLoop(mlir::Operation *callOp, const std::string &callee,
                            bool isIndirect,
                            const llvm::SmallVector<mlir::Value> &args) {
    if (isIndirect) {
      addIssueUnique(result_.issues,
                     {diag::E_INDIRECT_PROC_PTR_CALL, DiagnosticSeverity::Error,
                      "Indirect procedure-pointer call inside loop",
                      callOp->getName().getStringRef().str()});
      return;
    }

    if (isKnownPureIntrinsicOrMath(callee) ||
        isKnownIgnorableRuntimeCall(callee))
      return;

    std::string rtCat =
        classifyRuntimeCall(callOp, callee, opts_.globalIntConstants);
    if (rtCat == "alloc" || rtCat == "dealloc" || rtCat == "move_alloc") {
      addIssueUnique(result_.issues,
                     {diag::E_DYNAMIC_ALLOC_IN_LOOP, DiagnosticSeverity::Error,
                      "Dynamic memory op '" + callee + "' inside loop",
                      "fir.call"});
      return;
    }
    if (rtCat == "console_io") {
      if (opts_.strictConsoleIO) {
        addIssueUnique(result_.issues,
                       {diag::E_IO_IN_LOOP, DiagnosticSeverity::Error,
                        "Console I/O call '" + callee + "' inside loop",
                        "fir.call"});
      } else {
        addIssueUnique(
            result_.issues,
            {diag::W_CONSOLE_IO_IN_LOOP, DiagnosticSeverity::Warning,
             "Console write/print inside loop (supported in OP2 or easily disabled)",
             "fir.call"});
      }
      return;
    }
    if (rtCat == "io") {
      addIssueUnique(result_.issues,
                     {diag::E_IO_IN_LOOP, DiagnosticSeverity::Error,
                      "I/O call '" + callee + "' inside loop", "fir.call"});
      return;
    }
    if (rtCat == "mpi") {
      addIssueUnique(result_.issues,
                     {diag::E_MPI_IN_LOOP, DiagnosticSeverity::Error,
                      "MPI/comms call '" + callee + "' inside loop",
                      "fir.call"});
      return;
    }

    // Query interprocedural callee summary if provided!
    if (opts_.calleeLookup) {
      CalleeEffectHook hook = opts_.calleeLookup(callee);
      if (hook.known) {
        result_.nest.callsLargeLoops |= hook.hasLargeLoops;
        if (hook.hasAlloc)
          addIssueUnique(result_.issues,
                         {diag::E_DYNAMIC_ALLOC_IN_LOOP,
                          DiagnosticSeverity::Error,
                          "Callee '" + demangleFlangSymbol(callee) +
                              "' performs dynamic allocation",
                          "fir.call"});
        if (hook.hasIO)
          addIssueUnique(result_.issues,
                         {diag::E_IO_IN_LOOP, DiagnosticSeverity::Error,
                          "Callee '" + demangleFlangSymbol(callee) +
                              "' performs I/O",
                          "fir.call"});
        if (hook.hasConsoleIO) {
          if (opts_.strictConsoleIO) {
            addIssueUnique(result_.issues,
                           {diag::E_IO_IN_LOOP, DiagnosticSeverity::Error,
                            "Callee '" + demangleFlangSymbol(callee) +
                                "' writes to console",
                            "fir.call"});
          } else {
            addIssueUnique(
                result_.issues,
                {diag::W_CONSOLE_IO_IN_LOOP, DiagnosticSeverity::Warning,
                 "Callee '" + demangleFlangSymbol(callee) +
                     "' writes to console (supported in OP2 or easily disabled)",
                 "fir.call"});
          }
        }
        if (hook.hasMPI)
          addIssueUnique(result_.issues,
                         {diag::E_MPI_IN_LOOP, DiagnosticSeverity::Error,
                          "Callee '" + demangleFlangSymbol(callee) +
                              "' performs MPI/comms",
                          "fir.call"});
        if (hook.hasIndirectCall)
          addIssueUnique(result_.issues,
                         {diag::E_INDIRECT_PROC_PTR_CALL,
                          DiagnosticSeverity::Error,
                          "Callee '" + demangleFlangSymbol(callee) +
                              "' invokes procedure pointer",
                          "fir.call"});
        if (hook.hasGlobalWrite)
          addIssueUnique(result_.issues,
                         {diag::E_GLOBAL_STATE_MUTATION,
                          DiagnosticSeverity::Error,
                          "Callee '" + demangleFlangSymbol(callee) +
                              "' mutates global state",
                          "fir.call"});

        // Instantiate callee parameter accesses at this call site!
        std::string calleeDisp = demangleFlangSymbol(callee);
        for (const auto &eff : hook.paramEffects) {
          if (eff.paramIdx >= 0 &&
              static_cast<size_t>(eff.paramIdx) < args.size()) {
            mlir::Value actual = unwrapHLFIRValue(args[eff.paramIdx]);
            if (!actual)
              continue;
            if (eff.isIndirectViaParam && eff.indexParamIdx >= 0 &&
                static_cast<size_t>(eff.indexParamIdx) < args.size()) {
              // Hidden indirect access inside callee! E.g. eos_param(:, imat(ii))!
              auto arrBase = resolveArrayValue(actual);
              mlir::Value idxActual = unwrapHLFIRValue(args[eff.indexParamIdx]);
              ExprPtr idxExpr;
              // Fortran passes array elements like `imat(ii)` by reference (hlfir.designate result).
              if (auto idxDes =
                      idxActual ? idxActual.getDefiningOp<hlfir::DesignateOp>()
                                : hlfir::DesignateOp();
                  idxDes && !idxDes.getIndices().empty()) {
                if (auto mapBase = resolveDesignateBase(idxDes)) {
                  idxExpr = SymbolicExpr::makeArrayRead(
                      mapBase->key, mapBase->name,
                      evalDesignateSubscripts(idxDes));
                }
              }
              if (!idxExpr)
                idxExpr = evalVal(args[eff.indexParamIdx]);
              if (arrBase && idxExpr) {
                AnalyzedAccess acc;
                acc.targetKey = arrBase->key;
                acc.targetName = arrBase->name;
                acc.targetKind = "dat";
                populateAccessMetadata(*arrBase, acc);
                acc.mode = eff.mode;
                acc.indirectionDepth = idxExpr->indirectionDepth();
                acc.entityIndexExpr = idxExpr;
                acc.calleePath.push_back(calleeDisp);
                std::vector<SymbolicExpr::ArrayReadRef> chain;
                idxExpr->collectArrayReadChain(chain);
                for (const auto &m : chain) {
                  acc.mapChainKeys.push_back(m.arrayKey);
                  acc.mapChainNames.push_back(m.arrayName);
                }
                if (acc.indirectionDepth == 1)
                  acc.mapCols.push_back(0);
                mergeOrInsertAccess(std::move(acc));
              }
            } else if (auto des = actual.getDefiningOp<hlfir::DesignateOp>()) {
              if (!des.getIndices().empty()) {
                recordDesignateAccess(des, eff.mode, callOp);
              }
            } else if (auto arrBase = resolveArrayValue(actual)) {
              // Whole array passed to helper inside loop (invariant or direct)
              AnalyzedAccess acc;
              acc.targetKey = arrBase->key;
              acc.targetName = arrBase->name;
              acc.targetKind = "global";
              populateAccessMetadata(*arrBase, acc);
              acc.mode = eff.mode;
              acc.calleePath.push_back(calleeDisp);
              mergeOrInsertAccess(std::move(acc));
            }
          }
        }
        addAccessesInsideCallee(callee, calleeDisp, args);
        return;
      }
    }

    // Unresolved callee in intraprocedural mode.
    addIssueUnique(result_.issues,
                   {diag::E_UNRESOLVED_CALLEE, DiagnosticSeverity::Warning,
                    "Unresolved call to '" + demangleFlangSymbol(callee) +
                        "' inside loop",
                    "fir.call"});
  }

  // Value of a scalar actual argument; array elements are passed by reference.
  ExprPtr evalActual(mlir::Value arg) {
    mlir::Value actual = unwrapHLFIRValue(arg);
    if (auto des = actual ? actual.getDefiningOp<hlfir::DesignateOp>()
                          : hlfir::DesignateOp();
        des && !des.getIndices().empty()) {
      auto base = resolveDesignateBase(des);
      return base ? SymbolicExpr::makeArrayRead(base->key, base->name,
                                                evalDesignateSubscripts(des))
                  : nullptr;
    }
    if (actual) {
      if (auto it = slotEnv_.find(actual.getAsOpaquePointer());
          it != slotEnv_.end())
        return it->second;
      if (const auto *var = inv_.lookupVar(actual))
        return remapScalar(var->canonicalKey, var->shortName);
    }
    return evalVal(arg);
  }

  // Array arguments are covered by the callee's summary. Arrays the callee
  // reaches on its own (`phi % n(c)` for a dummy `phi`, or a module array) are
  // not, so its body is analyzed with the index expressions of this call.
  void addAccessesInsideCallee(const std::string &callee,
                               const std::string &calleeDisp,
                               const llvm::SmallVector<mlir::Value> &args) {
    constexpr int kMaxInlineDepth = 6;
    if (!opts_.inventoryLookup || opts_.inlineDepth >= kMaxInlineDepth)
      return;
    const FunctionInventory *inv = opts_.inventoryLookup(callee);
    if (!inv || inv == &inv_)
      return;

    LoopAnalysisOptions opts;
    opts.calleeLookup = opts_.calleeLookup;
    opts.inventoryLookup = opts_.inventoryLookup;
    opts.inlineDepth = opts_.inlineDepth + 1;
    opts.isPermutationMap = opts_.isPermutationMap;
    opts.globalIntConstants = opts_.globalIntConstants;
    opts.strictConsoleIO = opts_.strictConsoleIO;
    std::map<std::string, std::string> actualName; // of derived-type dummies
    std::set<std::string> arrayDummies;
    for (const DeclaredVarInfo &var : inv->vars) {
      if (var.dummyArgIdx < 0 ||
          static_cast<size_t>(var.dummyArgIdx) >= args.size())
        continue;
      mlir::Value arg = args[var.dummyArgIdx];
      if (var.typeInfo.isArray) {
        arrayDummies.insert(var.shortName);
        if (auto base = resolveArrayValue(unwrapHLFIRValue(arg))) {
          opts.varKeyRemap[var.canonicalKey] = base->key;
          opts.varNameRemap[var.canonicalKey] = base->name;
        }
      } else if (var.typeInfo.isDerivedType) {
        actualName[var.shortName] =
            buildLocalFortranExpr(unwrapHLFIRValue(arg));
      } else if (ExprPtr e = evalActual(arg)) {
        opts.scalarBindings[var.canonicalKey] = e;
      }
    }

    AnalyzedLoop inner;
    LoopBodyAnalyzer body(*inv, opts, inner, primaryLoopId_);
    mlir::func::FuncOp fn = inv->funcOp;
    for (mlir::Block &blk : fn.getBody())
      body.analyzeBlockOps(blk, primaryLoopId_);

    std::set<std::string> added;
    for (AnalyzedAccess &acc : inner.accesses) {
      llvm::StringRef key(acc.targetKey);
      if (key.starts_with("local:") || arrayDummies.count(acc.localExpr) ||
          (!acc.isGlobal && !key.contains('%') && !key.starts_with("global:")))
        continue;
      if (acc.targetKind == "global" && acc.rank == 0 && !acc.isAssumedSize)
        continue; // scalars
      // Name it in terms of the caller, or not at all.
      auto [root, rest] = llvm::StringRef(acc.localExpr).split('%');
      auto it = actualName.find(root.str());
      acc.localExpr = it != actualName.end() && !it->second.empty() &&
                              !rest.empty()
                          ? it->second + "%" + rest.str()
                          : "";
      acc.dummyArgIdx = -1;
      acc.calleePath.insert(acc.calleePath.begin(), calleeDisp);
      added.insert(acc.targetName);
      mergeOrInsertAccess(std::move(acc));
    }
    if (added.empty())
      return;
    result_.nest.readsViaIV += inner.nest.readsViaIV;
    result_.nest.writesViaIV += inner.nest.writesViaIV;
    result_.nest.writesNotViaIV += inner.nest.writesNotViaIV;
    for (const DiagnosticItem &iss : inner.issues) {
      llvm::StringRef rest = llvm::StringRef(iss.detail).split('\'').second;
      if (added.count(rest.split('\'').first.str()) ||
          iss.code == diag::E_UNDERDEFINED_BASE_ARRAY)
        addIssueUnique(result_.issues, iss);
    }
  }

  void recordWholeArrayTarget(mlir::Value val, mlir::op2map::AccessMode mode,
                              mlir::Operation *op) {
    mlir::Value cur = unwrapHLFIRValue(val);
    if (!cur)
      return;
    // `a % val = 0` designates the component itself, not a part of `a`.
    if (auto des = cur.getDefiningOp<hlfir::DesignateOp>();
        des && !(des.getComponent().has_value() && des.getIndices().empty())) {
      if (auto base = resolveDesignateBase(des)) {
        AnalyzedAccess acc;
        acc.targetKey = base->key;
        acc.targetName = base->name;
        acc.targetKind = "dat";
        populateAccessMetadata(*base, acc);
        acc.dummyArgIdx = base->dummyArgIdx;
        acc.mode = mode;
        acc.targetDeclaredExtents = base->declaredExtents;
        mergeOrInsertAccess(std::move(acc));
        return;
      }
    }
    if (auto base = resolveArrayValue(val)) {
      AnalyzedAccess acc;
      acc.targetKey = base->key;
      acc.targetName = base->name;
      acc.targetKind = "dat";
      populateAccessMetadata(*base, acc);
      acc.dummyArgIdx = base->dummyArgIdx;
      acc.mode = mode;
      acc.targetDeclaredExtents = base->declaredExtents;
      mergeOrInsertAccess(std::move(acc));
    }
  }

  void inspectWholeArrayRHS(mlir::Value rhs, mlir::Operation *anchor) {
    if (!rhs)
      return;
    mlir::Operation *def = rhs.getDefiningOp();
    if (!def)
      return;
    if (auto elem = llvm::dyn_cast<hlfir::ElementalOp>(def)) {
      // Inside hlfir.elemental, block args are the implicit element-wise loop IVs!
      mlir::Block *bPtr = elem.getBody();
      if (!bPtr)
        return;
      mlir::Block &b = *bPtr;
      int ivNum = 0;
      for (mlir::BlockArgument barg : b.getArguments()) {
        int lid = (ivNum == static_cast<int>(b.getNumArguments()) - 1)
                      ? primaryLoopId_
                      : (-200 - ivNum);
        bindIV(barg, SymbolicExpr::makeLoopIV(lid, "eiv" + std::to_string(ivNum)));
        ++ivNum;
      }
      analyzeBlockOps(b, primaryLoopId_);
      return;
    }
    if (inspectFortranType(rhs.getType()).isArray) {
      recordWholeArrayTarget(rhs, mlir::op2map::AccessMode::read, anchor);
    }
  }

  void mergeOrInsertAccess(AnalyzedAccess acc) {
    // Merge accesses to the same (targetKey, targetKind, mapChainKeys)
    for (auto &ex : result_.accesses) {
      if (ex.targetKey == acc.targetKey && ex.targetKind == acc.targetKind &&
          sameInstance(ex, acc) && ex.mapChainKeys == acc.mapChainKeys) {
        ex.mode = mergeAccessModes(ex.mode, acc.mode);
        for (int64_t col : acc.mapCols) {
          if (std::find(ex.mapCols.begin(), ex.mapCols.end(), col) ==
              ex.mapCols.end())
            ex.mapCols.push_back(col);
        }
        ex.mapColsAll = ex.mapColsAll || acc.mapColsAll;
        ex.mapColsDynamic = ex.mapColsDynamic || acc.mapColsDynamic;
        if (ex.componentSelector == "static" &&
            acc.componentSelector != "static")
          ex.componentSelector = acc.componentSelector;
        if (ex.localExpr.empty() && !acc.localExpr.empty())
          ex.localExpr = acc.localExpr;
        if (ex.elemBytes == 0 && acc.elemBytes > 0)
          ex.elemBytes = acc.elemBytes;
        if (ex.rank == 0 && acc.rank > 0)
          ex.rank = acc.rank;
        ex.isInteger = ex.isInteger || acc.isInteger;
        ex.isAllocatable = ex.isAllocatable || acc.isAllocatable;
        ex.isPointer = ex.isPointer || acc.isPointer;
        ex.isOptional = ex.isOptional || acc.isOptional;
        ex.isAssumedSize = ex.isAssumedSize || acc.isAssumedSize;
        ex.isGlobal = ex.isGlobal || acc.isGlobal;
        for (const auto &c : acc.calleePath) {
          if (std::find(ex.calleePath.begin(), ex.calleePath.end(), c) ==
              ex.calleePath.end())
            ex.calleePath.push_back(c);
        }
        return;
      }
    }
    result_.accesses.push_back(std::move(acc));
  }

  const FunctionInventory &inv_;
  const LoopAnalysisOptions &opts_;
  AnalyzedLoop &result_;
  int primaryLoopId_ = 0;
  int nextNestedLoopId_ = 1;

  const std::unordered_set<mlir::Operation *> *skipNested_ = nullptr;
  std::unordered_map<const void *, ExprPtr> ssaEnv_;
  std::unordered_map<const void *, ExprPtr> slotEnv_;
  std::unordered_map<const void *, int> ivSlots_;
  std::unordered_set<const void *> loopCarriedSlots_;
  std::unordered_set<const void *> handledReductionSlots_;
  // Mode of each chained scalar reduction, to reject `s = s + a; s = s * b`.
  std::unordered_map<const void *, mlir::op2map::AccessMode> reductionMode_;
  std::unordered_map<const void *, llvm::SmallVector<mlir::Operation *, 2>>
      slotLoads_;
  std::unordered_map<mlir::Operation *, mlir::op2map::AccessMode>
      guardedArrayMinMax_;
};

// Check if an outer small fixed-arity loop (e.g. DO jj=1,4) wraps a single large inner loop (DO kk=1,nel).
fir::DoLoopOp findInvertedMeshInnerLoop(fir::DoLoopOp outer) {
  if (!outer || outer.getRegion().empty())
    return nullptr;
  auto lbC = tryEvalConstInt(outer.getLowerBound());
  auto ubC = tryEvalConstInt(outer.getUpperBound());
  if (!lbC || !ubC || (*ubC - *lbC + 1) > kMaxSmallFixedArity || *ubC < *lbC)
    return nullptr;

  fir::DoLoopOp innerCandidate = nullptr;
  int innerCount = 0;
  for (mlir::Operation &op : outer.getRegion().front()) {
    if (auto inner = llvm::dyn_cast<fir::DoLoopOp>(&op)) {
      ++innerCount;
      auto iLb = tryEvalConstInt(inner.getLowerBound());
      auto iUb = tryEvalConstInt(inner.getUpperBound());
      if (!(iLb && iUb && (*iUb - *iLb + 1) <= kMaxSmallFixedArity))
        innerCandidate = inner;
    }
  }
  return (innerCount == 1) ? innerCandidate : nullptr;
}

bool isConstSmallLoop(fir::DoLoopOp dl) {
  auto lb = tryEvalConstInt(dl.getLowerBound());
  auto ub = tryEvalConstInt(dl.getUpperBound());
  return lb && ub && (*ub - *lb + 1) <= kMaxSmallFixedArity;
}

// Outermost loops nested in `outer` that have, or contain, a non-small extent.
std::vector<fir::DoLoopOp> collectNestedCandidates(fir::DoLoopOp outer) {
  std::vector<fir::DoLoopOp> found;
  walkOpsIterative<fir::DoLoopOp>(outer.getRegion(), [&](fir::DoLoopOp dl) {
    if (dl->getParentOfType<fir::DoLoopOp>() != outer)
      return;
    bool large = !isConstSmallLoop(dl);
    if (!large)
      walkOpsIterative<fir::DoLoopOp>(dl.getRegion(), [&](fir::DoLoopOp in) {
        large = large || !isConstSmallLoop(in);
      });
    if (large)
      found.push_back(dl);
  });
  return found;
}

// True if `outer` does anything besides running `inner` that matters to other
// iterations (calls, whole-array statements).
bool hasWorkOutside(fir::DoLoopOp outer, fir::DoLoopOp inner) {
  bool found = false;
  walkOpsIterative(outer.getRegion(), [&](mlir::Operation *op) {
    if (inner->isAncestor(op))
      return;
    if (llvm::isa<fir::CallOp, mlir::func::CallOp, hlfir::ElementalOp>(op))
      found = true;
    if (auto asgn = llvm::dyn_cast<hlfir::AssignOp>(op))
      found = found || inspectFortranType(asgn.getLhs().getType()).isArray ||
              static_cast<bool>(
                  asgn.getLhs().getDefiningOp<hlfir::DesignateOp>());
  });
  return found;
}

enum class NestDecision { MeshLoop, Container, Ambiguous };

// Decide whether a loop with large inner loops is itself the parallel loop
// (CSR rows, dynamic arity) or only drives the loops inside it.
NestDecision decideNest(const AnalyzedLoop &loop) {
  const auto &ev = loop.nest;
  for (const auto &iss : loop.issues)
    if (iss.code == diag::E_MPI_IN_LOOP)
      return NestDecision::Container;
  if (ev.callsLargeLoops && ev.writesViaIV == 0)
    return NestDecision::Container;
  if (ev.writesViaIV == 0)
    return ev.writesNotViaIV > 0 || ev.readsViaIV == 0
               ? NestDecision::Container
               : NestDecision::MeshLoop;
  if (ev.innerBoundUsesIV)
    return NestDecision::MeshLoop;
  if (ev.writesNotViaIV > 0)
    return NestDecision::Container;
  return ev.denseInnerWrites > 0 ? NestDecision::Ambiguous
                                 : NestDecision::MeshLoop;
}

bool isTopLevelLoop(fir::DoLoopOp dl) {
  mlir::Operation *parent = dl->getParentOp();
  while (parent && !llvm::isa<mlir::func::FuncOp>(parent)) {
    if (llvm::isa<fir::DoLoopOp>(parent))
      return false;
    parent = parent->getParentOp();
  }
  return true;
}

// Inside a loop that has its own record covering `op`.
bool isInsideAnyDoLoop(mlir::Operation *op,
                       const std::unordered_set<mlir::Operation *> &containers) {
  mlir::Operation *parent = op->getParentOp();
  while (parent && !llvm::isa<mlir::func::FuncOp>(parent)) {
    if (llvm::isa<fir::DoLoopOp, hlfir::ElementalOp, hlfir::WhereOp>(parent) &&
        !containers.count(parent))
      return true;
    parent = parent->getParentOp();
  }
  return false;
}

// Analyze a CFG natural loop (DO WHILE / EXIT / GOTO).
AnalyzedLoop analyzeCFGLoop(const CFGNaturalLoop &nl,
                            const FunctionInventory &inv,
                            const LoopAnalysisOptions &opts, int seqIdx) {
  AnalyzedLoop loop;
  loop.loopId = inv.symName + "_cfgloop_" + std::to_string(seqIdx);
  loop.enclosingFuncSym = inv.symName;
  loop.enclosingFuncDisplay = inv.displayName;
  loop.callContext = opts.callContext;
  loop.loopKind = "cfg_loop";
  loop.sourceLoc = nl.sourceLoc;
  loop.sourceLine = nl.sourceLine;
  if (nl.header && !nl.header->empty())
    loop.sourceFile = extractSourceFile(nl.header->front().getLoc());
  loop.anchorOp = nl.header && !nl.header->empty() ? &nl.header->front() : nullptr;
  loop.boundExprStr = "cfg_while_or_goto";

  bool isLinkedList = false;
  bool hasEarlyExit = false;
  bool hasDoLoopBackbone = false;
  std::string nextMapName;

  std::unordered_set<mlir::Block *> blockSet(nl.blocks.begin(), nl.blocks.end());
  int exitEdges = 0;

  // Scan blocks for linked-list pointer chasing `p = next(p)` and array accesses.
  for (mlir::Block *blk : nl.blocks) {
    for (mlir::Block *succ : blk->getSuccessors()) {
      if (!blockSet.count(succ))
        ++exitEdges;
    }
    for (mlir::Operation &op : *blk) {
      if (auto asgn = llvm::dyn_cast<hlfir::AssignOp>(&op)) {
        // Detect `icp = icpnext(icp)`!
        if (auto ld = asgn.getRhs().getDefiningOp<fir::LoadOp>()) {
          if (auto des = ld.getMemref().getDefiningOp<hlfir::DesignateOp>()) {
            if (des.getIndices().size() == 1) {
              mlir::Value idx = des.getIndices().front();
              int guard = 0;
              while (idx && guard++ < 16) {
                if (auto conv = idx.getDefiningOp<fir::ConvertOp>()) {
                  idx = conv.getValue();
                  continue;
                }
                break;
              }
              if (auto idxLd = idx ? idx.getDefiningOp<fir::LoadOp>()
                                   : fir::LoadOp()) {
                if (idxLd.getMemref() == asgn.getLhs()) {
                  isLinkedList = true;
                  if (const auto *var = inv.lookupVar(des.getMemref()))
                    nextMapName = var->shortName;
                }
              }
            }
          }
        }
      } else if (llvm::isa<mlir::func::ReturnOp>(&op)) {
        hasEarlyExit = true;
      } else if (auto call = llvm::dyn_cast<fir::CallOp>(&op)) {
        if (!call.getCalleeAttr()) {
          addIssueUnique(loop.issues,
                         {diag::E_INDIRECT_PROC_PTR_CALL,
                          DiagnosticSeverity::Error,
                          "Indirect procedure-pointer call in CFG loop",
                          "fir.call"});
        } else {
          std::string rt = classifyRuntimeCall(
              &op, call.getCalleeAttr().getRootReference(),
              opts.globalIntConstants);
          if (rt == "alloc" || rt == "dealloc" || rt == "move_alloc")
            addIssueUnique(loop.issues,
                           {diag::E_DYNAMIC_ALLOC_IN_LOOP,
                            DiagnosticSeverity::Error,
                            "Dynamic alloc in CFG loop", "fir.call"});
          else if (rt == "console_io") {
            if (opts.strictConsoleIO)
              addIssueUnique(loop.issues,
                             {diag::E_IO_IN_LOOP, DiagnosticSeverity::Error,
                              "Console I/O call in CFG loop", "fir.call"});
            else
              addIssueUnique(
                  loop.issues,
                  {diag::W_CONSOLE_IO_IN_LOOP, DiagnosticSeverity::Warning,
                   "Console write/print in CFG loop (supported in OP2 or easily disabled)",
                   "fir.call"});
          } else if (rt == "io")
            addIssueUnique(loop.issues,
                           {diag::E_IO_IN_LOOP, DiagnosticSeverity::Error,
                            "I/O call in CFG loop", "fir.call"});
          else if (rt == "mpi")
            addIssueUnique(loop.issues,
                           {diag::E_MPI_IN_LOOP, DiagnosticSeverity::Error,
                            "MPI call in CFG loop", "fir.call"});
        }
      }
    }
  }

  // Record array reads/writes inside the CFG loop so off-loop / mesh discovery sees them.
  LoopBodyAnalyzer bodyAnalyzer(inv, opts, loop, /*primaryLoopId=*/0);
  for (mlir::Block *blk : nl.blocks)
    bodyAnalyzer.analyzeBlockOps(*blk, 0);

  bodyAnalyzer.addCrossAccessConflicts();

  if (exitEdges > 1 || hasEarlyExit)
    hasDoLoopBackbone = true;

  // `do iter = ...; <mesh loops>; if (converged) exit; end do`: the loops
  // inside have their own records, this one only drives them.
  bool drivesLoops = false;
  for (mlir::Block *blk : nl.blocks)
    for (mlir::Operation &op : *blk)
      if (auto dl = llvm::dyn_cast<fir::DoLoopOp>(&op))
        drivesLoops = drivesLoops || !isConstSmallLoop(dl) ||
                      !collectNestedCandidates(dl).empty();

  if (isLinkedList) {
    addIssueUnique(loop.issues,
                   {diag::E_LINKED_LIST_TRAVERSAL, DiagnosticSeverity::Error,
                    "Linked-list pointer chasing via '" +
                        (nextMapName.empty() ? "next" : nextMapName) + "'",
                    "cf.cond_br"});
    loop.isMeshCandidate = true;
  } else if (hasEarlyExit || exitEdges > 1) {
    addIssueUnique(loop.issues,
                   {diag::E_EARLY_EXIT_OR_RETURN, DiagnosticSeverity::Error,
                    "Loop has multiple exits or early EXIT/RETURN",
                    "cf.cond_br"});
  } else {
    addIssueUnique(loop.issues,
                   {diag::E_UNSTRUCTURED_CFG_GOTO, DiagnosticSeverity::Warning,
                    "Unstructured CFG loop (DO WHILE or GOTO)", "cf.cond_br"});
  }

  (void)hasDoLoopBackbone;
  if (drivesLoops && !isLinkedList) {
    loop.nestRole = "container";
    loop.classification = mlir::op2map::LoopClassification::non_mesh;
    return loop;
  }
  loop.classification = classifyAnalyzedLoop(loop);
  return loop;
}

} // namespace

mlir::op2map::LoopClassification
classifyAnalyzedLoop(const AnalyzedLoop &loop) {
  using C = mlir::op2map::LoopClassification;

  bool hasHardNonOP2 = false;
  bool hasNearMiss = false;
  bool hasUnderdefined = false;

  for (const auto &iss : loop.issues) {
    if (iss.code == diag::E_DOUBLE_INDIRECTION ||
        iss.code == diag::E_VARIABLE_ARITY_CSR ||
        iss.code == diag::E_LINKED_LIST_TRAVERSAL ||
        iss.code == diag::E_INDIRECT_RW_CONFLICT ||
        iss.code == diag::E_INDIRECT_WRITE_CONFLICT ||
        iss.code == diag::E_LOOP_CARRIED_DEP ||
        iss.code == diag::E_STENCIL_SHIFTED_INDEX ||
        iss.code == diag::E_DYNAMIC_ALLOC_IN_LOOP ||
        iss.code == diag::E_IO_IN_LOOP ||
        iss.code == diag::E_MPI_IN_LOOP ||
        iss.code == diag::E_EARLY_EXIT_OR_RETURN ||
        iss.code == diag::E_INDIRECT_PROC_PTR_CALL ||
        iss.code == diag::E_GLOBAL_STATE_MUTATION) {
      hasHardNonOP2 = true;
    } else if (iss.code == diag::E_DOUBLE_INDIRECTION_PERMUTATION ||
               iss.code == diag::E_PERMUTATION_INDIRECT_WRITE ||
               iss.code == diag::E_ARGMIN_ARGMAX_REDUCTION ||
               iss.code == diag::E_RUNTIME_COMPONENT_INDEX ||
               iss.code == diag::E_INVERTED_ARITY_OUTER_LOOP ||
               iss.code == diag::E_SIGNED_DUAL_PURPOSE_MAP ||
               iss.code == diag::E_DYNAMIC_SET_ITERATION) {
      hasNearMiss = true;
    } else if (iss.code == diag::E_UNDERDEFINED_LOOP_BOUND ||
               iss.code == diag::E_UNDERDEFINED_INDEX_EXPR ||
               iss.code == diag::E_UNDERDEFINED_BASE_ARRAY ||
               iss.code == diag::E_UNRESOLVED_CALLEE ||
               iss.code == diag::E_SHAPE_ERASURE_UNRESOLVED ||
               iss.code == diag::E_UNSUPPORTED_HLFIR_OP ||
               iss.code == diag::E_NON_AFFINE_INDEX) {
      hasUnderdefined = true;
    } else if (iss.code == diag::E_UNSTRUCTURED_CFG_GOTO) {
      hasHardNonOP2 = true;
    }
  }

  // Determine whether this loop touches any mesh-like array data at all.
  bool touchesAnyDat = false;
  for (const auto &acc : loop.accesses) {
    if (acc.targetKind == "dat") {
      touchesAnyDat = true;
      break;
    }
  }
  if (!touchesAnyDat && !loop.isMeshCandidate) {
    if (hasHardNonOP2 || hasUnderdefined) {
      // Utility/setup/IO/string loop with zero mesh dat accesses -> non_mesh
      if (loop.hasFixedSmallTripCount || loop.accesses.empty())
        return C::non_mesh;
    }
    return C::non_mesh;
  }

  if (loop.hasFixedSmallTripCount && !loop.hasInvertedArityOuter)
    return C::non_mesh;

  if (hasHardNonOP2)
    return C::non_op2;
  if (hasUnderdefined)
    return C::underdefined;
  if (hasNearMiss)
    return C::op2_near_miss;
  return C::op2_conformant;
}

// Bind the IV of a loop enclosing the analyzed one, in SSA form and in the
// stack slot Flang keeps for the DO variable.
static void bindLoopIV(LoopBodyAnalyzer &analyzer, fir::DoLoopOp dl,
                       ExprPtr iv, int loopId) {
  analyzer.bindIV(dl.getInductionVar(), iv);
  if (dl.getRegionIterArgs().empty() || dl.getRegion().empty())
    return;
  mlir::Value iterArg = dl.getRegionIterArgs().front();
  analyzer.bindIV(iterArg, iv);
  for (mlir::Operation &op : dl.getRegion().front()) {
    if (auto st = llvm::dyn_cast<fir::StoreOp>(&op)) {
      if (st.getValue() == iterArg || st.getValue() == dl.getInductionVar()) {
        analyzer.bindSlot(st.getMemref(), iv);
        analyzer.markIVSlot(st.getMemref(), loopId);
        return;
      }
    }
  }
}

std::vector<AnalyzedLoop>
analyzeFunctionLoops(const FunctionInventory &inv,
                     const LoopAnalysisOptions &opts) {
  std::vector<AnalyzedLoop> results;
  if (inv.isDeclaration)
    return results;

  int loopSeq = 0;

  // 1. Analyze fir.do_loop nests. Loops that only drive other loops (time
  // steps, RK stages, vector components, regions) get a "container" record and
  // the loops inside them are analyzed in their own right.
  std::unordered_set<mlir::Operation *> containers;

  auto analyzeOne = [&](fir::DoLoopOp dl, const std::string &loopId,
                        const std::unordered_set<mlir::Operation *> *skipped) {
    AnalyzedLoop loop;
    loop.loopId = loopId;
    loop.enclosingFuncSym = inv.symName;
    loop.enclosingFuncDisplay = inv.displayName;
    loop.callContext = opts.callContext;
    loop.loopKind = dl.getUnordered() ? "do_unordered" : "do_loop";
    loop.sourceLoc = formatSourceLoc(dl.getLoc());
    loop.sourceLine = extractSourceLine(dl.getLoc());
    loop.sourceFile = extractSourceFile(dl.getLoc());
    loop.anchorOp = dl;

    // Check for inverted small-arity outer loop wrapping a mesh loop (e.g. DO jj=1,4; DO kk=1,nel)
    fir::DoLoopOp primaryLoop = dl;
    fir::DoLoopOp invertedInner = findInvertedMeshInnerLoop(dl);
    if (invertedInner && (skipped || hasWorkOutside(dl, invertedInner)))
      invertedInner = nullptr;
    if (invertedInner) {
      primaryLoop = invertedInner;
      loop.hasInvertedArityOuter = true;
      addIssueUnique(loop.issues,
                     {diag::E_INVERTED_ARITY_OUTER_LOOP,
                      DiagnosticSeverity::Info,
                      "Small fixed-arity outer loop wraps primary mesh loop",
                      "fir.do_loop"});
    }

    auto lbC = tryEvalConstInt(primaryLoop.getLowerBound());
    auto ubC = tryEvalConstInt(primaryLoop.getUpperBound());
    auto stepC = tryEvalConstInt(primaryLoop.getStep());

    LoopBodyAnalyzer analyzer(inv, opts, loop, /*primaryLoopId=*/0);
    analyzer.setSkippedNestedLoops(skipped);
    // Small constant loops around this one select components (`do i = 1, 3`).
    int outerId = 900;
    for (auto parent = dl->getParentOfType<fir::DoLoopOp>(); parent;
         parent = parent->getParentOfType<fir::DoLoopOp>()) {
      auto pLb = tryEvalConstInt(parent.getLowerBound());
      auto pUb = tryEvalConstInt(parent.getUpperBound());
      if (!isConstSmallLoop(parent) || !pLb || !pUb)
        continue;
      auto iv = SymbolicExpr::makeLoopIV(outerId, "outer" + std::to_string(outerId - 900),
                                         /*isFixedSmall=*/true, *pLb, *pUb);
      bindLoopIV(analyzer, parent, iv, outerId++);
    }
    loop.lowerBound = analyzer.evalVal(primaryLoop.getLowerBound());
    loop.upperBound = analyzer.evalVal(primaryLoop.getUpperBound());
    loop.step = analyzer.evalVal(primaryLoop.getStep());

    loop.boundExprStr = (loop.lowerBound ? loop.lowerBound->toString() : "?") +
                        ".." +
                        (loop.upperBound ? loop.upperBound->toString() : "?");
    if (stepC && *stepC != 1)
      loop.boundExprStr += ":" + std::to_string(*stepC);

    if (lbC && ubC && *ubC >= *lbC) {
      loop.constTripCount = *ubC - *lbC + 1;
      if (loop.constTripCount <= kMaxSmallFixedArity)
        loop.hasFixedSmallTripCount = true;
    }

    if (loop.upperBound && loop.upperBound->kind == ExprKind::ScalarVar) {
      loop.inferredExtentKey = loop.upperBound->canonicalKey;
      loop.inferredExtentName = loop.upperBound->name;
      loop.isMeshCandidate = true;
    } else if (loop.upperBound &&
               loop.upperBound->kind == ExprKind::ArrayRead &&
               !loop.upperBound->name.empty()) {
      // Region/zone slice range bounds such as:
      //   do c = Grid%region%f_cell(n_regions), Grid%region%l_cell(n_regions)
      //   do s = Grid%region%f_face(reg),       Grid%region%l_face(reg)
      // Treat as a mesh-subset iteration range keyed by the upper range array
      // and its loop-invariant selector!
      std::string arrLeaf = loop.upperBound->name;
      auto pPos = arrLeaf.rfind('%');
      if (pPos != std::string::npos && pPos + 1 < arrLeaf.size())
        arrLeaf = arrLeaf.substr(pPos + 1);
      // Sanitize selector expressions (replacing '%', '+', spaces, etc.) so
      // `extractLeafName` does not split on '%' inside the selector!
      auto sanitizeSel = [](const std::string &raw) {
        std::string s;
        s.reserve(raw.size());
        for (char c : raw) {
          if (std::isalnum(static_cast<unsigned char>(c)) || c == '_')
            s.push_back(c);
          else if (c == '+')
            s += "_p";
          else if (c == '-')
            s += "_m";
          else
            s.push_back('_');
        }
        return s;
      };
      std::string selStr;
      for (const auto &sub : loop.upperBound->subscripts) {
        if (!selStr.empty())
          selStr += "_";
        selStr += sanitizeSel(sub ? sub->toString() : "x");
      }
      // Also check if lowerBound is a matching range array with a different selector
      // (e.g. f_cell(1)..l_cell(n_bnd_regions) vs f_cell(n_regions)..l_cell(n_regions+1)).
      std::string lbSelStr;
      if (loop.lowerBound && loop.lowerBound->kind == ExprKind::ArrayRead) {
        for (const auto &sub : loop.lowerBound->subscripts) {
          if (!lbSelStr.empty())
            lbSelStr += "_";
          lbSelStr += sanitizeSel(sub ? sub->toString() : "x");
        }
      }
      std::string rangeTag = arrLeaf;
      if (!selStr.empty()) {
        if (!lbSelStr.empty() && lbSelStr != selStr)
          rangeTag += "_" + lbSelStr + "_to_" + selStr;
        else
          rangeTag += "_" + selStr;
      }
      loop.inferredExtentKey =
          "range:" + loop.upperBound->canonicalKey + ":" + rangeTag;
      loop.inferredExtentName = rangeTag;
      loop.isMeshCandidate = true;
    } else if (loop.upperBound && loop.upperBound->kind == ExprKind::Affine &&
               loop.upperBound->affineScale == 1 &&
               loop.upperBound->affineBase &&
               loop.upperBound->affineBase->kind == ExprKind::ScalarVar) {
      loop.inferredExtentKey = loop.upperBound->affineBase->canonicalKey;
      loop.inferredExtentName = loop.upperBound->affineBase->name;
      loop.isMeshCandidate = true;
    } else if (loop.upperBound && loop.upperBound->kind == ExprKind::Unknown) {
      addIssueUnique(loop.issues,
                     {diag::E_UNDERDEFINED_LOOP_BOUND,
                      DiagnosticSeverity::Warning,
                      "Could not resolve loop upper bound: " +
                          loop.upperBound->toString(),
                      "fir.do_loop"});
    }

    if (invertedInner) {
      // Bind outer small fixed-arity IV before analyzing inner primary loop!
      auto oLb = tryEvalConstInt(dl.getLowerBound()).value_or(1);
      auto oUb = tryEvalConstInt(dl.getUpperBound()).value_or(4);
      auto outerIV = SymbolicExpr::makeLoopIV(999, "outer_k",
                                              /*isFixedSmall=*/true, oLb, oUb);
      bindLoopIV(analyzer, dl, outerIV, 999);
    }

    analyzer.analyzeDoLoopRegion(primaryLoop, /*loopId=*/0,
                                 /*isPrimaryLoop=*/true);

    // Check if loop had a non-unit step
    if (stepC && *stepC != 1) {
      addIssueUnique(loop.issues,
                     {diag::E_NON_AFFINE_INDEX, DiagnosticSeverity::Warning,
                      "Non-unit loop step " + std::to_string(*stepC),
                      "fir.do_loop"});
    }

    analyzer.addCrossAccessConflicts();
    loop.classification = classifyAnalyzedLoop(loop);
    return loop;
  };

  struct PendingLoop {
    fir::DoLoopOp op;
    std::string parentId;
    bool ambiguous = false;
  };
  std::vector<PendingLoop> pending;
  for (fir::DoLoopOp dl : llvm::reverse(inv.doLoops))
    if (isTopLevelLoop(dl))
      pending.push_back({dl, "", false});

  while (!pending.empty()) {
    PendingLoop cur = pending.back();
    pending.pop_back();
    std::string loopId = inv.symName + "_loop_" + std::to_string(++loopSeq);
    AnalyzedLoop loop = analyzeOne(cur.op, loopId, nullptr);
    std::vector<fir::DoLoopOp> nested = collectNestedCandidates(cur.op);

    NestDecision decision = NestDecision::MeshLoop;
    bool drivesCallees =
        loop.nest.callsLargeLoops && loop.nest.writesViaIV == 0;
    if (!cur.ambiguous && (!nested.empty() || drivesCallees) &&
        !loop.hasInvertedArityOuter)
      decision = isConstSmallLoop(cur.op) ? NestDecision::Container
                                          : decideNest(loop);
    if (decision == NestDecision::Container) {
      std::unordered_set<mlir::Operation *> skipped;
      for (fir::DoLoopOp n : nested)
        skipped.insert(n.getOperation());
      auto evidence = loop.nest;
      loop = analyzeOne(cur.op, loopId, &skipped);
      loop.nest = evidence;
      loop.nestRole = "container";
      // Dependences between a driver loop's iterations are expected.
      llvm::erase_if(loop.issues, [](const DiagnosticItem &iss) {
        return iss.code == diag::E_LOOP_CARRIED_DEP ||
               iss.code == diag::E_INDIRECT_RW_CONFLICT ||
               iss.code == diag::E_INDIRECT_WRITE_CONFLICT ||
               iss.code == diag::E_UNDERDEFINED_LOOP_BOUND ||
               iss.code == diag::E_STENCIL_SHIFTED_INDEX;
      });
      loop.classification = mlir::op2map::LoopClassification::non_mesh;
      containers.insert(cur.op.getOperation());
    } else if (cur.ambiguous) {
      loop.nestRole = "ambiguous_inner";
    } else if (!cur.parentId.empty()) {
      loop.nestRole = "nested_primary";
    }
    if (decision == NestDecision::Ambiguous)
      addIssueUnique(loop.issues,
                     {diag::W_AMBIGUOUS_LOOP_NEST, DiagnosticSeverity::Info,
                      "Dense 2-D nest: either loop could be the mesh loop; "
                      "compare trip counts",
                      "fir.do_loop"});
    loop.parentLoopId = cur.parentId;
    if (decision != NestDecision::MeshLoop)
      for (fir::DoLoopOp n : llvm::reverse(nested))
        pending.push_back({n, loopId, decision == NestDecision::Ambiguous});
    results.push_back(std::move(loop));
  }

  // 2. Analyze unstructured CFG natural loops (DO WHILE, EXIT, GOTO).
  int cfgSeq = 0;
  for (const auto &nl : inv.cfgLoops) {
    results.push_back(analyzeCFGLoop(nl, inv, opts, ++cfgSeq));
  }

  // 3. Analyze standalone whole-array ops outside explicit DO loops.
  int waSeq = 0;
  for (mlir::Operation *op : inv.wholeArrayOps) {
    if (isInsideAnyDoLoop(op, containers))
      continue;
    // Skip hlfir.elemental that feeds directly into an hlfir.assign (we analyze the assign).
    if (llvm::isa<hlfir::ElementalOp>(op)) {
      bool feedsAssign = false;
      for (mlir::Operation *u : op->getUsers()) {
        if (llvm::isa<hlfir::AssignOp>(u))
          feedsAssign = true;
      }
      if (feedsAssign)
        continue;
    }

    AnalyzedLoop loop;
    loop.loopId = inv.symName + "_arrayop_" + std::to_string(++waSeq);
    loop.enclosingFuncSym = inv.symName;
    loop.enclosingFuncDisplay = inv.displayName;
    loop.callContext = opts.callContext;
    loop.loopKind =
        llvm::isa<hlfir::SumOp, hlfir::MinvalOp, hlfir::MaxvalOp,
                  hlfir::CountOp, hlfir::AnyOp, hlfir::AllOp, hlfir::ProductOp>(
            op)
            ? "array_reduction"
            : "whole_array";
    loop.sourceLoc = formatSourceLoc(op->getLoc());
    loop.sourceLine = extractSourceLine(op->getLoc());
    loop.sourceFile = extractSourceFile(op->getLoc());
    loop.anchorOp = op;
    loop.boundExprStr = "whole_array";

    LoopBodyAnalyzer analyzer(inv, opts, loop, /*primaryLoopId=*/0);
    analyzer.analyzeWholeArrayOp(op);

    // Infer extent from the first dat's declared extent if present.
    for (const auto &acc : loop.accesses) {
      if (acc.targetKind == "dat" && !acc.targetDeclaredExtents.empty()) {
        const auto &ext = acc.targetDeclaredExtents.back();
        if (ext && ext->kind == ExprKind::ScalarVar) {
          loop.inferredExtentKey = ext->canonicalKey;
          loop.inferredExtentName = ext->name;
          loop.boundExprStr = "1.." + ext->name;
          loop.isMeshCandidate = true;
          break;
        }
      }
    }

    loop.classification = classifyAnalyzedLoop(loop);
    if (!loop.accesses.empty())
      results.push_back(std::move(loop));
  }

  return results;
}

//===----------------------------------------------------------------------===//
// Standalone MLIR Pass `--fua-loop-analysis` for Lit tests & fua-opt
//===----------------------------------------------------------------------===//

namespace {

struct FUALoopAnalysisPass
    : public mlir::PassWrapper<FUALoopAnalysisPass,
                               mlir::OperationPass<mlir::ModuleOp>> {
  MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(FUALoopAnalysisPass)

  llvm::StringRef getArgument() const final { return "fua-loop-analysis"; }
  llvm::StringRef getDescription() const final {
    return "Run intraprocedural HLFIR loop & whole-array analysis and emit op2map.catalog";
  }

  void getDependentDialects(mlir::DialectRegistry &registry) const override {
    registry.insert<mlir::op2map::OP2MapDialect>();
  }

  void runOnOperation() override {
    mlir::ModuleOp module = getOperation();
    mlir::OpBuilder builder(&getContext());
    builder.setInsertionPointToEnd(module.getBody());

    auto catalog = mlir::op2map::CatalogOp::create(
        builder, module.getLoc(), builder.getStringAttr("single_tu"));
    catalog.getBody().emplaceBlock();
    mlir::OpBuilder catBuilder =
        mlir::OpBuilder::atBlockEnd(&catalog.getBody().front());

    std::unordered_set<std::string> emittedSets;

    for (mlir::func::FuncOp fn : module.getOps<mlir::func::FuncOp>()) {
      if (fn.isDeclaration())
        continue;
      FunctionInventory inv = buildFunctionInventory(fn);
      auto loops = analyzeFunctionLoops(inv);
      for (const auto &lp : loops) {
        std::optional<mlir::FlatSymbolRefAttr> iterSetRef;
        if (!lp.inferredExtentName.empty()) {
          std::string setSym = "set_" + lp.inferredExtentName;
          std::replace_if(
              setSym.begin(), setSym.end(),
              [](char c) { return !std::isalnum(static_cast<unsigned char>(c)) && c != '_'; },
              '_');
          if (emittedSets.insert(setSym).second) {
            mlir::op2map::SetOp::create(
                catBuilder, module.getLoc(), catBuilder.getStringAttr(setSym),
                catBuilder.getStringAttr(lp.inferredExtentName),
                mlir::FlatSymbolRefAttr(), mlir::StringAttr(),
                catBuilder.getBoolAttr(false),
                catBuilder.getStringAttr("inferred_local"),
                catBuilder.getStringAttr("loop_bound"));
          }
          iterSetRef = mlir::FlatSymbolRefAttr::get(&getContext(), setSym);
        }

        llvm::SmallVector<mlir::Attribute> accAttrs;
        for (const auto &a : lp.accesses) {
          llvm::SmallVector<mlir::Attribute> mapChainAttrs;
          for (const auto &m : a.mapChainNames)
            mapChainAttrs.push_back(catBuilder.getStringAttr(m));
          llvm::SmallVector<mlir::Attribute> colAttrs;
          for (int64_t c : a.mapCols)
            colAttrs.push_back(catBuilder.getI64IntegerAttr(c));
          llvm::SmallVector<mlir::Attribute> calleeAttrs;
          for (const auto &c : a.calleePath)
            calleeAttrs.push_back(catBuilder.getStringAttr(c));

          accAttrs.push_back(mlir::op2map::AccessAttr::get(
              &getContext(), catBuilder.getStringAttr(a.targetName),
              catBuilder.getStringAttr(a.targetKind), a.mode,
              a.indirectionDepth, catBuilder.getArrayAttr(mapChainAttrs),
              catBuilder.getArrayAttr(colAttrs),
              catBuilder.getStringAttr(a.componentSelector),
              catBuilder.getArrayAttr(calleeAttrs)));
        }

        llvm::SmallVector<mlir::Attribute> issAttrs;
        for (const auto &iss : lp.issues) {
          issAttrs.push_back(mlir::op2map::IssueAttr::get(
              &getContext(), catBuilder.getStringAttr(iss.code),
              catBuilder.getStringAttr(severityToString(iss.severity)),
              catBuilder.getStringAttr(iss.detail),
              catBuilder.getStringAttr(iss.opKind)));
        }

        auto cls = lp.classification;
        if (cls == mlir::op2map::LoopClassification::op2_conformant &&
            !iterSetRef.has_value()) {
          // Ensure verifier invariant holds in single-TU pass without global set inference.
          std::string fallbackSet = "set_implicit";
          if (emittedSets.insert(fallbackSet).second) {
            mlir::op2map::SetOp::create(
                catBuilder, module.getLoc(), catBuilder.getStringAttr(fallbackSet),
                catBuilder.getStringAttr("implicit"), mlir::FlatSymbolRefAttr(),
                mlir::StringAttr(), catBuilder.getBoolAttr(false),
                catBuilder.getStringAttr("low"),
                catBuilder.getStringAttr("whole_array"));
          }
          iterSetRef = mlir::FlatSymbolRefAttr::get(&getContext(), fallbackSet);
        }

        mlir::op2map::LoopOp::create(
            catBuilder, module.getLoc(), catBuilder.getStringAttr(lp.loopId),
            catBuilder.getStringAttr(lp.enclosingFuncDisplay),
            catBuilder.getStringAttr(lp.callContext),
            catBuilder.getStringAttr(lp.loopKind),
            mlir::op2map::LoopClassificationAttr::get(&getContext(), cls),
            iterSetRef.value_or(mlir::FlatSymbolRefAttr()),
            catBuilder.getStringAttr(lp.boundExprStr),
            catBuilder.getArrayAttr(accAttrs),
            catBuilder.getArrayAttr(issAttrs),
            catBuilder.getStringAttr(lp.sourceLoc));
      }
    }
  }
};

} // namespace

void registerFUALoopAnalysisPass() {
  mlir::PassRegistration<FUALoopAnalysisPass>();
}

} // namespace fua

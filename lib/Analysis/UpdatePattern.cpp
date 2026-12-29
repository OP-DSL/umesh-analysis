//===- UpdatePattern.cpp - Self-update (INC/MIN/MAX) recognition ----------===//

#include "FUA/Analysis/UpdatePattern.h"
#include "FUA/Analysis/HLFIRInventory.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "llvm/ADT/SmallPtrSet.h"

namespace fua {

namespace {

using Mode = mlir::op2map::AccessMode;

constexpr int kMaxCompareDepth = 24;
constexpr int kMaxLeaves = 4096;

bool isFloatLike(mlir::Type t) {
  return llvm::isa<mlir::FloatType, mlir::ComplexType>(t);
}

// Strip parentheses and same-class numeric conversions (real(4) <-> real(8)).
mlir::Value stripNumeric(mlir::Value v) {
  for (int guard = 0; v && guard < 64; ++guard) {
    if (auto nr = v.getDefiningOp<hlfir::NoReassocOp>()) {
      v = nr.getVal();
      continue;
    }
    if (auto conv = v.getDefiningOp<fir::ConvertOp>()) {
      mlir::Type from = conv.getValue().getType(), to = conv.getType();
      if ((isFloatLike(from) && isFloatLike(to)) ||
          (llvm::isa<mlir::IntegerType>(from) &&
           llvm::isa<mlir::IntegerType>(to))) {
        v = conv.getValue();
        continue;
      }
    }
    break;
  }
  return v;
}

// A value together with the hlfir.elemental whose body it is evaluated in.
struct ScopedValue {
  mlir::Value value;
  hlfir::ElementalOp elemental;
  bool positive = true;
};

bool indicesAreElementalArgs(mlir::OperandRange indices,
                             hlfir::ElementalOp elem) {
  if (!elem)
    return false;
  mlir::Block *body = elem.getBody();
  if (!body || indices.size() != body->getNumArguments())
    return false;
  for (auto [idx, arg] : llvm::zip(indices, body->getArguments())) {
    mlir::Value v = idx;
    while (auto conv = v.getDefiningOp<fir::ConvertOp>())
      v = conv.getValue();
    if (v != arg)
      return false;
  }
  return true;
}

// Step from an array expression to the element it yields. `v` must be an
// hlfir.elemental result; parentheses are looked through.
bool enterElemental(mlir::Value v, ScopedValue &out) {
  v = stripNumeric(v);
  auto elem = v ? v.getDefiningOp<hlfir::ElementalOp>() : hlfir::ElementalOp();
  if (!elem || !elem.getBody())
    return false;
  auto yield =
      llvm::dyn_cast<hlfir::YieldElementOp>(elem.getBody()->getTerminator());
  if (!yield)
    return false;
  out.value = yield.getElementValue();
  out.elemental = elem;
  return true;
}

// Resolve parentheses and element-wise applies of other elementals.
ScopedValue canonicalize(ScopedValue sv) {
  for (int guard = 0; guard < 256; ++guard) {
    sv.value = stripNumeric(sv.value);
    auto apply = sv.value ? sv.value.getDefiningOp<hlfir::ApplyOp>()
                          : hlfir::ApplyOp();
    if (!apply || !indicesAreElementalArgs(apply.getIndices(), sv.elemental))
      return sv;
    ScopedValue inner = sv;
    if (!enterElemental(apply.getExpr(), inner))
      return sv;
    inner.positive = sv.positive;
    sv = inner;
  }
  return sv;
}

fir::LoadOp getSelfLoad(const ScopedValue &sv, mlir::Value lhsMem) {
  auto ld = sv.value ? sv.value.getDefiningOp<fir::LoadOp>() : fir::LoadOp();
  if (!ld)
    return nullptr;
  mlir::Value mem = ld.getMemref();
  if (!sv.elemental)
    return sameValueInStatement(mem, lhsMem) ? ld : fir::LoadOp();
  // Element-wise: `slice(i)` where slice is the assigned section.
  auto des = mem.getDefiningOp<hlfir::DesignateOp>();
  if (!des || des.getComponent().has_value() ||
      !indicesAreElementalArgs(des.getIndices(), sv.elemental))
    return nullptr;
  return sameValueInStatement(des.getMemref(), lhsMem) ? ld : fir::LoadOp();
}

enum class ExtremumKind { None, Min, Max };

// MIN/MAX as arith min/max ops or Flang's cmp + select lowering.
// `cmpOperands` receives the compared values, which may be separate loads.
ExtremumKind
matchExtremum(mlir::Value v, mlir::Value &a, mlir::Value &b,
              llvm::SmallVectorImpl<mlir::Value> *cmpOperands = nullptr) {
  mlir::Operation *def = v ? v.getDefiningOp() : nullptr;
  if (!def)
    return ExtremumKind::None;
  if (llvm::isa<mlir::arith::MinimumFOp, mlir::arith::MinNumFOp,
                mlir::arith::MinSIOp>(def)) {
    a = def->getOperand(0);
    b = def->getOperand(1);
    return ExtremumKind::Min;
  }
  if (llvm::isa<mlir::arith::MaximumFOp, mlir::arith::MaxNumFOp,
                mlir::arith::MaxSIOp>(def)) {
    a = def->getOperand(0);
    b = def->getOperand(1);
    return ExtremumKind::Max;
  }
  auto sel = llvm::dyn_cast<mlir::arith::SelectOp>(def);
  if (!sel)
    return ExtremumKind::None;
  bool lt = false, gt = false;
  mlir::Value cl, cr;
  if (auto cmp = sel.getCondition().getDefiningOp<mlir::arith::CmpFOp>()) {
    using P = mlir::arith::CmpFPredicate;
    P p = cmp.getPredicate();
    lt = p == P::OLT || p == P::OLE || p == P::ULT || p == P::ULE;
    gt = p == P::OGT || p == P::OGE || p == P::UGT || p == P::UGE;
    cl = cmp.getLhs();
    cr = cmp.getRhs();
  } else if (auto cmp =
                 sel.getCondition().getDefiningOp<mlir::arith::CmpIOp>()) {
    using P = mlir::arith::CmpIPredicate;
    P p = cmp.getPredicate();
    lt = p == P::slt || p == P::sle;
    gt = p == P::sgt || p == P::sge;
    cl = cmp.getLhs();
    cr = cmp.getRhs();
  }
  if (!lt && !gt)
    return ExtremumKind::None;
  a = sel.getTrueValue();
  b = sel.getFalseValue();
  bool straight = sameValueInStatement(a, cl) && sameValueInStatement(b, cr);
  bool swapped = sameValueInStatement(a, cr) && sameValueInStatement(b, cl);
  if (!straight && !swapped)
    return ExtremumKind::None;
  if (cmpOperands)
    cmpOperands->append({cl, cr});
  return (lt == straight) ? ExtremumKind::Min : ExtremumKind::Max;
}

// A load that also feeds something else is a genuine read as well.
bool onlyFeedsExtremum(mlir::Operation *ld) {
  return llvm::all_of(ld->getUsers(), [](mlir::Operation *u) {
    return llvm::isa<mlir::arith::CmpFOp, mlir::arith::CmpIOp,
                     mlir::arith::SelectOp, mlir::arith::MinimumFOp,
                     mlir::arith::MinNumFOp, mlir::arith::MinSIOp,
                     mlir::arith::MaximumFOp, mlir::arith::MaxNumFOp,
                     mlir::arith::MaxSIOp, hlfir::NoReassocOp,
                     fir::ConvertOp>(u);
  });
}

} // namespace

bool sameValueInStatement(mlir::Value a, mlir::Value b, int depth) {
  if (a == b)
    return true;
  if (!a || !b || depth > kMaxCompareDepth || a.getType() != b.getType()) {
    // hlfir.declare results differ in type (box vs ref) but name one variable.
    if (a && b && a.getDefiningOp() && a.getDefiningOp() == b.getDefiningOp() &&
        llvm::isa<hlfir::DeclareOp>(a.getDefiningOp()))
      return true;
    return false;
  }
  mlir::Operation *da = a.getDefiningOp(), *db = b.getDefiningOp();
  if (!da || !db)
    return false; // distinct block arguments
  if (da == db)
    return llvm::isa<hlfir::DeclareOp>(da);
  if (a.getType().isIntOrIndex()) {
    auto ca = tryEvalConstInt(a), cb = tryEvalConstInt(b);
    if (ca && cb)
      return *ca == *cb;
  }
  if (da->getName() != db->getName() ||
      da->getNumOperands() != db->getNumOperands() ||
      da->getNumRegions() != 0 || db->getNumRegions() != 0 ||
      llvm::cast<mlir::OpResult>(a).getResultNumber() !=
          llvm::cast<mlir::OpResult>(b).getResultNumber() ||
      da->getAttrDictionary() != db->getAttrDictionary())
    return false;
  // Two declares/allocas are two variables; other effects are not comparable.
  if (llvm::isa<hlfir::DeclareOp, fir::AllocaOp, fir::AllocMemOp>(da))
    return false;
  if (!llvm::isa<fir::LoadOp, hlfir::DesignateOp>(da) &&
      !mlir::isMemoryEffectFree(da))
    return false;
  for (auto [oa, ob] : llvm::zip(da->getOperands(), db->getOperands()))
    if (!sameValueInStatement(oa, ob, depth + 1))
      return false;
  return true;
}

UpdateMatch matchSelfUpdate(mlir::Value lhsMem, mlir::Value rhs) {
  UpdateMatch result;
  if (!lhsMem || !rhs)
    return result;

  ScopedValue root;
  root.value = rhs;
  ScopedValue entered;
  if (enterElemental(rhs, entered))
    root = entered;
  root = canonicalize(root);

  // MIN / MAX, including nested extrema of the same kind.
  mlir::Value a, b;
  llvm::SmallVector<mlir::Value, 4> compared;
  ExtremumKind kind = matchExtremum(root.value, a, b, &compared);
  if (kind != ExtremumKind::None) {
    llvm::SmallVector<ScopedValue, 8> work;
    work.push_back({b, root.elemental, true});
    work.push_back({a, root.elemental, true});
    bool foundOperand = false;
    auto addSelf = [&](mlir::Operation *ld) {
      if (!llvm::is_contained(result.selfLoads, ld) && onlyFeedsExtremum(ld))
        result.selfLoads.push_back(ld);
    };
    int guard = 0;
    while (!work.empty() && guard++ < kMaxLeaves) {
      ScopedValue sv = canonicalize(work.pop_back_val());
      mlir::Value x, y;
      if (matchExtremum(sv.value, x, y, &compared) == kind) {
        work.push_back({y, sv.elemental, true});
        work.push_back({x, sv.elemental, true});
      } else if (auto ld = getSelfLoad(sv, lhsMem)) {
        foundOperand = true;
        addSelf(ld);
      }
    }
    for (mlir::Value c : compared) {
      ScopedValue sv = canonicalize({c, root.elemental, true});
      if (auto ld = getSelfLoad(sv, lhsMem))
        addSelf(ld);
    }
    if (foundOperand)
      result.mode = kind == ExtremumKind::Min ? Mode::min : Mode::max;
    return result;
  }

  // Flatten the +/- tree. The location must appear exactly once, added.
  llvm::SmallVector<ScopedValue, 16> work{root};
  int positiveSelf = 0, negativeSelf = 0, guard = 0;
  bool sawSum = false;
  while (!work.empty()) {
    if (guard++ > kMaxLeaves)
      return UpdateMatch{};
    ScopedValue sv = canonicalize(work.pop_back_val());
    mlir::Operation *def = sv.value ? sv.value.getDefiningOp() : nullptr;
    if (def && llvm::isa<mlir::arith::AddFOp, mlir::arith::AddIOp,
                         fir::AddcOp>(def)) {
      sawSum = true;
      work.push_back({def->getOperand(1), sv.elemental, sv.positive});
      work.push_back({def->getOperand(0), sv.elemental, sv.positive});
      continue;
    }
    if (def && llvm::isa<mlir::arith::SubFOp, mlir::arith::SubIOp,
                         fir::SubcOp>(def)) {
      sawSum = true;
      work.push_back({def->getOperand(1), sv.elemental, !sv.positive});
      work.push_back({def->getOperand(0), sv.elemental, sv.positive});
      continue;
    }
    if (def && llvm::isa<mlir::arith::NegFOp, fir::NegcOp>(def)) {
      work.push_back({def->getOperand(0), sv.elemental, !sv.positive});
      continue;
    }
    if (auto ld = getSelfLoad(sv, lhsMem)) {
      if (!ld->hasOneUse())
        return UpdateMatch{};
      result.selfLoads.push_back(ld);
      ++(sv.positive ? positiveSelf : negativeSelf);
    }
  }
  if (sawSum && positiveSelf == 1 && negativeSelf == 0) {
    result.mode = Mode::inc;
    return result;
  }
  return UpdateMatch{};
}

mlir::Operation *findConsumingUpdate(mlir::Operation *load) {
  if (!load || load->getNumResults() != 1)
    return nullptr;
  llvm::SmallPtrSet<mlir::Operation *, 32> seen;
  llvm::SmallVector<mlir::Value, 16> work{load->getResult(0)};
  int guard = 0;
  while (!work.empty() && guard++ < kMaxLeaves) {
    mlir::Value v = work.pop_back_val();
    for (mlir::Operation *user : v.getUsers()) {
      if (!seen.insert(user).second)
        continue;
      mlir::Value lhs, rhs;
      if (auto asgn = llvm::dyn_cast<hlfir::AssignOp>(user)) {
        lhs = asgn.getLhs();
        rhs = asgn.getRhs();
      } else if (auto st = llvm::dyn_cast<fir::StoreOp>(user)) {
        lhs = st.getMemref();
        rhs = st.getValue();
      }
      if (lhs) {
        if (rhs != v)
          continue;
        UpdateMatch m = matchSelfUpdate(lhs, rhs);
        if (m.isUpdate() && llvm::is_contained(m.selfLoads, load))
          return user;
        continue;
      }
      if (auto yield = llvm::dyn_cast<hlfir::YieldElementOp>(user)) {
        if (auto elem = yield->getParentOfType<hlfir::ElementalOp>())
          work.push_back(elem.getResult());
        continue;
      }
      bool passThrough =
          llvm::isa<hlfir::NoReassocOp, hlfir::ApplyOp, fir::ConvertOp,
                    fir::AddcOp, fir::SubcOp, fir::NegcOp>(user) ||
          (user->getDialect() &&
           user->getDialect()->getNamespace() == "arith");
      if (passThrough)
        for (mlir::Value r : user->getResults())
          work.push_back(r);
    }
  }
  return nullptr;
}

bool isGuardedExtremumLoad(mlir::Operation *load) {
  auto ld = llvm::dyn_cast_or_null<fir::LoadOp>(load);
  if (!ld || !ld->hasOneUse())
    return false;
  mlir::Operation *cmp = *ld->getUsers().begin();
  if (auto cf = llvm::dyn_cast<mlir::arith::CmpFOp>(cmp)) {
    using P = mlir::arith::CmpFPredicate;
    P p = cf.getPredicate();
    if (p == P::OEQ || p == P::UEQ || p == P::ONE || p == P::UNE)
      return false;
  } else if (auto ci = llvm::dyn_cast<mlir::arith::CmpIOp>(cmp)) {
    using P = mlir::arith::CmpIPredicate;
    if (ci.getPredicate() == P::eq || ci.getPredicate() == P::ne)
      return false;
  } else {
    return false;
  }
  if (!cmp->hasOneUse())
    return false;
  auto ifOp = llvm::dyn_cast<fir::IfOp>(*cmp->getUsers().begin());
  if (!ifOp || ifOp.getThenRegion().empty())
    return false;
  mlir::Value candidate = cmp->getOperand(0) == ld.getResult()
                              ? cmp->getOperand(1)
                              : cmp->getOperand(0);
  // The guarded block must store exactly the compared candidate.
  for (mlir::Operation &op : ifOp.getThenRegion().front()) {
    auto asgn = llvm::dyn_cast<hlfir::AssignOp>(&op);
    if (asgn && sameValueInStatement(asgn.getLhs(), ld.getMemref()) &&
        sameValueInStatement(asgn.getRhs(), candidate))
      return true;
  }
  return false;
}

} // namespace fua

//===- HLFIRInventory.cpp - Per-function HLFIR/FIR structural index -------===//

#include "FUA/Analysis/HLFIRInventory.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/IR/Dominance.h"

#include <algorithm>
#include <queue>
#include <unordered_set>

namespace fua {

std::string demangleFlangSymbol(llvm::StringRef mangled) {
  if (mangled.starts_with("_QM")) {
    llvm::StringRef rest = mangled.drop_front(3);
    // Patterns: _QM<mod>P<proc>, _QM<mod>E<var>, _QM<mod>EC<param>, _QM<mod>F<proc>E<local>
    auto pPos = rest.find('P');
    auto ePos = rest.find('E');
    auto fPos = rest.find('F');
    auto tPos = rest.find('T');
    size_t split = std::min({pPos, ePos, fPos, tPos});
    if (split != llvm::StringRef::npos) {
      std::string mod = rest.take_front(split).str();
      llvm::StringRef tail = rest.drop_front(split);
      if (tail.starts_with("EC"))
        return mod + "::" + tail.drop_front(2).str();
      if (tail.starts_with("P") || tail.starts_with("E") ||
          tail.starts_with("T"))
        return mod + "::" + tail.drop_front(1).str();
      if (tail.starts_with("F")) {
        auto e2 = tail.find('E', 1);
        if (e2 != llvm::StringRef::npos)
          return mod + "::" + tail.slice(1, e2).str() + "::" +
                 tail.drop_front(e2 + 1).str();
        return mod + "::" + tail.drop_front(1).str();
      }
    }
  }
  if (mangled.starts_with("_QP"))
    return mangled.drop_front(3).str();
  if (mangled.starts_with("_QQmain"))
    return "PROGRAM_MAIN";
  return mangled.str();
}

std::string extractShortVarName(llvm::StringRef uniqName) {
  if (uniqName.empty())
    return "";
  // Search from end for 'EC' or 'E' after Flang prefix
  if (uniqName.starts_with("_Q")) {
    auto pos = uniqName.rfind("EC");
    if (pos != llvm::StringRef::npos && pos + 2 < uniqName.size()) {
      // Ensure previous char isn't lowercase (Flang uses uppercase delimiters)
      if (pos == 0 || !std::islower(static_cast<unsigned char>(uniqName[pos - 1])) ||
          uniqName[pos - 1] == 'd' || uniqName[pos - 1] == 's' || true) {
        // Better: scan forward over _QM<mod> / F<fn> segments.
      }
    }
    // Accurate Flang uniq_name parser: segments separated by uppercase tags M, F, P, E, EC, T.
    size_t lastTagEnd = 0;
    for (size_t i = 2; i < uniqName.size(); ++i) {
      char c = uniqName[i];
      if (c == 'E') {
        if (i + 1 < uniqName.size() && uniqName[i + 1] == 'C') {
          lastTagEnd = i + 2;
          ++i;
        } else {
          lastTagEnd = i + 1;
        }
      }
    }
    if (lastTagEnd > 0 && lastTagEnd < uniqName.size())
      return uniqName.drop_front(lastTagEnd).str();
  }
  return uniqName.str();
}

static mlir::FileLineColLoc findFileLineCol(mlir::Location loc, int depth = 0) {
  if (depth > 32)
    return nullptr;
  if (auto flc = llvm::dyn_cast<mlir::FileLineColLoc>(loc))
    return flc;
  if (auto fused = llvm::dyn_cast<mlir::FusedLoc>(loc)) {
    for (mlir::Location sub : fused.getLocations()) {
      if (auto flc = findFileLineCol(sub, depth + 1))
        return flc;
    }
  }
  if (auto cs = llvm::dyn_cast<mlir::CallSiteLoc>(loc))
    return findFileLineCol(cs.getCallee(), depth + 1);
  if (auto named = llvm::dyn_cast<mlir::NameLoc>(loc))
    return findFileLineCol(named.getChildLoc(), depth + 1);
  return nullptr;
}

std::string formatSourceLoc(mlir::Location loc) {
  if (auto flc = findFileLineCol(loc)) {
    llvm::StringRef fname = flc.getFilename().getValue();
    auto slash = fname.rfind('/');
    llvm::StringRef base =
        (slash == llvm::StringRef::npos) ? fname : fname.drop_front(slash + 1);
    return base.str() + ":" + std::to_string(flc.getLine());
  }
  return "";
}

std::string extractSourceFile(mlir::Location loc) {
  if (auto flc = findFileLineCol(loc))
    return flc.getFilename().getValue().str();
  return "";
}

unsigned extractSourceLine(mlir::Location loc) {
  if (auto flc = findFileLineCol(loc))
    return flc.getLine();
  return 0;
}

mlir::Value unwrapHLFIRValue(mlir::Value v) {
  int guard = 0;
  while (v && guard++ < 32) {
    mlir::Operation *def = v.getDefiningOp();
    if (!def)
      break;
    if (auto conv = llvm::dyn_cast<fir::ConvertOp>(def)) {
      v = conv.getValue();
    } else if (auto nr = llvm::dyn_cast<hlfir::NoReassocOp>(def)) {
      v = nr.getVal();
    } else if (auto ae = llvm::dyn_cast<hlfir::AsExprOp>(def)) {
      v = ae.getVar();
    } else if (auto assoc = llvm::dyn_cast<hlfir::AssociateOp>(def)) {
      v = assoc.getSource();
    } else if (auto ci = llvm::dyn_cast<hlfir::CopyInOp>(def)) {
      v = ci.getVar();
    } else if (auto ba = llvm::dyn_cast<fir::BoxAddrOp>(def)) {
      v = ba.getVal();
    } else if (auto em = llvm::dyn_cast<fir::EmboxOp>(def)) {
      v = em.getMemref();
    } else if (auto rb = llvm::dyn_cast<fir::ReboxOp>(def)) {
      v = rb.getBox();
    } else if (auto ld = llvm::dyn_cast<fir::LoadOp>(def)) {
      // Only unwrap loads of descriptors (!fir.box<...>) — not scalar value loads!
      if (llvm::isa<fir::BaseBoxType>(ld.getType())) {
        v = ld.getMemref();
      } else {
        break;
      }
    } else {
      break;
    }
  }
  return v;
}

ArrayTypeInfo inspectFortranType(mlir::Type ty) {
  ArrayTypeInfo info;
  if (!ty)
    return info;

  int guard = 0;
  while (ty && guard++ < 16) {
    if (auto refTy = llvm::dyn_cast<fir::ReferenceType>(ty)) {
      ty = refTy.getEleTy();
    } else if (auto ptrTy = llvm::dyn_cast<fir::PointerType>(ty)) {
      info.isPointer = true;
      ty = ptrTy.getEleTy();
    } else if (auto heapTy = llvm::dyn_cast<fir::HeapType>(ty)) {
      info.isAllocatable = true;
      ty = heapTy.getEleTy();
    } else if (auto boxTy = llvm::dyn_cast<fir::BaseBoxType>(ty)) {
      ty = boxTy.getEleTy();
    } else if (auto exprTy = llvm::dyn_cast<hlfir::ExprType>(ty)) {
      if (exprTy.isArray()) {
        info.isArray = true;
        for (int64_t d : exprTy.getShape())
          info.staticShape.push_back(d == fir::SequenceType::getUnknownExtent()
                                         ? -1
                                         : d);
      }
      ty = exprTy.getEleTy();
    } else if (auto seqTy = llvm::dyn_cast<fir::SequenceType>(ty)) {
      info.isArray = true;
      for (int64_t d : seqTy.getShape())
        info.staticShape.push_back(d == fir::SequenceType::getUnknownExtent()
                                       ? -1
                                       : d);
      ty = seqTy.getEleTy();
    } else if (auto recTy = llvm::dyn_cast<fir::RecordType>(ty)) {
      info.isDerivedType = true;
      info.derivedTypeName = recTy.getName().str();
      info.elementType = ty;
      break;
    } else {
      info.elementType = ty;
      break;
    }
  }
  if (!info.elementType)
    info.elementType = ty;
  return info;
}

std::string classifyRuntimeCallee(llvm::StringRef callee) {
  if (callee.starts_with("_FortranAAllocatableAllocate") ||
      callee.starts_with("_FortranAAllocatableApplyMold") ||
      callee.starts_with("_FortranAPointerAllocate"))
    return "alloc";
  if (callee.starts_with("_FortranAAllocatableDeallocate") ||
      callee.starts_with("_FortranAPointerDeallocate"))
    return "dealloc";
  if (callee.starts_with("_FortranAMoveAlloc"))
    return "move_alloc";
  if (callee.starts_with("_FortranAio"))
    return "io";
  if (callee.starts_with("_FortranAStop") ||
      callee.starts_with("_FortranAErrorStop"))
    return "stop";
  std::string lower = callee.lower();
  if (lower.find("mpi_") != std::string::npos ||
      lower.find("typh_start_exch") != std::string::npos ||
      lower.find("typh_finish_exch") != std::string::npos ||
      lower.find("typh_exchange") != std::string::npos ||
      lower.find("typh_reduce") != std::string::npos)
    return "mpi";
  if (lower.find("dbput") != std::string::npos ||
      lower.find("dbcreate") != std::string::npos ||
      lower.find("h5dwrite") != std::string::npos ||
      lower.find("nf90_") != std::string::npos)
    return "io";
  return "";
}

namespace {

bool isConsoleUnitNumber(int64_t unit) {
  // Fortran standard/Flang console output units:
  //   6  = stdout (print *, write(*,*), write(6,*), iso_fortran_env::output_unit)
  //   0  = stderr (write(0,*), iso_fortran_env::error_unit)
  //  -1  = Flang runtime DefaultUnit
  return unit == 6 || unit == 0 || unit == -1;
}

bool isConsoleUnitValue(
    mlir::Value unitVal, mlir::Operation *contextOp,
    const std::unordered_map<std::string, int64_t> *globalIntConstants,
    int depth = 0) {
  if (!unitVal || depth > 12)
    return false;
  if (auto c = tryEvalConstInt(unitVal))
    return isConsoleUnitNumber(*c);

  mlir::Operation *def = unitVal.getDefiningOp();
  if (!def)
    return false;
  if (auto conv = llvm::dyn_cast<fir::ConvertOp>(def))
    return isConsoleUnitValue(conv.getValue(), contextOp, globalIntConstants,
                              depth + 1);
  if (auto ext = llvm::dyn_cast<mlir::arith::ExtSIOp>(def))
    return isConsoleUnitValue(ext.getIn(), contextOp, globalIntConstants,
                              depth + 1);
  if (auto trunc = llvm::dyn_cast<mlir::arith::TruncIOp>(def))
    return isConsoleUnitValue(trunc.getIn(), contextOp, globalIntConstants,
                              depth + 1);
  if (auto ic = llvm::dyn_cast<mlir::arith::IndexCastOp>(def))
    return isConsoleUnitValue(ic.getIn(), contextOp, globalIntConstants,
                              depth + 1);
  if (auto nr = llvm::dyn_cast<hlfir::NoReassocOp>(def))
    return isConsoleUnitValue(nr.getVal(), contextOp, globalIntConstants,
                              depth + 1);
  if (auto ld = llvm::dyn_cast<fir::LoadOp>(def))
    return isConsoleUnitValue(ld.getMemref(), contextOp, globalIntConstants,
                              depth + 1);
  if (auto dec = llvm::dyn_cast<hlfir::DeclareOp>(def)) {
    std::string uq = dec.getUniqName().getValue().lower();
    if (uq.find("iso_fortran_env") != std::string::npos &&
        (uq.find("output_unit") != std::string::npos ||
         uq.find("error_unit") != std::string::npos))
      return true;
    return isConsoleUnitValue(dec.getMemref(), contextOp, globalIntConstants,
                              depth + 1);
  }
  if (auto addr = llvm::dyn_cast<fir::AddrOfOp>(def)) {
    std::string sym = addr.getSymbol().getRootReference().str();
    std::string low = llvm::StringRef(sym).lower();
    if (low.find("iso_fortran_env") != std::string::npos &&
        (low.find("output_unit") != std::string::npos ||
         low.find("error_unit") != std::string::npos))
      return true;
    if (globalIntConstants) {
      if (auto it = globalIntConstants->find(sym);
          it != globalIntConstants->end())
        return isConsoleUnitNumber(it->second);
    }
    if (contextOp) {
      if (auto mod = contextOp->getParentOfType<mlir::ModuleOp>()) {
        if (auto g = mod.lookupSymbol<fir::GlobalOp>(sym)) {
          if (auto initAttr = g.getInitVal()) {
            if (auto intAttr = llvm::dyn_cast<mlir::IntegerAttr>(*initAttr)) {
              if (auto v = tryGetInt64(intAttr))
                return isConsoleUnitNumber(*v);
            }
          }
          if (!g.getRegion().empty()) {
            for (mlir::Operation &gop : g.getRegion().front()) {
              if (auto hv = llvm::dyn_cast<fir::HasValueOp>(&gop)) {
                if (auto c = tryEvalConstInt(hv.getResval()))
                  return isConsoleUnitNumber(*c);
              }
            }
          }
        }
      }
    }
  }
  return false;
}

llvm::SmallVector<mlir::Value> getCallArgValues(mlir::Operation *callOp) {
  llvm::SmallVector<mlir::Value> args;
  if (!callOp)
    return args;
  if (auto fc = llvm::dyn_cast<fir::CallOp>(callOp)) {
    for (mlir::Value a : fc.getArgs())
      args.push_back(a);
  } else if (auto mc = llvm::dyn_cast<mlir::func::CallOp>(callOp)) {
    for (mlir::Value a : mc.getOperands())
      args.push_back(a);
  } else {
    for (mlir::Value a : callOp->getOperands())
      args.push_back(a);
  }
  return args;
}

std::string classifyFortranIoCall(
    mlir::Operation *callOp, llvm::StringRef callee,
    const std::unordered_map<std::string, int64_t> *globalIntConstants,
    int depth = 0) {
  if (!callOp || depth > 8)
    return "io";
  auto args = getCallArgValues(callOp);

  // Internal formatted/list output (`write(str, ...)`) writes to an in-memory
  // character buffer rather than an external file.
  if (callee.starts_with("_FortranAioBeginInternal")) {
    if (callee.contains("Output"))
      return "console_io";
    return "io";
  }
  if (callee == "_FortranAioBeginExternalListOutput") {
    if (!args.empty() &&
        isConsoleUnitValue(args[0], callOp, globalIntConstants))
      return "console_io";
    return "io";
  }
  if (callee == "_FortranAioBeginExternalFormattedOutput") {
    if (args.size() >= 4 &&
        isConsoleUnitValue(args[3], callOp, globalIntConstants))
      return "console_io";
    return "io";
  }
  if (callee == "_FortranAioBeginFlush" ||
      callee.starts_with("_FortranAioCheckUnitNumberInRange")) {
    if (!args.empty() &&
        isConsoleUnitValue(args[0], callOp, globalIntConstants))
      return "console_io";
    return "io";
  }
  if (callee.starts_with("_FortranAioBegin"))
    return "io";

  // Follow-up data-transfer / handler / EndIoStatement calls take the I/O cookie
  // returned by `_FortranAioBegin*` as operand 0.
  if (!args.empty()) {
    mlir::Value cookie = args[0];
    int guard = 0;
    while (cookie && guard++ < 16) {
      if (auto conv = cookie.getDefiningOp<fir::ConvertOp>()) {
        cookie = conv.getValue();
        continue;
      }
      break;
    }
    if (cookie) {
      if (auto beginCall = cookie.getDefiningOp<fir::CallOp>()) {
        if (auto sym = beginCall.getCalleeAttr())
          return classifyFortranIoCall(beginCall, sym.getRootReference(),
                                       globalIntConstants, depth + 1);
      } else if (auto beginFCall =
                     cookie.getDefiningOp<mlir::func::CallOp>()) {
        return classifyFortranIoCall(beginFCall, beginFCall.getCallee(),
                                     globalIntConstants, depth + 1);
      }
    }
  }
  return "io";
}

} // namespace

std::string classifyRuntimeCall(
    mlir::Operation *callOp, llvm::StringRef callee,
    const std::unordered_map<std::string, int64_t> *globalIntConstants) {
  if (callee.starts_with("_FortranAio") && callOp)
    return classifyFortranIoCall(callOp, callee, globalIntConstants);
  return classifyRuntimeCallee(callee);
}

std::optional<int64_t> tryGetInt64(mlir::IntegerAttr attr) {
  if (!attr)
    return std::nullopt;
  const llvm::APInt &v = attr.getValue();
  if (v.getSignificantBits() > 64)
    return std::nullopt;
  return v.getSExtValue();
}

std::optional<int64_t> tryEvalConstInt(mlir::Value v, int depth) {
  if (!v || depth > 16)
    return std::nullopt;
  mlir::Operation *def = v.getDefiningOp();
  if (!def)
    return std::nullopt;
  if (auto cst = llvm::dyn_cast<mlir::arith::ConstantOp>(def)) {
    if (auto intAttr = llvm::dyn_cast<mlir::IntegerAttr>(cst.getValue()))
      return tryGetInt64(intAttr);
  }
  if (auto conv = llvm::dyn_cast<fir::ConvertOp>(def))
    return tryEvalConstInt(conv.getValue(), depth + 1);
  if (auto ext = llvm::dyn_cast<mlir::arith::ExtSIOp>(def))
    return tryEvalConstInt(ext.getIn(), depth + 1);
  if (auto trunc = llvm::dyn_cast<mlir::arith::TruncIOp>(def))
    return tryEvalConstInt(trunc.getIn(), depth + 1);
  if (auto idxCast = llvm::dyn_cast<mlir::arith::IndexCastOp>(def))
    return tryEvalConstInt(idxCast.getIn(), depth + 1);
  if (auto nr = llvm::dyn_cast<hlfir::NoReassocOp>(def))
    return tryEvalConstInt(nr.getVal(), depth + 1);
  if (auto sel = llvm::dyn_cast<mlir::arith::SelectOp>(def)) {
    // Flang shape idiom: select (cmpi sgt, %x, 0), %x, 0 -> max(%x, 0)
    if (auto cmp = sel.getCondition().getDefiningOp<mlir::arith::CmpIOp>()) {
      if (cmp.getPredicate() == mlir::arith::CmpIPredicate::sgt &&
          sel.getTrueValue() == cmp.getLhs()) {
        auto rhsC = tryEvalConstInt(cmp.getRhs(), depth + 1);
        auto falseC = tryEvalConstInt(sel.getFalseValue(), depth + 1);
        if (rhsC && *rhsC == 0 && falseC && *falseC == 0) {
          auto lhsC = tryEvalConstInt(cmp.getLhs(), depth + 1);
          if (lhsC)
            return std::max<int64_t>(*lhsC, 0);
        }
      }
    }
  }
  if (auto add = llvm::dyn_cast<mlir::arith::AddIOp>(def)) {
    auto l = tryEvalConstInt(add.getLhs(), depth + 1);
    auto r = tryEvalConstInt(add.getRhs(), depth + 1);
    if (l && r)
      return *l + *r;
  }
  if (auto sub = llvm::dyn_cast<mlir::arith::SubIOp>(def)) {
    auto l = tryEvalConstInt(sub.getLhs(), depth + 1);
    auto r = tryEvalConstInt(sub.getRhs(), depth + 1);
    if (l && r)
      return *l - *r;
  }
  if (auto mul = llvm::dyn_cast<mlir::arith::MulIOp>(def)) {
    auto l = tryEvalConstInt(mul.getLhs(), depth + 1);
    auto r = tryEvalConstInt(mul.getRhs(), depth + 1);
    if (l && r)
      return *l * *r;
  }
  return std::nullopt;
}

ExprPtr evalExtentExpr(mlir::Value v, const FunctionInventory &inv, int depth) {
  if (!v || depth > 16)
    return SymbolicExpr::makeUnknown("depth_limit");
  if (auto c = tryEvalConstInt(v))
    return SymbolicExpr::makeConst(*c);

  mlir::Operation *def = v.getDefiningOp();
  if (!def) {
    if (auto barg = llvm::dyn_cast<mlir::BlockArgument>(v)) {
      if (const auto *var = inv.lookupVar(v))
        return SymbolicExpr::makeScalar(var->canonicalKey, var->shortName);
      return SymbolicExpr::makeScalar(
          "barg#" + std::to_string(barg.getArgNumber()),
          "arg" + std::to_string(barg.getArgNumber()));
    }
    return SymbolicExpr::makeUnknown("null_def");
  }

  if (auto conv = llvm::dyn_cast<fir::ConvertOp>(def))
    return evalExtentExpr(conv.getValue(), inv, depth + 1);
  if (auto nr = llvm::dyn_cast<hlfir::NoReassocOp>(def))
    return evalExtentExpr(nr.getVal(), inv, depth + 1);
  if (auto ext = llvm::dyn_cast<mlir::arith::ExtSIOp>(def))
    return evalExtentExpr(ext.getIn(), inv, depth + 1);
  if (auto idxCast = llvm::dyn_cast<mlir::arith::IndexCastOp>(def))
    return evalExtentExpr(idxCast.getIn(), inv, depth + 1);

  // Flang non-negative shape clamp: select (cmpi sgt, %x, 0), %x, 0
  if (auto sel = llvm::dyn_cast<mlir::arith::SelectOp>(def)) {
    if (auto cmp = sel.getCondition().getDefiningOp<mlir::arith::CmpIOp>()) {
      if (cmp.getPredicate() == mlir::arith::CmpIPredicate::sgt &&
          sel.getTrueValue() == cmp.getLhs()) {
        auto rhsC = tryEvalConstInt(cmp.getRhs());
        auto falseC = tryEvalConstInt(sel.getFalseValue());
        if (rhsC && *rhsC == 0 && falseC && *falseC == 0)
          return evalExtentExpr(cmp.getLhs(), inv, depth + 1);
      }
    }
  }

  if (auto add = llvm::dyn_cast<mlir::arith::AddIOp>(def))
    return SymbolicExpr::add(evalExtentExpr(add.getLhs(), inv, depth + 1),
                             evalExtentExpr(add.getRhs(), inv, depth + 1));
  if (auto sub = llvm::dyn_cast<mlir::arith::SubIOp>(def))
    return SymbolicExpr::sub(evalExtentExpr(sub.getLhs(), inv, depth + 1),
                             evalExtentExpr(sub.getRhs(), inv, depth + 1));
  if (auto mul = llvm::dyn_cast<mlir::arith::MulIOp>(def))
    return SymbolicExpr::mul(evalExtentExpr(mul.getLhs(), inv, depth + 1),
                             evalExtentExpr(mul.getRhs(), inv, depth + 1));

  if (auto ld = llvm::dyn_cast<fir::LoadOp>(def)) {
    mlir::Value addr = ld.getMemref();
    if (const auto *var = inv.lookupVar(addr))
      return SymbolicExpr::makeScalar(var->canonicalKey, var->shortName);
    // Component reference path: runtime%sizes%nel or Grid%region%f_cell
    if (auto des = addr.getDefiningOp<hlfir::DesignateOp>()) {
      std::vector<std::string> path;
      mlir::Value cur = addr;
      int guard = 0;
      while (cur && guard++ < 12) {
        cur = inv.resolveLocalPointer(cur);
        if (!cur)
          break;
        if (auto d = cur.getDefiningOp<hlfir::DesignateOp>()) {
          if (d.getComponent().has_value())
            path.push_back(d.getComponent()->str());
          cur = unwrapHLFIRValue(d.getMemref());
          continue;
        }
        break;
      }
      if (!path.empty()) {
        std::reverse(path.begin(), path.end());
        std::string rootName;
        std::string rootKey;
        if (const auto *baseVar = inv.lookupVar(cur)) {
          rootName = baseVar->shortName;
          if (!baseVar->isGlobal && baseVar->typeInfo.isDerivedType &&
              !baseVar->typeInfo.derivedTypeName.empty())
            rootKey = "component:" + baseVar->typeInfo.derivedTypeName;
          else
            rootKey = baseVar->canonicalKey;
        }
        std::string fullName = rootName;
        std::string fullKey = rootKey;
        for (const auto &f : path) {
          if (!fullName.empty())
            fullName += "%";
          fullName += f;
          if (!fullKey.empty())
            fullKey += "%";
          fullKey += f;
        }
        return SymbolicExpr::makeScalar(fullKey, fullName);
      }
    }
    return SymbolicExpr::makeUnknown("load:" +
                                     def->getName().getStringRef().str());
  }

  // fir.box_dims(%box, %dim)#1 -> extent of assumed-shape array along dim!
  if (auto bdims = llvm::dyn_cast<fir::BoxDimsOp>(def)) {
    if (v == bdims.getResult(1)) {
      mlir::Value boxBase = unwrapHLFIRValue(bdims.getVal());
      if (const auto *var = inv.lookupVar(boxBase)) {
        auto dimIdx = tryEvalConstInt(bdims.getDim());
        std::string suffix =
            dimIdx ? (".dim" + std::to_string(*dimIdx)) : ".dim?";
        return SymbolicExpr::makeScalar("extent:" + var->canonicalKey + suffix,
                                        "size(" + var->shortName + suffix + ")");
      }
    }
  }

  return SymbolicExpr::makeUnknown(def->getName().getStringRef().str());
}

const DeclaredVarInfo *FunctionInventory::lookupVar(mlir::Value v) const {
  if (!v)
    return nullptr;
  auto it = valueToVarIdx.find(v.getAsOpaquePointer());
  if (it != valueToVarIdx.end())
    return &vars[it->second];
  mlir::Value unwrapped = unwrapHLFIRValue(v);
  if (unwrapped && unwrapped != v) {
    auto it2 = valueToVarIdx.find(unwrapped.getAsOpaquePointer());
    if (it2 != valueToVarIdx.end())
      return &vars[it2->second];
  }
  return nullptr;
}

const DeclaredVarInfo *FunctionInventory::lookupDummyArg(int argIdx) const {
  auto it = argIdxToVarIdx.find(argIdx);
  if (it != argIdxToVarIdx.end())
    return &vars[it->second];
  return nullptr;
}

mlir::Value FunctionInventory::resolveLocalPointer(mlir::Value v,
                                                   int depth) const {
  if (!v || depth > 8)
    return v;
  mlir::Value cur = unwrapHLFIRValue(v);
  if (cur) {
    if (auto it = localPtrAliases.find(cur.getAsOpaquePointer());
        it != localPtrAliases.end() && it->second && it->second != cur) {
      return resolveLocalPointer(it->second, depth + 1);
    }
  }
  if (auto it = localPtrAliases.find(v.getAsOpaquePointer());
      it != localPtrAliases.end() && it->second && it->second != v) {
    return resolveLocalPointer(it->second, depth + 1);
  }
  return v;
}

static std::vector<CFGNaturalLoop> detectCFGLoops(mlir::func::FuncOp funcOp) {
  std::vector<CFGNaturalLoop> loops;
  if (funcOp.isDeclaration() || funcOp.getBlocks().size() <= 1)
    return loops;

  mlir::DominanceInfo domInfo(funcOp);
  std::unordered_map<mlir::Block *, size_t> headerToLoopIdx;

  for (mlir::Block &blk : funcOp.getBlocks()) {
    if (!domInfo.isReachableFromEntry(&blk))
      continue;
    for (mlir::Block *succ : blk.getSuccessors()) {
      if (!domInfo.dominates(succ, &blk))
        continue;
      // Found back-edge blk -> succ (header = succ, latch = blk).
      std::unordered_set<mlir::Block *> bodySet;
      bodySet.insert(succ);
      std::queue<mlir::Block *> work;
      if (bodySet.insert(&blk).second)
        work.push(&blk);
      while (!work.empty()) {
        mlir::Block *cur = work.front();
        work.pop();
        for (mlir::Block *pred : cur->getPredecessors()) {
          if (bodySet.insert(pred).second)
            work.push(pred);
        }
      }

      auto it = headerToLoopIdx.find(succ);
      if (it != headerToLoopIdx.end()) {
        auto &existing = loops[it->second];
        for (mlir::Block *b : bodySet) {
          if (std::find(existing.blocks.begin(), existing.blocks.end(), b) ==
              existing.blocks.end())
            existing.blocks.push_back(b);
        }
      } else {
        CFGNaturalLoop nl;
        nl.header = succ;
        nl.latch = &blk;
        nl.blocks.assign(bodySet.begin(), bodySet.end());
        if (!succ->empty()) {
          nl.sourceLoc = formatSourceLoc(succ->front().getLoc());
          nl.sourceLine = extractSourceLine(succ->front().getLoc());
        }
        headerToLoopIdx[succ] = loops.size();
        loops.push_back(std::move(nl));
      }
    }
  }
  // The body sets are ordered by address; put blocks in program order so that
  // results do not vary between runs.
  std::unordered_map<mlir::Block *, size_t> position;
  for (CFGNaturalLoop &nl : loops)
    if (nl.header && !position.count(nl.header))
      for (mlir::Block &b : *nl.header->getParent())
        position.emplace(&b, position.size());
  for (CFGNaturalLoop &nl : loops)
    std::sort(nl.blocks.begin(), nl.blocks.end(),
              [&](mlir::Block *x, mlir::Block *y) {
                return position.at(x) < position.at(y);
              });
  return loops;
}

FunctionInventory buildFunctionInventory(mlir::func::FuncOp funcOp) {
  FunctionInventory inv;
  inv.funcOp = funcOp;
  inv.symName = funcOp.getSymName().str();
  inv.displayName = demangleFlangSymbol(inv.symName);
  inv.sourceLoc = formatSourceLoc(funcOp.getLoc());
  inv.sourceLine = extractSourceLine(funcOp.getLoc());
  inv.sourceFile = extractSourceFile(funcOp.getLoc());
  inv.isDeclaration = funcOp.isDeclaration() || funcOp.getBlocks().empty();
  if (inv.isDeclaration)
    return inv;

  // Step 1: Collect all hlfir.declare ops (first pass so evalExtentExpr can resolve scalar dummies).
  std::vector<hlfir::DeclareOp> declareOps;
  walkOpsIterative(funcOp.getOperation(), [&](mlir::Operation *op) {
    if (!op->isRegistered()) {
      inv.hasUnregisteredOps = true;
      inv.unregisteredOpNames.push_back(op->getName().getStringRef().str());
      return;
    }
    if (auto decl = llvm::dyn_cast<hlfir::DeclareOp>(op))
      declareOps.push_back(decl);
  });

  for (hlfir::DeclareOp decl : declareOps) {
    DeclaredVarInfo info;
    info.declareOp = decl;
    info.uniqName = decl.getUniqName().str();
    info.shortName = extractShortVarName(info.uniqName);
    info.memref = decl.getMemref();
    info.hlfirBase = decl.getResult(0);
    info.firBase = decl.getResult(1);
    info.typeInfo = inspectFortranType(info.hlfirBase.getType());

    if (auto fAttrs = decl.getFortranAttrs()) {
      auto bits = *fAttrs;
      info.isParameter = fir::bitEnumContainsAny(
          bits, fir::FortranVariableFlagsEnum::parameter);
      info.isAllocatable = fir::bitEnumContainsAny(
          bits, fir::FortranVariableFlagsEnum::allocatable);
      info.isPointer =
          fir::bitEnumContainsAny(bits, fir::FortranVariableFlagsEnum::pointer);
      info.isTarget =
          fir::bitEnumContainsAny(bits, fir::FortranVariableFlagsEnum::target);
      info.isIntentIn = fir::bitEnumContainsAny(
          bits, fir::FortranVariableFlagsEnum::intent_in);
      info.isIntentOut = fir::bitEnumContainsAny(
          bits, fir::FortranVariableFlagsEnum::intent_out);
      info.isIntentInOut = fir::bitEnumContainsAny(
          bits, fir::FortranVariableFlagsEnum::intent_inout);
      info.isOptional = fir::bitEnumContainsAny(
          bits, fir::FortranVariableFlagsEnum::optional);
    }

    // Check if dummy arg
    mlir::Value unwrapped = unwrapHLFIRValue(info.memref);
    if (unwrapped) {
      if (auto barg = llvm::dyn_cast<mlir::BlockArgument>(unwrapped)) {
        if (barg.getOwner() == &funcOp.front()) {
          info.dummyArgIdx = static_cast<int>(barg.getArgNumber());
        }
      } else if (auto addrOf = unwrapped.getDefiningOp<fir::AddrOfOp>()) {
        info.isGlobal = true;
        info.globalSymbol = addrOf.getSymbol().getRootReference().str();
      } else if (auto unbox = unwrapped.getDefiningOp<fir::UnboxCharOp>()) {
        if (auto barg = llvm::dyn_cast<mlir::BlockArgument>(unbox.getBoxchar())) {
          if (barg.getOwner() == &funcOp.front())
            info.dummyArgIdx = static_cast<int>(barg.getArgNumber());
        }
      }
    }

    if (info.isGlobal) {
      info.canonicalKey = "global:" + info.globalSymbol;
    } else if (info.dummyArgIdx >= 0) {
      info.canonicalKey = inv.symName + "#arg" + std::to_string(info.dummyArgIdx);
    } else {
      info.canonicalKey = info.uniqName.empty()
                              ? (inv.symName + "#local" +
                                 std::to_string(inv.vars.size()))
                              : ("local:" + info.uniqName);
    }

    size_t idx = inv.vars.size();
    inv.vars.push_back(std::move(info));
    inv.valueToVarIdx[decl.getResult(0).getAsOpaquePointer()] = idx;
    inv.valueToVarIdx[decl.getResult(1).getAsOpaquePointer()] = idx;
    if (decl.getMemref())
      inv.valueToVarIdx[decl.getMemref().getAsOpaquePointer()] = idx;
    if (inv.vars[idx].dummyArgIdx >= 0)
      inv.argIdxToVarIdx[inv.vars[idx].dummyArgIdx] = idx;
  }

  // Also synthesize DeclaredVarInfo entries for any func BlockArguments without hlfir.declare
  // (common in synthetic unit/Lit tests or minimal FIR functions).
  for (unsigned i = 0; i < funcOp.getNumArguments(); ++i) {
    if (inv.argIdxToVarIdx.count(static_cast<int>(i)))
      continue;
    mlir::BlockArgument barg = funcOp.getArgument(i);
    DeclaredVarInfo info;
    info.dummyArgIdx = static_cast<int>(i);
    info.memref = barg;
    info.hlfirBase = barg;
    info.firBase = barg;
    if (auto bindc = funcOp.getArgAttrOfType<mlir::StringAttr>(i, "fir.bindc_name"))
      info.shortName = bindc.getValue().str();
    else
      info.shortName = "arg" + std::to_string(i);
    info.uniqName = info.shortName;
    info.canonicalKey = inv.symName + "#arg" + std::to_string(i);
    info.typeInfo = inspectFortranType(barg.getType());
    size_t idx = inv.vars.size();
    inv.vars.push_back(std::move(info));
    inv.valueToVarIdx[barg.getAsOpaquePointer()] = idx;
    inv.argIdxToVarIdx[static_cast<int>(i)] = idx;
  }

  // Step 2: Populate declared extents from fir.shape / fir.shape_shift on hlfir.declare.
  for (auto &var : inv.vars) {
    auto decl = llvm::dyn_cast_or_null<hlfir::DeclareOp>(var.declareOp);
    if (!decl || !decl.getShape())
      continue;
    mlir::Operation *shapeOp = decl.getShape().getDefiningOp();
    if (!shapeOp)
      continue;
    auto isAssumedExtentVal = [](mlir::Value ext) {
      if (!ext)
        return false;
      if (mlir::Operation *d = ext.getDefiningOp())
        return d->getName().getStringRef() == "fir.assumed_size_extent";
      return false;
    };
    if (auto s = llvm::dyn_cast<fir::ShapeOp>(shapeOp)) {
      for (mlir::Value ext : s.getExtents()) {
        if (isAssumedExtentVal(ext))
          var.isAssumedSize = true;
        var.declaredExtents.push_back(evalExtentExpr(ext, inv));
      }
    } else if (auto ss = llvm::dyn_cast<fir::ShapeShiftOp>(shapeOp)) {
      // Operands alternate: (origin_0, extent_0, origin_1, extent_1, ...)
      auto ops = ss.getPairs();
      for (size_t i = 1; i < ops.size(); i += 2) {
        if (isAssumedExtentVal(ops[i]))
          var.isAssumedSize = true;
        var.declaredExtents.push_back(evalExtentExpr(ops[i], inv));
      }
    }
  }

  // Step 2b: Detect local Fortran pointer associations (`p => Grid % faces_c`,
  // `Grid => Flow % pnt_grid`). Flang lowers these as:
  //   %val = fir.rebox/fir.embox(fir.load %src) -> fir.store %val to %ptrVar
  {
    std::unordered_map<size_t, mlir::Value> ptrCandidates;
    std::unordered_set<size_t> ambiguousPtrs;

    auto extractPointerTarget = [](mlir::Value rhs) -> mlir::Value {
      mlir::Value cur = rhs;
      int guard = 0;
      while (cur && guard++ < 12) {
        if (cur.getDefiningOp<fir::ZeroOp>() ||
            cur.getDefiningOp<fir::AbsentOp>())
          return nullptr;
        if (auto rebox = cur.getDefiningOp<fir::ReboxOp>()) {
          cur = rebox.getBox();
          continue;
        }
        if (auto embox = cur.getDefiningOp<fir::EmboxOp>()) {
          cur = embox.getMemref();
          continue;
        }
        if (auto conv = cur.getDefiningOp<fir::ConvertOp>()) {
          cur = conv.getValue();
          continue;
        }
        if (auto ld = cur.getDefiningOp<fir::LoadOp>()) {
          cur = ld.getMemref();
          continue;
        }
        if (auto nr = cur.getDefiningOp<hlfir::NoReassocOp>()) {
          cur = nr.getVal();
          continue;
        }
        break;
      }
      return cur;
    };

    walkOpsIterative<fir::StoreOp>(funcOp.getOperation(), [&](fir::StoreOp st) {
      // Only consider stores to local Fortran pointer variables (not inside loops).
      if (st->getParentOfType<fir::DoLoopOp>())
        return;
      const DeclaredVarInfo *dstVar = inv.lookupVar(st.getMemref());
      if (!dstVar || !dstVar->isPointer || dstVar->isGlobal ||
          dstVar->dummyArgIdx >= 0)
        return;
      mlir::Value target = extractPointerTarget(st.getValue());
      if (!target)
        return;
      size_t varIdx = static_cast<size_t>(dstVar - inv.vars.data());
      if (ambiguousPtrs.count(varIdx))
        return;
      auto it = ptrCandidates.find(varIdx);
      if (it == ptrCandidates.end()) {
        ptrCandidates[varIdx] = target;
      } else if (it->second != target) {
        ambiguousPtrs.insert(varIdx);
        ptrCandidates.erase(it);
      }
    });

    for (const auto &[varIdx, target] : ptrCandidates) {
      const DeclaredVarInfo &v = inv.vars[varIdx];
      if (v.hlfirBase)
        inv.localPtrAliases[v.hlfirBase.getAsOpaquePointer()] = target;
      if (v.firBase)
        inv.localPtrAliases[v.firBase.getAsOpaquePointer()] = target;
      if (v.memref)
        inv.localPtrAliases[v.memref.getAsOpaquePointer()] = target;
    }
  }

  // Step 3: Collect loops, whole-array ops, and call sites.
  walkOpsIterative(funcOp.getOperation(), [&](mlir::Operation *op) {
    if (auto dl = llvm::dyn_cast<fir::DoLoopOp>(op)) {
      inv.doLoops.push_back(dl);
    } else if (auto call = llvm::dyn_cast<fir::CallOp>(op)) {
      CallSiteInfo ci;
      ci.callOp = op;
      ci.sourceLoc = formatSourceLoc(op->getLoc());
      if (auto calleeAttr = call.getCalleeAttr()) {
        ci.calleeSymbol = calleeAttr.getRootReference().str();
        ci.runtimeCategory = classifyRuntimeCall(op, ci.calleeSymbol);
        ci.isRuntimeCall =
            ci.calleeSymbol.rfind("_Fortran", 0) == 0 || !ci.runtimeCategory.empty();
      } else {
        ci.isIndirect = true;
      }
      for (mlir::Value arg : call.getArgs())
        ci.operands.push_back(arg);
      inv.calls.push_back(std::move(ci));
    } else if (auto disp = llvm::dyn_cast<fir::DispatchOp>(op)) {
      CallSiteInfo ci;
      ci.callOp = op;
      ci.sourceLoc = formatSourceLoc(op->getLoc());
      ci.isIndirect = true;
      for (mlir::Value arg : disp.getArgs())
        ci.operands.push_back(arg);
      inv.calls.push_back(std::move(ci));
    } else if (auto fcall = llvm::dyn_cast<mlir::func::CallOp>(op)) {
      CallSiteInfo ci;
      ci.callOp = op;
      ci.calleeSymbol = fcall.getCallee().str();
      ci.runtimeCategory = classifyRuntimeCall(op, ci.calleeSymbol);
      ci.isRuntimeCall =
          ci.calleeSymbol.rfind("_Fortran", 0) == 0 || !ci.runtimeCategory.empty();
      ci.sourceLoc = formatSourceLoc(op->getLoc());
      for (mlir::Value arg : fcall.getOperands())
        ci.operands.push_back(arg);
      inv.calls.push_back(std::move(ci));
    } else if (auto elem = llvm::dyn_cast<hlfir::ElementalOp>(op)) {
      inv.wholeArrayOps.push_back(elem);
    } else if (auto assign = llvm::dyn_cast<hlfir::AssignOp>(op)) {
      auto lhsInfo = inspectFortranType(assign.getLhs().getType());
      if (lhsInfo.isArray)
        inv.wholeArrayOps.push_back(assign);
    } else if (llvm::isa<hlfir::WhereOp, hlfir::SumOp, hlfir::MinvalOp,
                         hlfir::MaxvalOp, hlfir::CountOp, hlfir::AnyOp,
                         hlfir::AllOp, hlfir::ProductOp>(op)) {
      inv.wholeArrayOps.push_back(op);
    }
  });

  inv.cfgLoops = detectCFGLoops(funcOp);
  return inv;
}

} // namespace fua

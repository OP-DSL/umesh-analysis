//===- StorageIdentity.cpp - Whole-program storage, alias & C_LOC resolver -===//

#include "FUA/Analysis/StorageIdentity.h"

#include "mlir/Dialect/Arith/IR/Arith.h"

#include <algorithm>
#include <unordered_set>

namespace fua {

StorageObject &StorageRegistry::getOrCreate(const std::string &id,
                                            const std::string &displayName,
                                            const std::string &storageKind) {
  auto it = objects.find(id);
  if (it != objects.end())
    return it->second;
  StorageObject obj;
  obj.id = id;
  obj.displayName = displayName;
  obj.storageKind = storageKind;
  obj.aliasGroup = "ag_" + std::to_string(objects.size() + 1);
  auto [insIt, _] = objects.emplace(id, std::move(obj));
  return insIt->second;
}

const StorageObject *StorageRegistry::lookup(const std::string &id) const {
  auto it = objects.find(id);
  return it == objects.end() ? nullptr : &it->second;
}

const StorageObject *
StorageRegistry::lookupHandle(const HandleAccessKey &hk) const {
  auto it = handleToStorageId.find(hk.toKey());
  if (it == handleToStorageId.end())
    return nullptr;
  return lookup(it->second);
}

static std::optional<int64_t>
tryEvalConstIntWithGlobals(mlir::Value v, const WholeProgram &wp,
                           int depth = 0) {
  if (!v || depth > 16)
    return std::nullopt;
  if (auto c = tryEvalConstInt(v))
    return c;
  mlir::Operation *def = v.getDefiningOp();
  if (!def)
    return std::nullopt;
  if (auto conv = llvm::dyn_cast<fir::ConvertOp>(def))
    return tryEvalConstIntWithGlobals(conv.getValue(), wp, depth + 1);
  if (auto ld = llvm::dyn_cast<fir::LoadOp>(def)) {
    mlir::Value addr = unwrapHLFIRValue(ld.getMemref());
    if (!addr)
      return std::nullopt;
    if (auto decl = addr.getDefiningOp<hlfir::DeclareOp>())
      addr = unwrapHLFIRValue(decl.getMemref());
    if (!addr)
      return std::nullopt;
    if (auto addrOf = addr.getDefiningOp<fir::AddrOfOp>()) {
      std::string sym = addrOf.getSymbol().getRootReference().str();
      if (auto it = wp.globalIntConstants.find(sym);
          it != wp.globalIntConstants.end())
        return it->second;
    }
  }
  return std::nullopt;
}

std::optional<HandleAccessKey>
extractHandleTableAccess(mlir::Value v, const WholeProgram &wp) {
  mlir::Value cur = unwrapHLFIRValue(v);
  if (!cur)
    return std::nullopt;

  // Pattern 1: dh(c)%raddr  =>  hlfir.designate (hlfir.designate %dh (%c)){"raddr"}
  auto fieldDes = cur.getDefiningOp<hlfir::DesignateOp>();
  if (fieldDes && fieldDes.getComponent().has_value()) {
    std::string fieldName = fieldDes.getComponent()->str();
    mlir::Value parentVal = unwrapHLFIRValue(fieldDes.getMemref());
    if (parentVal) {
      if (auto elemDes = parentVal.getDefiningOp<hlfir::DesignateOp>()) {
        if (elemDes.getIndices().size() == 1) {
          auto idxC =
              tryEvalConstIntWithGlobals(elemDes.getIndices().front(), wp);
          if (idxC) {
            auto elemTypeInfo = inspectFortranType(elemDes.getType());
            if (elemTypeInfo.isDerivedType &&
                !elemTypeInfo.derivedTypeName.empty()) {
              HandleAccessKey hk;
              hk.recordTypeName = elemTypeInfo.derivedTypeName;
              hk.constantIndex = *idxC;
              hk.fieldName = fieldName;
              return hk;
            }
          }
        }
      }
    }
  }

  // Pattern 2: passing dh(c) itself (struct element) into a helper like data_entryr(..., dh(13), ...)
  if (fieldDes && !fieldDes.getComponent().has_value() &&
      fieldDes.getIndices().size() == 1) {
    auto idxC = tryEvalConstIntWithGlobals(fieldDes.getIndices().front(), wp);
    if (idxC) {
      auto elemTypeInfo = inspectFortranType(fieldDes.getType());
      if (elemTypeInfo.isDerivedType && !elemTypeInfo.derivedTypeName.empty()) {
        HandleAccessKey hk;
        hk.recordTypeName = elemTypeInfo.derivedTypeName;
        hk.constantIndex = *idxC;
        hk.fieldName = "";
        return hk;
      }
    }
  }

  return std::nullopt;
}

std::optional<std::pair<std::string, std::string>>
extractDerivedComponentArray(mlir::Value v, const FunctionInventory &inv) {
  mlir::Value cur = unwrapHLFIRValue(v);
  if (!cur)
    return std::nullopt;
  auto des = cur.getDefiningOp<hlfir::DesignateOp>();
  if (!des || !des.getComponent().has_value())
    return std::nullopt;

  auto tyInfo = inspectFortranType(des.getType());
  if (!tyInfo.isArray)
    return std::nullopt;

  // Walk up chain of component designations to get stable type+field path.
  std::string fieldName = des.getComponent()->str();
  auto parentTypeInfo = inspectFortranType(des.getMemref().getType());
  std::string recName = parentTypeInfo.isDerivedType
                            ? parentTypeInfo.derivedTypeName
                            : "record";
  std::string shortRec = demangleFlangSymbol(recName);
  auto sep = shortRec.rfind("::");
  if (sep != std::string::npos)
    shortRec = shortRec.substr(sep + 2);

  std::string key = "component:" + recName + "%" + fieldName;
  std::string disp = shortRec + "%" + fieldName;
  return std::make_pair(key, disp);
}

// Extract elements of a temporary array constructor like `[4, nel2]` passed to `idims`.
static std::vector<ExprPtr>
extractArrayCtorElements(mlir::Value arg, const FunctionInventory &inv) {
  std::vector<ExprPtr> dims;
  mlir::Value cur = unwrapHLFIRValue(arg);
  if (!cur)
    return dims;

  // Find the underlying .tmp.arrayctor hlfir.declare / fir.allocmem!
  mlir::Value arrayBuf = cur;
  int guard = 0;
  while (arrayBuf && guard++ < 12) {
    if (auto decl = arrayBuf.getDefiningOp<hlfir::DeclareOp>()) {
      if (decl.getUniqName() == ".tmp.arrayctor") {
        arrayBuf = decl.getResult(0);
        break;
      }
      arrayBuf = decl.getMemref();
    } else if (auto assoc = arrayBuf.getDefiningOp<hlfir::AssociateOp>()) {
      arrayBuf = assoc.getSource();
    } else if (auto ae = arrayBuf.getDefiningOp<hlfir::AsExprOp>()) {
      arrayBuf = ae.getVar();
    } else if (auto em = arrayBuf.getDefiningOp<fir::EmboxOp>()) {
      arrayBuf = em.getMemref();
    } else if (auto conv = arrayBuf.getDefiningOp<fir::ConvertOp>()) {
      arrayBuf = conv.getValue();
    } else {
      break;
    }
  }

  if (!arrayBuf)
    return dims;

  // Collect all hlfir.assign to hlfir.designate(arrayBuf, constIdx) in program order!
  std::vector<std::pair<int64_t, ExprPtr>> indexed;
  for (mlir::Operation *user : arrayBuf.getUsers()) {
    auto des = llvm::dyn_cast<hlfir::DesignateOp>(user);
    if (!des || des.getIndices().size() != 1)
      continue;
    auto idxC = tryEvalConstInt(des.getIndices().front());
    if (!idxC)
      continue;
    for (mlir::Operation *du : des->getUsers()) {
      if (auto asgn = llvm::dyn_cast<hlfir::AssignOp>(du)) {
        if (asgn.getLhs() == des.getResult()) {
          indexed.emplace_back(*idxC, evalExtentExpr(asgn.getRhs(), inv));
        }
      }
    }
  }
  std::sort(indexed.begin(), indexed.end(),
            [](const auto &a, const auto &b) { return a.first < b.first; });
  for (auto &[_, expr] : indexed)
    dims.push_back(std::move(expr));
  return dims;
}

// Detect direct C_LOC + C_F_POINTER (or Fortran pointer assignment) binding inside a single function.
static std::optional<PointerBindSummary>
detectPointerBindInFunc(const FunctionInventory &inv) {
  if (inv.isDeclaration)
    return std::nullopt;

  // Map local c_ptr slots -> source dummy arg index (from C_LOC(arg_src)).
  std::unordered_map<const void *, int> cptrSlotToSrcArg;
  bool doesAlloc = false;
  bool doesMoveAlloc = false;
  int dimsParamIdx = -1;

  mlir::func::FuncOp fn = inv.funcOp;

  // Check if any dummy arg is fed into hlfir.product (BookLeaf's `dsize = PRODUCT(idims)`).
  walkOpsIterative(fn.getOperation(), [&](mlir::Operation *op) {
    if (auto prod = llvm::dyn_cast<hlfir::ProductOp>(op)) {
      if (const auto *v = inv.lookupVar(prod.getArray())) {
        if (v->dummyArgIdx >= 0)
          dimsParamIdx = v->dummyArgIdx;
      }
    }
    if (auto call = llvm::dyn_cast<fir::CallOp>(op)) {
      if (auto sym = call.getCalleeAttr()) {
        std::string cat = classifyRuntimeCallee(sym.getRootReference());
        if (cat == "alloc")
          doesAlloc = true;
        if (cat == "move_alloc")
          doesMoveAlloc = true;
      }
    }
  });

  // Step A: Trace C_LOC(srcArray):
  //   %ld = fir.load %srcBox
  //   %addr = fir.box_addr %ld
  //   %i = fir.convert %addr -> i64
  //   fir.store %i to (fir.coordinate_of %tmpCptr, __address)
  //   hlfir.assign (hlfir.as_expr %tmpCptr) to %caddrSlot
  std::unordered_map<const void *, int> tmpCptrToSrcArg;
  walkOpsIterative<fir::StoreOp>(fn.getOperation(), [&](fir::StoreOp st) {
    if (auto coord = st.getMemref().getDefiningOp<fir::CoordinateOp>()) {
      // Check if storing box_addr(dummy_arg) into __builtin_c_ptr
      auto recInfo = inspectFortranType(coord.getRef().getType());
      if (recInfo.derivedTypeName.find("c_ptr") != std::string::npos) {
        mlir::Value val = unwrapHLFIRValue(st.getValue());
        if (const auto *v = inv.lookupVar(val)) {
          if (v->dummyArgIdx >= 0) {
            tmpCptrToSrcArg[coord.getRef().getAsOpaquePointer()] =
                v->dummyArgIdx;
            cptrSlotToSrcArg[coord.getRef().getAsOpaquePointer()] =
                v->dummyArgIdx;
          }
        }
      }
    }
  });

  // Propagate through hlfir.assign %expr(%tmpCptr) to %caddrSlot
  walkOpsIterative<hlfir::AssignOp>(fn.getOperation(), [&](hlfir::AssignOp asgn) {
    mlir::Value rhs = unwrapHLFIRValue(asgn.getRhs());
    if (!rhs)
      return;
    if (auto decl = rhs.getDefiningOp<hlfir::DeclareOp>())
      rhs = decl.getMemref();
    if (!rhs)
      return;
    auto it = tmpCptrToSrcArg.find(rhs.getAsOpaquePointer());
    if (it != tmpCptrToSrcArg.end()) {
      cptrSlotToSrcArg[asgn.getLhs().getAsOpaquePointer()] = it->second;
      if (auto decl = asgn.getLhs().getDefiningOp<hlfir::DeclareOp>()) {
        cptrSlotToSrcArg[decl.getResult(0).getAsOpaquePointer()] = it->second;
        cptrSlotToSrcArg[decl.getResult(1).getAsOpaquePointer()] = it->second;
        if (decl.getMemref())
          cptrSlotToSrcArg[decl.getMemref().getAsOpaquePointer()] = it->second;
      }
    }
  });

  // Step B: Trace C_F_POINTER(caddr, dstPtr, shape):
  //   %coord = fir.coordinate_of %caddr, __address
  //   %addr = fir.load %coord
  //   %ptr = fir.convert %addr -> !fir.ptr<...>
  //   %box = fir.embox %ptr(...)
  //   fir.store %box to %dstField (hlfir.designate %dstArg{"raddr"})
  std::optional<PointerBindSummary> found;
  walkOpsIterative<fir::StoreOp>(fn.getOperation(), [&](fir::StoreOp st) {
    if (found.has_value())
      return;
    auto embox = st.getValue().getDefiningOp<fir::EmboxOp>();
    if (!embox)
      return;

    int srcArgIdx = -1;
    // Case 1: C_F_POINTER via caddr
    mlir::Value ptrVal = embox.getMemref();
    if (ptrVal) {
      if (auto conv = ptrVal.getDefiningOp<fir::ConvertOp>())
        ptrVal = conv.getValue();
    }
    if (ptrVal) {
      if (auto ld = ptrVal.getDefiningOp<fir::LoadOp>()) {
        if (auto coord = ld.getMemref().getDefiningOp<fir::CoordinateOp>()) {
          auto it = cptrSlotToSrcArg.find(coord.getRef().getAsOpaquePointer());
          if (it != cptrSlotToSrcArg.end())
            srcArgIdx = it->second;
        }
      }
    }
    // Case 2: Direct Fortran pointer assignment `dst%ptr => src`
    if (srcArgIdx < 0) {
      mlir::Value unwrapped = unwrapHLFIRValue(embox.getMemref());
      if (const auto *v = inv.lookupVar(unwrapped)) {
        if (v->dummyArgIdx >= 0)
          srcArgIdx = v->dummyArgIdx;
      }
    }
    if (srcArgIdx < 0)
      return;

    // Resolve destination handle arg & optional field name
    mlir::Value dst = st.getMemref();
    std::string fieldName;
    if (auto des = dst.getDefiningOp<hlfir::DesignateOp>()) {
      if (des.getComponent().has_value())
        fieldName = des.getComponent()->str();
      dst = des.getMemref();
    }
    if (const auto *dstVar = inv.lookupVar(dst)) {
      if (dstVar->dummyArgIdx >= 0) {
        PointerBindSummary sum;
        sum.srcArrayParamIdx = srcArgIdx;
        sum.dstHandleParamIdx = dstVar->dummyArgIdx;
        sum.dstFieldName = fieldName;
        sum.dimsParamIdx = dimsParamIdx;
        sum.doesAllocate = doesAlloc;
        sum.doesMoveAlloc = doesMoveAlloc;
        found = sum;
      }
    }
  });

  return found;
}

// An array may be allocated in several places. A placeholder of constant size,
// `allocate(x(1))` for an unused option, must not hide the real extents.
static bool betterExtents(const std::vector<ExprPtr> &now,
                          const std::vector<ExprPtr> &next) {
  auto isConstant = [](const std::vector<ExprPtr> &dims) {
    return std::all_of(dims.begin(), dims.end(), [](const ExprPtr &e) {
      return e && e->kind == ExprKind::ConstInt;
    });
  };
  return !next.empty() &&
         (now.empty() || (isConstant(now) && !isConstant(next)));
}

StorageRegistry runStorageIdentityAnalysis(const WholeProgram &wp) {
  StorageRegistry reg;

  // 1. Register all array module globals (`fir.global`).
  for (const auto &[sym, gVal] : wp.globalBySymbol) {
    fir::GlobalOp g = gVal;
    if (g.getConstant())
      continue;
    auto tyInfo = inspectFortranType(g.getType());
    if (!tyInfo.isArray)
      continue;
    std::string id = "global:" + sym;
    std::string shortName = extractShortVarName(sym);
    auto &obj = reg.getOrCreate(id, shortName, "module_global");
    obj.elementType = tyInfo.elementType;
    if (!tyInfo.staticShape.empty()) {
      obj.allocatedRank = static_cast<int>(tyInfo.staticShape.size());
      for (int64_t d : tyInfo.staticShape) {
        if (d > 0)
          obj.allocatedExtents.push_back(SymbolicExpr::makeConst(d));
      }
    }
  }

  // 2. Detect direct C_LOC/C_F_POINTER pointer-binding helper subroutines.
  for (const auto &[sym, inv] : wp.funcBySymbol) {
    if (auto sum = detectPointerBindInFunc(*inv)) {
      reg.pointerBindHelpers[sym] = *sum;
    }
  }

  // 3. Propagate pointer-binding summaries through wrapper helpers (e.g. data_entrytr2 -> data_entryr).
  for (int iter = 0; iter < 4; ++iter) {
    bool changed = false;
    for (const auto &[sym, inv] : wp.funcBySymbol) {
      if (reg.pointerBindHelpers.count(sym))
        continue;
      for (const auto &cs : inv->calls) {
        auto it = reg.pointerBindHelpers.find(cs.calleeSymbol);
        if (it == reg.pointerBindHelpers.end())
          continue;
        const auto &calleeSum = it->second;
        if (calleeSum.srcArrayParamIdx < 0 || calleeSum.dstHandleParamIdx < 0)
          continue;
        if (static_cast<size_t>(calleeSum.srcArrayParamIdx) >=
                cs.operands.size() ||
            static_cast<size_t>(calleeSum.dstHandleParamIdx) >=
                cs.operands.size())
          continue;
        const auto *srcV = inv->lookupVar(cs.operands[calleeSum.srcArrayParamIdx]);
        const auto *dstV = inv->lookupVar(cs.operands[calleeSum.dstHandleParamIdx]);
        if (srcV && dstV && srcV->dummyArgIdx >= 0 && dstV->dummyArgIdx >= 0) {
          PointerBindSummary wrap = calleeSum;
          wrap.srcArrayParamIdx = srcV->dummyArgIdx;
          wrap.dstHandleParamIdx = dstV->dummyArgIdx;
          if (calleeSum.dimsParamIdx >= 0 &&
              static_cast<size_t>(calleeSum.dimsParamIdx) < cs.operands.size()) {
            if (const auto *dimV = inv->lookupVar(cs.operands[calleeSum.dimsParamIdx]))
              wrap.dimsParamIdx = dimV->dummyArgIdx;
            else
              wrap.dimsParamIdx = -1;
          }
          reg.pointerBindHelpers[sym] = wrap;
          changed = true;
          break;
        }
      }
    }
    if (!changed)
      break;
  }

  // 4. Instantiate pointer-binding calls across the whole program (e.g., data_setquant & data_reset_*).
  for (const auto &[sym, inv] : wp.funcBySymbol) {
    for (const auto &cs : inv->calls) {
      auto it = reg.pointerBindHelpers.find(cs.calleeSymbol);
      if (it == reg.pointerBindHelpers.end())
        continue;
      const auto &sum = it->second;
      if (sum.srcArrayParamIdx < 0 || sum.dstHandleParamIdx < 0 ||
          static_cast<size_t>(sum.srcArrayParamIdx) >= cs.operands.size() ||
          static_cast<size_t>(sum.dstHandleParamIdx) >= cs.operands.size())
        continue;

      mlir::Value srcVal = cs.operands[sum.srcArrayParamIdx];
      mlir::Value dstVal = cs.operands[sum.dstHandleParamIdx];

      const auto *srcVar = inv->lookupVar(srcVal);
      if (!srcVar || !srcVar->isGlobal)
        continue;

      std::string storageId = "global:" + srcVar->globalSymbol;
      auto &obj = reg.getOrCreate(storageId, srcVar->shortName, "module_global");
      obj.elementType = srcVar->typeInfo.elementType;

      // Record lifecycle / dynamic reallocation!
      if (sum.doesMoveAlloc) {
        obj.isDynamic = true;
        obj.lifecycleSites.push_back(
            {inv->displayName, cs.sourceLoc, "move_alloc"});
      } else if (sum.doesAllocate) {
        obj.lifecycleSites.push_back(
            {inv->displayName, cs.sourceLoc, "allocate"});
      }

      // Extract symbolic allocation dimensions (e.g. `[4, nel2]` or `[nnd2]`)!
      if (sum.dimsParamIdx >= 0 &&
          static_cast<size_t>(sum.dimsParamIdx) < cs.operands.size()) {
        auto dims = extractArrayCtorElements(cs.operands[sum.dimsParamIdx], *inv);
        if (betterExtents(obj.allocatedExtents, dims)) {
          obj.allocatedExtents = dims;
          obj.allocatedRank = static_cast<int>(dims.size());
        }
      }

      // Bind handle-table slot `dh(const_id)%raddr` -> storageId!
      if (auto hkOpt = extractHandleTableAccess(dstVal, wp)) {
        HandleAccessKey hk = *hkOpt;
        if (hk.fieldName.empty())
          hk.fieldName = sum.dstFieldName;
        std::string hkey = hk.toKey();
        reg.handleToStorageId[hkey] = storageId;
        std::string shortAlias =
            "[" + std::to_string(hk.constantIndex) + "]%" + hk.fieldName;
        if (std::find(obj.handleAliases.begin(), obj.handleAliases.end(),
                      shortAlias) == obj.handleAliases.end())
          obj.handleAliases.push_back(shortAlias);
      }
    }

    // 5. Also capture direct `_FortranAAllocatableSetBounds` + `Allocate` & `_FortranAMoveAlloc`
    //    and derived-type component array allocations (e.g. hydro%kappareg, eos%param)!
    std::unordered_map<const void *, std::vector<std::pair<int64_t, ExprPtr>>>
        pendingBounds;
    for (const auto &cs : inv->calls) {
      if (cs.calleeSymbol == "_FortranAAllocatableSetBounds" &&
          cs.operands.size() >= 4) {
        mlir::Value boxRef = unwrapHLFIRValue(cs.operands[0]);
        auto dimC = tryEvalConstInt(cs.operands[1]);
        ExprPtr ubExpr = evalExtentExpr(cs.operands[3], *inv);
        if (boxRef && dimC)
          pendingBounds[boxRef.getAsOpaquePointer()].emplace_back(*dimC, ubExpr);
      } else if (cs.runtimeCategory == "alloc" && !cs.operands.empty()) {
        mlir::Value boxRef = unwrapHLFIRValue(cs.operands[0]);
        if (!boxRef)
          continue;
        std::string targetId;
        std::string targetName;
        std::string kind = "module_global";
        mlir::Type elemTy;
        if (const auto *v = inv->lookupVar(boxRef); v && v->isGlobal) {
          targetId = "global:" + v->globalSymbol;
          targetName = v->shortName;
          elemTy = v->typeInfo.elementType;
        } else if (auto comp = extractDerivedComponentArray(boxRef, *inv)) {
          targetId = comp->first;
          targetName = comp->second;
          kind = "derived_component";
          elemTy = inspectFortranType(boxRef.getType()).elementType;
        }
        if (!targetId.empty()) {
          auto &obj = reg.getOrCreate(targetId, targetName, kind);
          if (elemTy)
            obj.elementType = elemTy;
          obj.lifecycleSites.push_back(
              {inv->displayName, cs.sourceLoc, "allocate"});
          auto bIt = pendingBounds.find(boxRef.getAsOpaquePointer());
          if (bIt != pendingBounds.end()) {
            auto &vec = bIt->second;
            std::sort(vec.begin(), vec.end(),
                      [](const auto &a, const auto &b) {
                        return a.first < b.first;
                      });
            std::vector<ExprPtr> dims;
            for (auto &[_, e] : vec)
              dims.push_back(e);
            if (betterExtents(obj.allocatedExtents, dims)) {
              obj.allocatedExtents = dims;
              obj.allocatedRank = static_cast<int>(dims.size());
            }
            pendingBounds.erase(bIt);
          }
        }
      } else if (cs.runtimeCategory == "move_alloc" && cs.operands.size() >= 2) {
        mlir::Value toBox = unwrapHLFIRValue(cs.operands[1]);
        if (!toBox)
          continue;
        if (const auto *v = inv->lookupVar(toBox); v && v->isGlobal) {
          std::string id = "global:" + v->globalSymbol;
          auto &obj = reg.getOrCreate(id, v->shortName, "module_global");
          obj.isDynamic = true;
          obj.lifecycleSites.push_back(
              {inv->displayName, cs.sourceLoc, "move_alloc"});
        }
      }
    }
  }

  return reg;
}

} // namespace fua

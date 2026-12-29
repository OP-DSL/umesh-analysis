//===- InterproceduralBinding.cpp - Context-sensitive top-down binding ----===//

#include "FUA/Analysis/InterproceduralBinding.h"

#include "llvm/Support/PrettyStackTrace.h"

#include <algorithm>
#include <queue>
#include <sstream>
#include <unordered_set>

namespace fua {

std::string CallContextBinding::signatureKey() const {
  std::vector<std::string> parts;
  for (const auto &[k, v] : storageKeyRemap)
    parts.push_back("S:" + k + "=" + v);
  for (const auto &[k, e] : scalarBindings)
    parts.push_back("E:" + k + "=" + (e ? e->canonicalKey : "?"));
  std::sort(parts.begin(), parts.end());
  std::ostringstream os;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i > 0)
      os << "|";
    os << parts[i];
  }
  return os.str();
}

// Extract symbolic scalar expression from a pass-by-reference actual argument
// (e.g. `hlfir.designate (hlfir.designate %runtime{"sizes"}){"nel"}` -> ScalarVar("sizes%nel")).
static ExprPtr extractActualScalarBindingImpl(
    mlir::Value actual, const FunctionInventory &callerInv,
    const CallContextBinding &callerCtx, const WholeProgram &wp,
    std::unordered_set<const void *> &visitedVars, int depth) {
  if (!actual || depth > 16)
    return nullptr;

  // Check constant integer (including hlfir.associate of constant)
  mlir::Value cur = unwrapHLFIRValue(actual);
  if (!cur)
    return nullptr;
  if (auto c = tryEvalConstInt(cur))
    return SymbolicExpr::makeConst(*c);

  // Trace derived-type field ref chain: e.g. runtime%sizes%nel or sizes%nel1
  if (auto des = cur.getDefiningOp<hlfir::DesignateOp>()) {
    if (des.getComponent().has_value() && des.getIndices().empty()) {
      std::vector<std::string> fields;
      std::string leafRecordName;
      mlir::Value walk = cur;
      int guard = 0;
      while (walk && guard++ < 16) {
        auto d = walk.getDefiningOp<hlfir::DesignateOp>();
        if (!d)
          break;
        if (d.getComponent().has_value()) {
          if (leafRecordName.empty()) {
            auto pTy = inspectFortranType(d.getMemref().getType());
            if (pTy.isDerivedType)
              leafRecordName = pTy.derivedTypeName;
          }
          fields.push_back(d.getComponent()->str());
        }
        walk = unwrapHLFIRValue(d.getMemref());
      }
      if (!fields.empty()) {
        std::reverse(fields.begin(), fields.end());
        // Canonicalize by leaf struct type + leaf field (e.g. sizes_t%nel -> "sizes%nel")
        // so `runtime%sizes%nel` and `sizes%nel` unify cleanly!
        std::string fieldLeaf = fields.back();
        std::string canonicalKey =
            !leafRecordName.empty() ? ("field:" + leafRecordName + "%" + fieldLeaf)
                                    : ("field:" + fieldLeaf);
        std::string displayName =
            fields.size() >= 2 ? (fields[fields.size() - 2] + "%" + fieldLeaf)
                               : fieldLeaf;
        return SymbolicExpr::makeScalar(canonicalKey, displayName);
      }
    }
  }

  // If actual is a caller local variable assigned from a scalar field/dummy before the call
  // (e.g. `ilsize = sizes%nel1` in ale_dr_advect), look for its single defining assignment!
  if (const auto *v = callerInv.lookupVar(cur)) {
    if (auto it = callerCtx.scalarBindings.find(v->canonicalKey);
        it != callerCtx.scalarBindings.end())
      return it->second;

    if (v->dummyArgIdx < 0 && !v->isGlobal && !v->typeInfo.isArray) {
      const void *varTag =
          v->hlfirBase ? v->hlfirBase.getAsOpaquePointer() : static_cast<const void *>(v);
      if (visitedVars.insert(varTag).second) {
        // Count assignments first so cycles like `a = b; b = a` or multi-assign
        // locals never recurse unboundedly.
        int assignCount = 0;
        mlir::Value singleLoadMemref = nullptr;
        mlir::func::FuncOp callerFn = callerInv.funcOp;
        walkOpsIterative<hlfir::AssignOp>(
            callerFn.getOperation(), [&](hlfir::AssignOp asgn) {
              if (asgn.getLhs() == v->hlfirBase || asgn.getLhs() == v->firBase) {
                ++assignCount;
                if (assignCount == 1) {
                  if (auto ld = asgn.getRhs().getDefiningOp<fir::LoadOp>())
                    singleLoadMemref = ld.getMemref();
                }
              }
            });
        if (assignCount == 1 && singleLoadMemref) {
          if (auto found = extractActualScalarBindingImpl(
                  singleLoadMemref, callerInv, callerCtx, wp, visitedVars,
                  depth + 1))
            return found;
        }
      }
    }

    if (v->isGlobal) {
      if (auto cIt = wp.globalIntConstants.find(v->globalSymbol);
          cIt != wp.globalIntConstants.end())
        return SymbolicExpr::makeConst(cIt->second);
      return SymbolicExpr::makeScalar(v->canonicalKey, v->shortName);
    }

    if (v->dummyArgIdx >= 0 && !v->typeInfo.isArray)
      return SymbolicExpr::makeScalar(v->canonicalKey, v->shortName);
  }

  return nullptr;
}

static ExprPtr extractActualScalarBinding(
    mlir::Value actual, const FunctionInventory &callerInv,
    const CallContextBinding &callerCtx, const WholeProgram &wp) {
  std::unordered_set<const void *> visitedVars;
  return extractActualScalarBindingImpl(actual, callerInv, callerCtx, wp,
                                        visitedVars, 0);
}

// Resolve an actual array argument to its canonical (storageId, displayName).
static std::optional<std::pair<std::string, std::string>>
resolveActualArrayBinding(mlir::Value actual, const FunctionInventory &callerInv,
                          const CallContextBinding &callerCtx,
                          const WholeProgram &wp, StorageRegistry &storage) {
  if (!actual)
    return std::nullopt;

  // 1. Constant-indexed handle table: dh(elpressureid)%raddr -> StorageObject!
  if (auto hkOpt = extractHandleTableAccess(actual, wp)) {
    if (const auto *obj = storage.lookupHandle(*hkOpt)) {
      return std::make_pair(obj->id, obj->displayName);
    }
    // Even if allocation wasn't seen, preserve stable handle-slot identity!
    std::string hkey = hkOpt->toKey();
    std::string disp = "handle[" + std::to_string(hkOpt->constantIndex) + "]%" +
                       hkOpt->fieldName;
    auto &obj = storage.getOrCreate(hkey, disp, "handle_slot");
    return std::make_pair(obj.id, obj.displayName);
  }

  // 2. Derived-type array component: hydro%kappareg, hydro%eos%param, etc.
  if (auto comp = extractDerivedComponentArray(actual, callerInv)) {
    auto &obj = storage.getOrCreate(comp->first, comp->second, "derived_component");
    auto tyInfo = inspectFortranType(actual.getType());
    if (tyInfo.elementType && !obj.elementType)
      obj.elementType = tyInfo.elementType;
    return std::make_pair(obj.id, obj.displayName);
  }

  // 3. Direct variable (global, caller dummy forwarded from callerCtx, or local array)
  mlir::Value unwrapped = unwrapHLFIRValue(actual);
  if (const auto *v = callerInv.lookupVar(unwrapped)) {
    if (auto it = callerCtx.storageKeyRemap.find(v->canonicalKey);
        it != callerCtx.storageKeyRemap.end()) {
      std::string name = v->shortName;
      if (auto nIt = callerCtx.storageNameRemap.find(v->canonicalKey);
          nIt != callerCtx.storageNameRemap.end())
        name = nIt->second;
      return std::make_pair(it->second, name);
    }
    if (v->isGlobal && v->typeInfo.isArray) {
      std::string sid = "global:" + v->globalSymbol;
      auto &obj = storage.getOrCreate(sid, v->shortName, "module_global");
      if (v->typeInfo.elementType && !obj.elementType)
        obj.elementType = v->typeInfo.elementType;
      return std::make_pair(obj.id, obj.displayName);
    }
  }

  return std::nullopt;
}

WholeProgramAnalysisResult
runWholeProgramLoopAnalysis(const WholeProgram &wp, const DomainHints &hints,
                            bool strictConsoleIO) {
  WholeProgramAnalysisResult res;
  {
    llvm::PrettyStackTraceString tracePhase("Phase: StorageIdentityAnalysis");
    res.storage = runStorageIdentityAnalysis(wp);
  }
  {
    llvm::PrettyStackTraceString tracePhase("Phase: CalleeSummaryAnalysis");
    res.calleeSummaries = runCalleeSummaryAnalysis(wp, hints);
  }

  llvm::PrettyStackTraceString traceBind("Phase: InterproceduralBinding");

  // Top-down worklist propagation of call contexts (bounded to max 8 distinct contexts per function
  // to stay fast on large codebases while preserving polymorphic kernels like nel vs ncp!).
  constexpr size_t kMaxContextsPerFunc = 8;

  struct WorkItem {
    std::string funcSym;
    size_t ctxIdx;
  };
  std::queue<WorkItem> worklist;
  std::unordered_map<std::string, std::unordered_set<std::string>> seenSigs;

  auto enqueueContext = [&](const std::string &funcSym,
                            CallContextBinding ctx) {
    auto &vec = res.contextsByFunc[funcSym];
    if (vec.size() >= kMaxContextsPerFunc)
      return;
    std::string sig = ctx.signatureKey();
    if (!seenSigs[funcSym].insert(sig).second)
      return;
    ctx.contextId = "ctx_" + std::to_string(vec.size() + 1);
    size_t idx = vec.size();
    vec.push_back(std::move(ctx));
    worklist.push({funcSym, idx});
  };

  // Seed all root functions (functions with no callers, or PROGRAM_MAIN) + all drivers
  // that have non-trivial handle/scalar expressions directly at call sites!
  std::vector<std::string> allSyms;
  for (const auto &[sym, _] : wp.funcBySymbol)
    allSyms.push_back(sym);
  std::sort(allSyms.begin(), allSyms.end());

  for (const std::string &sym : allSyms) {
    auto callersIt = res.calleeSummaries.callersOf.find(sym);
    if (callersIt == res.calleeSummaries.callersOf.end() ||
        callersIt->second.empty()) {
      CallContextBinding rootCtx;
      rootCtx.callerDisplay = "<root>";
      enqueueContext(sym, std::move(rootCtx));
    }
  }

  // BFS propagation of bindings along call edges.
  while (!worklist.empty()) {
    WorkItem wi = worklist.front();
    worklist.pop();

    auto callerIt = wp.funcBySymbol.find(wi.funcSym);
    if (callerIt == wp.funcBySymbol.end())
      continue;
    const FunctionInventory &callerInv = *callerIt->second;
    // Copy context because enqueueContext may grow vectors for other functions.
    CallContextBinding callerCtx = res.contextsByFunc[wi.funcSym][wi.ctxIdx];

    for (const auto &cs : callerInv.calls) {
      if (cs.isIndirect || cs.calleeSymbol.empty())
        continue;
      // Avoid infinite propagation on direct recursion
      if (cs.calleeSymbol == wi.funcSym)
        continue;
      auto calleeIt = wp.funcBySymbol.find(cs.calleeSymbol);
      if (calleeIt == wp.funcBySymbol.end())
        continue;
      const FunctionInventory &calleeInv = *calleeIt->second;

      CallContextBinding childCtx;
      childCtx.callerDisplay = callerInv.displayName;
      childCtx.callSiteLoc = cs.sourceLoc;

      for (size_t aIdx = 0; aIdx < cs.operands.size(); ++aIdx) {
        const DeclaredVarInfo *formal =
            calleeInv.lookupDummyArg(static_cast<int>(aIdx));
        if (!formal)
          continue;
        mlir::Value actual = cs.operands[aIdx];

        if (formal->typeInfo.isArray) {
          if (auto resolved = resolveActualArrayBinding(
                  actual, callerInv, callerCtx, wp, res.storage)) {
            childCtx.storageKeyRemap[formal->canonicalKey] = resolved->first;
            childCtx.storageNameRemap[formal->canonicalKey] = resolved->second;
          }
        } else {
          if (auto scalarExpr = extractActualScalarBinding(actual, callerInv,
                                                           callerCtx, wp)) {
            childCtx.scalarBindings[formal->canonicalKey] = scalarExpr;
          }
        }
      }

      // Record observed (storage -> active extent & shape) bindings for scratch conflict detection!
      for (size_t aIdx = 0; aIdx < cs.operands.size(); ++aIdx) {
        const DeclaredVarInfo *formal =
            calleeInv.lookupDummyArg(static_cast<int>(aIdx));
        if (!formal || !formal->typeInfo.isArray)
          continue;
        auto sIt = childCtx.storageKeyRemap.find(formal->canonicalKey);
        if (sIt == childCtx.storageKeyRemap.end())
          continue;
        auto objIt = res.storage.objects.find(sIt->second);
        if (objIt == res.storage.objects.end())
          continue;

        // Determine active entity extent of this formal at this call site
        std::string activeExtKey;
        std::string activeExtName;
        if (!formal->declaredExtents.empty()) {
          const auto &lastExt = formal->declaredExtents.back();
          if (lastExt && lastExt->kind == ExprKind::ScalarVar) {
            if (auto bIt = childCtx.scalarBindings.find(lastExt->canonicalKey);
                bIt != childCtx.scalarBindings.end() && bIt->second) {
              activeExtKey = bIt->second->canonicalKey;
              activeExtName = bIt->second->name;
            } else {
              activeExtKey = lastExt->canonicalKey;
              activeExtName = lastExt->name;
            }
          }
        }
        if (!activeExtKey.empty()) {
          StorageObject::ObservedBinding ob;
          ob.calleeDisplay = calleeInv.displayName;
          ob.activeExtentKey = activeExtKey;
          ob.activeExtentName = activeExtName;
          ob.activeShape = formal->typeInfo.staticShape;
          ob.sourceLoc = cs.sourceLoc;
          objIt->second.observedBindings.push_back(std::move(ob));
        }
      }

      enqueueContext(cs.calleeSymbol, std::move(childCtx));
    }
  }

  // Ensure even functions in unreachable cycles/dead code (e.g. hydro_kn_tensorviscosity)
  // get analyzed with a default context so nothing is silently omitted!
  for (const std::string &sym : allSyms) {
    if (!res.contextsByFunc.count(sym)) {
      CallContextBinding defCtx;
      defCtx.contextId = "ctx_default";
      defCtx.callerDisplay = "<unreached>";
      res.contextsByFunc[sym].push_back(std::move(defCtx));
    }
  }

  // Run LoopAccessAnalysis for every function under each distinct context!
  for (size_t fnIdx = 0; fnIdx < allSyms.size(); ++fnIdx) {
    const std::string &sym = allSyms[fnIdx];
    const FunctionInventory &inv = *wp.funcBySymbol.at(sym);
    if (inv.isDeclaration)
      continue;
    llvm::PrettyStackTraceFormat traceLoop(
        "Phase: LoopAccessAnalysis (function %zu/%zu)", fnIdx + 1,
        allSyms.size());
    // Skip pointer-binding allocator utility helpers (data_entry*, data_reset*)?
    // No — analyze everything; MeshDiscovery/OffLoopAudit will classify non-mesh cleanly!

    const auto &contexts = res.contextsByFunc[sym];
    for (const auto &ctx : contexts) {
      LoopAnalysisOptions opts;
      opts.callContext =
          contexts.size() > 1
              ? (ctx.contextId + "@" + ctx.callerDisplay + "(" +
                 ctx.callSiteLoc + ")")
              : ctx.contextId;
      opts.varKeyRemap = ctx.storageKeyRemap;
      opts.varNameRemap = ctx.storageNameRemap;
      opts.scalarBindings = ctx.scalarBindings;
      opts.globalIntConstants = &wp.globalIntConstants;
      opts.strictConsoleIO = strictConsoleIO;
      opts.calleeLookup = [&](llvm::StringRef callee) {
        return res.calleeSummaries.lookup(callee);
      };
      opts.inventoryLookup =
          [&](llvm::StringRef callee) -> const FunctionInventory * {
        auto it = wp.funcBySymbol.find(callee.str());
        return it == wp.funcBySymbol.end() || it->second->isDeclaration
                   ? nullptr
                   : it->second;
      };
      opts.isPermutationMap = [&](llvm::StringRef key, llvm::StringRef name) {
        if (hints.isPermutationHint(name) || hints.isPermutationHint(key))
          return true;
        std::string low = name.lower();
        return low.find("sort") != std::string::npos ||
               low.find("perm") != std::string::npos;
      };

      auto fnLoops = analyzeFunctionLoops(inv, opts);
      for (auto &lp : fnLoops) {
        // Ensure unique loopId across multiple contexts of the same polymorphic kernel!
        if (contexts.size() > 1)
          lp.loopId += "_" + ctx.contextId;
        // Propagate dynamic-set flag if the loop's bound/arrays are dynamic!
        for (const auto &acc : lp.accesses) {
          if (const auto *obj = res.storage.lookup(acc.targetKey)) {
            if (obj->isDynamic && acc.indirectionDepth == 0) {
              // Note: dynamic sets (like ncp/nmx) are worth flagging as info/near-miss
              // if iterating on a dynamically reallocated set.
            }
          }
        }
        res.loops.push_back(std::move(lp));
      }
    }
  }

  return res;
}

} // namespace fua

//===- CalleeSummary.cpp - Bottom-up interprocedural callee effect analysis -===//

#include "FUA/Analysis/CalleeSummary.h"
#include "FUA/Analysis/UpdatePattern.h"

#include <algorithm>
#include <functional>
#include <unordered_set>

namespace fua {

CalleeEffectHook CalleeSummaryTable::lookup(llvm::StringRef sym) const {
  auto it = summaries.find(sym.str());
  if (it != summaries.end())
    return it->second;
  return CalleeEffectHook{};
}

// Determine if an external callee belongs to a stubbed module (mpi/io/omp).
static std::string checkStubCategory(mlir::Operation *callOp,
                                     llvm::StringRef calleeSym,
                                     const WholeProgram &wp,
                                     const DomainHints &hints) {
  if (hints.isHaloRoutineHint(calleeSym))
    return "mpi";
  if (hints.isIORoutineHint(calleeSym))
    return "io";
  if (calleeSym.starts_with("_QM")) {
    llvm::StringRef rest = calleeSym.drop_front(3);
    auto pPos = rest.find('P');
    if (pPos != llvm::StringRef::npos) {
      std::string mod = rest.take_front(pPos).lower();
      if (auto it = wp.stubModuleCategory.find(mod);
          it != wp.stubModuleCategory.end())
        return it->second;
    }
  }
  return classifyRuntimeCall(callOp, calleeSym, &wp.globalIntConstants);
}

static mlir::op2map::AccessMode combineMode(mlir::op2map::AccessMode a,
                                            mlir::op2map::AccessMode b) {
  using M = mlir::op2map::AccessMode;
  if (a == b)
    return a;
  if (a == M::unknown)
    return b;
  if (b == M::unknown)
    return a;
  return M::rw;
}

// Compute local (intraprocedural) effects of `inv`, then merge transitive callee summaries.
static CalleeEffectHook
summarizeFunction(const FunctionInventory &inv, const WholeProgram &wp,
                  const DomainHints &hints,
                  const std::map<std::string, CalleeEffectHook> &done) {
  CalleeEffectHook hook;
  hook.known = true;
  hook.hasLoops = !inv.doLoops.empty() || !inv.cfgLoops.empty();
  for (fir::DoLoopOp dl : inv.doLoops) {
    auto lb = tryEvalConstInt(fir::DoLoopOp(dl).getLowerBound());
    auto ub = tryEvalConstInt(fir::DoLoopOp(dl).getUpperBound());
    hook.hasLargeLoops |= !lb || !ub || *ub - *lb >= 16;
  }

  std::unordered_map<int, mlir::op2map::AccessMode> directParamMode;
  struct IndirectParamPair {
    int arrParam;
    int idxParam;
    mlir::op2map::AccessMode mode;
  };
  std::vector<IndirectParamPair> indirectPairs;

  auto recordDirectParam = [&](int idx, mlir::op2map::AccessMode m) {
    if (idx < 0)
      return;
    auto it = directParamMode.find(idx);
    if (it == directParamMode.end())
      directParamMode[idx] = m;
    else
      it->second = combineMode(it->second, m);
  };

  // Trace local scalar slots derived from a single scalar dummy arg
  // (e.g., `imat = MAX(mat, 0)` in eos_kn_getpressure before `eos_param(:, imat)`).
  std::unordered_map<const void *, int> localScalarToDummyArg;
  auto traceValueToDummyScalar = [&](mlir::Value rootVal) -> int {
    std::unordered_map<const void *, int> memo;
    std::function<int(mlir::Value, int)> dfs = [&](mlir::Value val,
                                                   int depth) -> int {
      if (!val || depth > 12)
        return -1;
      const void *key = val.getAsOpaquePointer();
      if (auto it = localScalarToDummyArg.find(key);
          it != localScalarToDummyArg.end())
        return it->second;
      if (auto mit = memo.find(key); mit != memo.end())
        return mit->second == -2 ? -1 : mit->second;
      memo[key] = -2; // in-progress cycle guard
      if (const auto *v = inv.lookupVar(val)) {
        if (v->dummyArgIdx >= 0 && !v->typeInfo.isArray)
          return memo[key] = v->dummyArgIdx;
      }
      mlir::Operation *def = val.getDefiningOp();
      if (!def)
        return memo[key] = -1;
      if (auto conv = llvm::dyn_cast<fir::ConvertOp>(def))
        return memo[key] = dfs(conv.getValue(), depth + 1);
      if (auto nr = llvm::dyn_cast<hlfir::NoReassocOp>(def))
        return memo[key] = dfs(nr.getVal(), depth + 1);
      if (auto ld = llvm::dyn_cast<fir::LoadOp>(def))
        return memo[key] = dfs(ld.getMemref(), depth + 1);
      // Propagate through single-variable arithmetic/clamp ops (MAX, MIN, ABS, ADD, SUB)
      for (mlir::Value opnd : def->getOperands()) {
        int d = dfs(opnd, depth + 1);
        if (d >= 0)
          return memo[key] = d;
      }
      return memo[key] = -1;
    };
    return dfs(rootVal, 0);
  };

  {
    mlir::func::FuncOp preFn = inv.funcOp;
    walkOpsIterative(preFn.getOperation(), [&](mlir::Operation *op) {
      mlir::Value lhs, rhs;
      if (auto asgn = llvm::dyn_cast<hlfir::AssignOp>(op)) {
        lhs = asgn.getLhs();
        rhs = asgn.getRhs();
      } else if (auto st = llvm::dyn_cast<fir::StoreOp>(op)) {
        lhs = st.getMemref();
        rhs = st.getValue();
      }
      if (lhs && rhs && !lhs.getDefiningOp<hlfir::DesignateOp>()) {
        int d = traceValueToDummyScalar(rhs);
        if (d >= 0)
          localScalarToDummyArg[lhs.getAsOpaquePointer()] = d;
      }
    });
  }

  auto checkIndexIsDummyScalar = [&](mlir::Value idxVal) -> int {
    return traceValueToDummyScalar(idxVal);
  };

  auto inspectDesignate = [&](hlfir::DesignateOp des,
                              mlir::op2map::AccessMode m) {
    mlir::Value base = unwrapHLFIRValue(des.getMemref());
    const auto *var = inv.lookupVar(base);
    if (!var)
      return;
    if (var->isGlobal && m != mlir::op2map::AccessMode::read)
      hook.hasGlobalWrite = true;
    if (var->dummyArgIdx < 0)
      return;

    // Check if any subscript of this dummy array is another dummy scalar arg!
    // (e.g. eos_kn_getpressure(imat, ..., eos_type, eos_param, ...) -> eos_type(imat), eos_param(:, imat))
    int idxParam = -1;
    for (mlir::Value sub : des.getIndices()) {
      int candidate = checkIndexIsDummyScalar(sub);
      if (candidate >= 0 && candidate != var->dummyArgIdx) {
        const auto *idxVar = inv.lookupDummyArg(candidate);
        if (idxVar && !idxVar->typeInfo.isArray) {
          idxParam = candidate;
          break;
        }
      }
    }

    if (idxParam >= 0) {
      bool dup = false;
      for (auto &p : indirectPairs) {
        if (p.arrParam == var->dummyArgIdx && p.idxParam == idxParam) {
          p.mode = combineMode(p.mode, m);
          dup = true;
          break;
        }
      }
      if (!dup)
        indirectPairs.push_back({var->dummyArgIdx, idxParam, m});
    } else {
      recordDirectParam(var->dummyArgIdx, m);
    }
  };

  mlir::func::FuncOp fn = inv.funcOp;
  walkOpsIterative(fn.getOperation(), [&](mlir::Operation *op) {
    if (auto ld = llvm::dyn_cast<fir::LoadOp>(op)) {
      if (findConsumingUpdate(op))
        return; // the `x` on the right of `x = x + ...`
      if (auto des = ld.getMemref().getDefiningOp<hlfir::DesignateOp>()) {
        inspectDesignate(des, mlir::op2map::AccessMode::read);
      } else if (const auto *v = inv.lookupVar(ld.getMemref())) {
        if (v->dummyArgIdx >= 0)
          recordDirectParam(v->dummyArgIdx, mlir::op2map::AccessMode::read);
      }
    } else if (auto st = llvm::dyn_cast<fir::StoreOp>(op)) {
      if (auto des = st.getMemref().getDefiningOp<hlfir::DesignateOp>()) {
        inspectDesignate(des, matchSelfUpdate(st.getMemref(), st.getValue()).mode);
      } else if (const auto *v = inv.lookupVar(st.getMemref())) {
        if (v->dummyArgIdx >= 0)
          recordDirectParam(v->dummyArgIdx,
                            matchSelfUpdate(st.getMemref(), st.getValue()).mode);
        if (v->isGlobal)
          hook.hasGlobalWrite = true;
      }
    } else if (auto asgn = llvm::dyn_cast<hlfir::AssignOp>(op)) {
      if (auto des = asgn.getLhs().getDefiningOp<hlfir::DesignateOp>()) {
        inspectDesignate(des, matchSelfUpdate(asgn.getLhs(), asgn.getRhs()).mode);
      } else if (const auto *v = inv.lookupVar(asgn.getLhs())) {
        if (v->dummyArgIdx >= 0)
          recordDirectParam(v->dummyArgIdx,
                            matchSelfUpdate(asgn.getLhs(), asgn.getRhs()).mode);
        if (v->isGlobal)
          hook.hasGlobalWrite = true;
      }
      if (auto rDes = asgn.getRhs().getDefiningOp<hlfir::DesignateOp>()) {
        inspectDesignate(rDes, mlir::op2map::AccessMode::read);
      } else if (const auto *rv = inv.lookupVar(asgn.getRhs())) {
        if (rv->dummyArgIdx >= 0)
          recordDirectParam(rv->dummyArgIdx, mlir::op2map::AccessMode::read);
      }
    } else if (auto alloc = llvm::dyn_cast<fir::AllocMemOp>(op)) {
      auto uniq = alloc.getUniqName();
      if (!uniq || !uniq->starts_with(".tmp"))
        hook.hasAlloc = true;
    }
  });

  // Merge direct and transitive callee effects.
  for (const auto &cs : inv.calls) {
    if (cs.isIndirect) {
      hook.hasIndirectCall = true;
      continue;
    }
    std::string rt = checkStubCategory(cs.callOp, cs.calleeSymbol, wp, hints);
    if (rt == "alloc" || rt == "dealloc" || rt == "move_alloc") {
      hook.hasAlloc = true;
      continue;
    }
    if (rt == "console_io") {
      hook.hasConsoleIO = true;
      continue;
    }
    if (rt == "io") {
      hook.hasIO = true;
      continue;
    }
    if (rt == "mpi") {
      hook.hasMPI = true;
      continue;
    }
    auto it = done.find(cs.calleeSymbol);
    if (it != done.end()) {
      const auto &sub = it->second;
      hook.hasAlloc = hook.hasAlloc || sub.hasAlloc;
      hook.hasIO = hook.hasIO || sub.hasIO;
      hook.hasConsoleIO = hook.hasConsoleIO || sub.hasConsoleIO;
      hook.hasMPI = hook.hasMPI || sub.hasMPI;
      hook.hasIndirectCall = hook.hasIndirectCall || sub.hasIndirectCall;
      hook.hasGlobalWrite = hook.hasGlobalWrite || sub.hasGlobalWrite;
      hook.hasLoops = hook.hasLoops || sub.hasLoops;
      hook.hasLargeLoops = hook.hasLargeLoops || sub.hasLargeLoops;

      // Forward parameter effects from callee to caller formal params!
      for (const auto &pe : sub.paramEffects) {
        if (pe.paramIdx < 0 ||
            static_cast<size_t>(pe.paramIdx) >= cs.operands.size())
          continue;
        mlir::Value actual = unwrapHLFIRValue(cs.operands[pe.paramIdx]);
        if (auto des = actual ? actual.getDefiningOp<hlfir::DesignateOp>()
                              : hlfir::DesignateOp();
            des && !des.getComponent().has_value()) {
          inspectDesignate(des, pe.mode); // an element or section: `elx(3)`
          continue;
        }
        const auto *callerArr = inv.lookupVar(cs.operands[pe.paramIdx]);
        if (!callerArr || callerArr->dummyArgIdx < 0)
          continue;
        if (pe.isIndirectViaParam && pe.indexParamIdx >= 0 &&
            static_cast<size_t>(pe.indexParamIdx) < cs.operands.size()) {
          const auto *callerIdx = inv.lookupVar(cs.operands[pe.indexParamIdx]);
          if (callerIdx && callerIdx->dummyArgIdx >= 0) {
            indirectPairs.push_back(
                {callerArr->dummyArgIdx, callerIdx->dummyArgIdx, pe.mode});
            continue;
          }
        }
        recordDirectParam(callerArr->dummyArgIdx, pe.mode);
      }
    }
  }

  for (const auto &p : indirectPairs) {
    CalleeParamEffect eff;
    eff.paramIdx = p.arrParam;
    eff.mode = p.mode;
    eff.isIndirectViaParam = true;
    eff.indexParamIdx = p.idxParam;
    hook.paramEffects.push_back(eff);
  }
  for (const auto &[pIdx, m] : directParamMode) {
    // Skip if already represented as indirect effect on same param
    bool hasInd = false;
    for (const auto &ip : indirectPairs)
      if (ip.arrParam == pIdx)
        hasInd = true;
    if (hasInd)
      continue;
    CalleeParamEffect eff;
    eff.paramIdx = pIdx;
    eff.mode = m;
    hook.paramEffects.push_back(eff);
  }

  hook.isPure = !hook.hasAlloc && !hook.hasIO && !hook.hasMPI &&
                !hook.hasIndirectCall && !hook.hasGlobalWrite;
  return hook;
}

CalleeSummaryTable runCalleeSummaryAnalysis(const WholeProgram &wp,
                                            const DomainHints &hints) {
  CalleeSummaryTable table;

  // Build call graph among defined functions.
  std::vector<std::string> nodes;
  nodes.reserve(wp.funcBySymbol.size());
  for (const auto &[sym, inv] : wp.funcBySymbol) {
    nodes.push_back(sym);
    std::unordered_set<std::string> seen;
    for (const auto &cs : inv->calls) {
      if (cs.isIndirect || cs.calleeSymbol.empty())
        continue;
      if (wp.funcBySymbol.count(cs.calleeSymbol) &&
          seen.insert(cs.calleeSymbol).second) {
        table.callGraph[sym].push_back(cs.calleeSymbol);
        table.callersOf[cs.calleeSymbol].push_back(sym);
      }
    }
  }
  std::sort(nodes.begin(), nodes.end());

  // Iterative Tarjan's SCC yields SCCs in reverse topological order (callees before callers!)
  // using O(1) C++ stack space even on huge call graphs.
  int indexCounter = 0;
  std::unordered_map<std::string, int> indexMap, lowlink;
  std::unordered_set<std::string> onStack;
  std::vector<std::string> tarjanStack;
  std::vector<std::vector<std::string>> sccs;

  struct TarjanFrame {
    std::string v;
    const std::vector<std::string> *adj = nullptr;
    size_t nextIdx = 0;
  };
  std::vector<TarjanFrame> dfsStack;

  for (const std::string &startNode : nodes) {
    if (indexMap.count(startNode))
      continue;
    auto pushNode = [&](const std::string &u) {
      indexMap[u] = lowlink[u] = indexCounter++;
      tarjanStack.push_back(u);
      onStack.insert(u);
      auto it = table.callGraph.find(u);
      const std::vector<std::string> *adj =
          (it != table.callGraph.end()) ? &it->second : nullptr;
      dfsStack.push_back({u, adj, 0});
    };
    pushNode(startNode);

    while (!dfsStack.empty()) {
      auto &fr = dfsStack.back();
      if (fr.adj && fr.nextIdx < fr.adj->size()) {
        const std::string &w = (*fr.adj)[fr.nextIdx++];
        if (!indexMap.count(w)) {
          pushNode(w);
        } else if (onStack.count(w)) {
          lowlink[fr.v] = std::min(lowlink[fr.v], indexMap[w]);
        }
      } else {
        std::string v = fr.v;
        dfsStack.pop_back();
        if (!dfsStack.empty()) {
          const std::string &parent = dfsStack.back().v;
          lowlink[parent] = std::min(lowlink[parent], lowlink[v]);
        }
        if (lowlink[v] == indexMap[v]) {
          std::vector<std::string> comp;
          while (true) {
            std::string w = tarjanStack.back();
            tarjanStack.pop_back();
            onStack.erase(w);
            comp.push_back(w);
            if (w == v)
              break;
          }
          sccs.push_back(std::move(comp));
        }
      }
    }
  }

  // Summarize bottom-up (2 passes within cyclic SCCs for fixpoint).
  for (const auto &scc : sccs) {
    bool isRec = scc.size() > 1;
    if (scc.size() == 1) {
      const auto &fn = scc.front();
      if (auto it = table.callGraph.find(fn); it != table.callGraph.end()) {
        if (std::find(it->second.begin(), it->second.end(), fn) !=
            it->second.end())
          isRec = true;
      }
    }
    if (isRec) {
      for (const auto &fn : scc)
        table.recursiveFuncs.insert(fn);
    }

    int iters = isRec ? 2 : 1;
    for (int k = 0; k < iters; ++k) {
      for (const auto &fn : scc) {
        auto it = wp.funcBySymbol.find(fn);
        if (it == wp.funcBySymbol.end())
          continue;
        table.summaries[fn] =
            summarizeFunction(*it->second, wp, hints, table.summaries);
      }
    }
  }

  return table;
}

} // namespace fua

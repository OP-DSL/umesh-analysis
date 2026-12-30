//===- ConversionAspects.cpp - What would conversion take? ----------------===//

#include "FUA/Analysis/ConversionAspects.h"
#include "FUA/Analysis/DiagnosticCodes.h"

#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <set>
#include <unordered_set>

namespace fua {

llvm::StringRef remedyName(Remedy r) {
  switch (r) {
  case Remedy::None:
    return "none";
  case Remedy::Automatic:
    return "automatic";
  case Remedy::LibraryFeature:
    return "library_feature";
  case Remedy::Check:
    return "check_data";
  case Remedy::AnalyzerGap:
    return "analyzer_gap";
  case Remedy::SourceChange:
    return "source_change";
  case Remedy::KeepOutside:
    return "keep_outside";
  case Remedy::Driver:
    return "driver";
  }
  return "none";
}

Remedy remedyForCode(llvm::StringRef code) {
  using namespace diag;
  static const std::map<llvm::StringRef, Remedy> kRemedies = {
      // Compose the maps once at setup; both must be constant afterwards.
      {E_DOUBLE_INDIRECTION, Remedy::Automatic},
      {E_DOUBLE_INDIRECTION_PERMUTATION, Remedy::Automatic},
      // Renumber the set, or iterate it directly.
      {E_PERMUTATION_INDIRECT_WRITE, Remedy::Automatic},
      // Pass all components and select inside the kernel.
      {E_RUNTIME_COMPONENT_INDEX, Remedy::Automatic},
      // Move the short loop into the kernel.
      {E_INVERTED_ARITY_OUTER_LOOP, Remedy::Automatic},
      // Split into a map and a flag.
      {E_SIGNED_DUAL_PURPOSE_MAP, Remedy::Automatic},
      {E_VARIABLE_ARITY_CSR, Remedy::LibraryFeature},
      {E_ARGMIN_ARGMAX_REDUCTION, Remedy::LibraryFeature},
      // E_DYNAMIC_SET_ITERATION only says that the set is resized.
      {E_INDIRECT_WRITE_CONFLICT, Remedy::Check},
      {E_STENCIL_SHIFTED_INDEX, Remedy::Check},
      {E_NON_AFFINE_INDEX, Remedy::AnalyzerGap},
      {E_UNDERDEFINED_LOOP_BOUND, Remedy::AnalyzerGap},
      {E_UNDERDEFINED_INDEX_EXPR, Remedy::AnalyzerGap},
      {E_UNDERDEFINED_BASE_ARRAY, Remedy::AnalyzerGap},
      {E_UNRESOLVED_CALLEE, Remedy::AnalyzerGap},
      {E_SHAPE_ERASURE_UNRESOLVED, Remedy::AnalyzerGap},
      {E_UNSUPPORTED_HLFIR_OP, Remedy::AnalyzerGap},
      {E_MAP_SET_MISMATCH, Remedy::AnalyzerGap},
      {E_DYNAMIC_ALLOC_IN_LOOP, Remedy::SourceChange},
      {E_IO_IN_LOOP, Remedy::SourceChange},
      {E_MPI_IN_LOOP, Remedy::SourceChange},
      {E_INDIRECT_PROC_PTR_CALL, Remedy::SourceChange},
      {E_GLOBAL_STATE_MUTATION, Remedy::SourceChange},
      {E_RECURSION, Remedy::SourceChange},
      {E_LOOP_CARRIED_DEP, Remedy::KeepOutside},
      {E_INDIRECT_RW_CONFLICT, Remedy::KeepOutside},
      {E_LINKED_LIST_TRAVERSAL, Remedy::KeepOutside},
      {E_EARLY_EXIT_OR_RETURN, Remedy::KeepOutside},
      {E_UNSTRUCTURED_CFG_GOTO, Remedy::KeepOutside},
  };
  auto it = kRemedies.find(code);
  return it != kRemedies.end() ? it->second : Remedy::None;
}

namespace {

constexpr int64_t kDriverTrips = 16;

// "f_loop_3_ctx_2" -> "f_loop_3": the loop without its call context.
std::string stripCtx(llvm::StringRef id) {
  size_t pos = id.rfind("_ctx_");
  if (pos != llvm::StringRef::npos &&
      llvm::all_of(id.drop_front(pos + 5), llvm::isDigit))
    return id.take_front(pos).str();
  return id.str();
}

// Every map used by a conflicting write was seen to hit each target once.
bool conflictsRefutedByProbe(const AnalyzedLoop &loop,
                             const RuntimeLoopView *view) {
  if (!view)
    return false;
  std::set<std::string> injective;
  for (const auto &arg : view->args)
    if (arg.isMap && arg.mapProbe.valid && arg.mapProbe.rank == 1 &&
        arg.mapProbe.allUnique)
      injective.insert(arg.targetName);
  bool any = false;
  for (const auto &acc : loop.accesses) {
    if (acc.targetKind != "dat" || acc.indirectionDepth != 1 ||
        (acc.mode != mlir::op2map::AccessMode::write &&
         acc.mode != mlir::op2map::AccessMode::rw))
      continue;
    any = true;
    if (acc.mapChainNames.size() != 1 ||
        !injective.count(acc.mapChainNames.front()))
      return false;
  }
  return any;
}

std::vector<std::string> blockingCodes(const AnalyzedLoop &loop,
                                       const RuntimeLoopView *view) {
  std::set<std::string> codes;
  bool refuted = conflictsRefutedByProbe(loop, view);
  for (const auto &iss : loop.issues) {
    if (remedyForCode(iss.code) == Remedy::None)
      continue;
    if (refuted && iss.code == diag::E_INDIRECT_WRITE_CONFLICT)
      continue;
    codes.insert(iss.code);
  }
  return {codes.begin(), codes.end()};
}

bool isDriver(const AnalyzedLoop &loop, const RuntimeLoopView *view) {
  if (loop.nestRole == "container")
    return true;
  return view && view->exercised && view->maxTrip <= kDriverTrips &&
         loop.nest.callsLargeLoops;
}

} // namespace

Remedy remedyForLoop(const AnalyzedLoop &loop, const RuntimeLoopView *view) {
  if (isDriver(loop, view))
    return Remedy::Driver;
  Remedy worst = Remedy::None;
  for (const std::string &code : blockingCodes(loop, view))
    worst = std::max(worst, remedyForCode(code));
  return worst;
}

void applyCsrProfile(MeshModel &model, const RuntimeProfile &profile) {
  // Static loop ids are shared between the loop records and the profile.
  std::unordered_map<const mlir::Operation *, std::vector<std::string>> idsByOp;
  for (const AnalyzedLoop &lp : model.loops)
    if (lp.anchorOp)
      idsByOp[lp.anchorOp].push_back(lp.loopId);
  std::unordered_map<std::string, const RuntimeLoopRecord *> recById;
  for (const RuntimeLoopRecord &r : profile.loops)
    recById.emplace(stripCtx(r.loopId), &r);

  for (CsrLoopInfo &c : model.csrLoops) {
    const RuntimeLoopRecord *rec = nullptr;
    for (const std::string &id : idsByOp[c.outerOp])
      if (auto it = recById.find(stripCtx(id)); it != recById.end())
        rec = it->second;
    if (!rec || !rec->exercised)
      continue;
    c.exercised = true;
    c.invocations = rec->invocations;
    c.selfMs = static_cast<double>(rec->selfNs) / 1e6;
    if (!rec->csr)
      continue;
    c.probe = rec->csr;
    for (const RuntimeCsrValue &v : rec->csr->values)
      if (v.index >= 0 &&
          v.index < static_cast<int64_t>(c.entryArrays.size())) {
        CsrEntryArray &e = c.entryArrays[v.index];
        constexpr int64_t kRoundoff = 1000; // 1e-12 relative
        e.observed = v.symDiffE15 == 0            ? "symmetric_exact"
                     : v.symDiffE15 <= kRoundoff  ? "symmetric_roundoff"
                     : v.antiDiffE15 == 0         ? "antisymmetric_exact"
                     : v.antiDiffE15 <= kRoundoff ? "antisymmetric_roundoff"
                                                  : "unrelated";
      }
    bool edgeVerdict = llvm::StringRef(c.verdict).starts_with("edge_loop");
    if (edgeVerdict && c.probe->unpaired > 0) {
      c.verdict = "entry_loop"; // no partner for some entries
    } else if (c.verdict == "edge_loop_saves_flops_if_values") {
      bool holds = true, known = true;
      for (const CsrEntryArray &e : c.entryArrays) {
        known &= !e.observed.empty();
        holds &= llvm::StringRef(e.observed).starts_with(e.assumed);
      }
      if (known)
        c.verdict = holds ? "edge_loop_saves_flops_observed"
                          : "edge_loop_same_flops";
    }
  }
}

CodebaseAspects computeAspects(const WholeProgram &wp, const MeshModel &model,
                               const RuntimeFusionResult *rtFusion) {
  CodebaseAspects out;
  out.hasProfile = rtFusion && rtFusion->loaded;
  if (out.hasProfile)
    out.programNs = rtFusion->totalProgramWallNs;

  auto viewOf = [&](size_t i) -> const RuntimeLoopView * {
    if (!out.hasProfile || i >= rtFusion->loopViews.size() ||
        !rtFusion->loopViews[i])
      return nullptr;
    return &*rtFusion->loopViews[i];
  };

  // One entry per source loop: the least favourable of its call contexts.
  struct SourceLoop {
    size_t index;
    Remedy remedy;
  };
  std::map<std::string, SourceLoop> bySource;
  auto siteOf = [](const AnalyzedLoop &lp) {
    return lp.enclosingFuncSym + "|" + stripCtx(lp.loopId);
  };
  auto touchesSetData = [](const AnalyzedLoop &lp) {
    return llvm::any_of(lp.accesses, [](const AnalyzedAccess &a) {
      return a.targetKind == "dat";
    });
  };
  for (size_t i = 0; i < model.loops.size(); ++i) {
    const AnalyzedLoop &lp = model.loops[i];
    Remedy r = remedyForLoop(lp, viewOf(i));
    auto [it, isNew] = bySource.emplace(siteOf(lp), SourceLoop{i, r});
    if (!isNew && r > it->second.remedy)
      it->second = {i, r};
  }

  using C = mlir::op2map::LoopClassification;
  std::unordered_set<const mlir::Operation *> candidateOps;
  std::set<std::string> candidateFuncs;
  for (const auto &[_, sl] : bySource) {
    const AnalyzedLoop &lp = model.loops[sl.index];
    const RuntimeLoopView *view = viewOf(sl.index);
    uint64_t ns =
        view ? static_cast<uint64_t>(view->selfTimeMs * 1e6) : 0;
    bool arrayStmt =
        lp.loopKind == "whole_array" || lp.loopKind == "array_reduction";
    auto add = [&](CodebaseAspects::Table &t, const std::string &key) {
      t[key].count++;
      t[key].selfNs += ns;
    };
    add(out.loopRoles, sl.remedy == Remedy::Driver ? "driver"
                       : arrayStmt                 ? "array_statement"
                       : lp.loopKind == "cfg_loop" ? "while_or_exit_loop"
                       : lp.classification == C::non_mesh
                           ? "not_over_mesh"
                           : lp.nestRole);
    if (sl.remedy != Remedy::Driver && lp.classification == C::non_mesh) {
      add(out.remedies, "not_over_mesh");
      continue;
    }
    add(out.remedies, remedyName(sl.remedy).str());
    if (sl.remedy == Remedy::Driver)
      continue;
    std::string key;
    for (const std::string &code : blockingCodes(lp, view))
      key += (key.empty() ? "" : " + ") + code;
    add(out.blockers, key.empty() ? "none" : key);

    if (!touchesSetData(lp))
      continue;
    candidateFuncs.insert(lp.enclosingFuncSym);
    if (lp.anchorOp)
      candidateOps.insert(lp.anchorOp);
    std::set<std::string> forms; // a loop's time counts once per form
    for (const AnalyzedAccess &a : lp.accesses) {
      if (a.targetKind != "dat")
        continue;
      std::string form;
      if (llvm::StringRef(a.localExpr).contains('%'))
        form = "derived_type_component";
      else if (a.isPointer)
        form = "local_pointer";
      else if (a.dummyArgIdx >= 0)
        form = a.isAssumedSize                    ? "dummy_assumed_size"
               : !a.targetDeclaredExtents.empty() ? "dummy_explicit_shape"
                                                  : "dummy_assumed_shape";
      else if (a.isGlobal)
        form = "module_array";
      else
        form = a.isAllocatable ? "local_allocatable" : "local_or_other";
      out.dataAccess[form].count++;
      if (forms.insert(form).second)
        out.dataAccess[form].selfNs += ns;
    }
  }

  for (const DiscoveredMap &m : model.maps)
    out.mapArity[m.arity > 0 ? std::to_string(m.arity) : "variable"].count++;

  // Style and communication, from the IR.
  std::set<std::string> p2pProcs;
  std::map<std::string, std::set<std::string>> callersOf;
  uint64_t procs = 0;
  static constexpr llvm::StringLiteral kMpiOps[] = {
      "ineighbor_alltoall", "neighbor_alltoall", "neighbor_allgather",
      "sendrecv",  "isend",     "irecv",   "send_init", "recv_init",
      "startall",  "waitall",   "waitany", "wait",      "send",
      "recv",      "allreduce", "reduce",  "bcast",     "allgather",
      "gather",    "scatter",   "alltoall", "barrier",  "win_",
      "put",       "get_accumulate"};
  for (const LoadedUnit &unit : wp.units) {
    for (fir::GlobalOp g : const_cast<std::vector<fir::GlobalOp> &>(unit.globals))
      if (g.getLinkName() && *g.getLinkName() == "common")
        out.codeStyle["common_blocks"].count++;
    for (const FunctionInventory &inv : unit.functions) {
      if (inv.isDeclaration)
        continue;
      ++procs;
      bool assoc = false, cray = false;
      for (const DeclaredVarInfo &v : inv.vars)
        if (auto dec =
                llvm::dyn_cast_or_null<hlfir::DeclareOp>(v.declareOp)) {
          assoc |= dec.getStorage() != nullptr;
          if (auto attrs = dec.getFortranAttrs())
            cray |= bitEnumContainsAny(
                *attrs, fir::FortranVariableFlagsEnum::cray_pointer |
                            fir::FortranVariableFlagsEnum::cray_pointee);
        }
      if (assoc)
        out.codeStyle["procedures_using_common_or_equivalence"].count++;
      if (cray)
        out.codeStyle["procedures_using_cray_pointers"].count++;
      for (const CallSiteInfo &c : inv.calls) {
        callersOf[c.calleeSymbol].insert(inv.symName);
        std::string low = llvm::StringRef(c.calleeSymbol).lower();
        bool inCandidate = false;
        for (mlir::Operation *p = c.callOp; p && !inCandidate;
             p = p->getParentOp())
          inCandidate = candidateOps.count(p);
        if (c.isIndirect)
          out.codeStyle[inCandidate ? "procedure_pointer_calls_in_mesh_loops"
                                    : "procedure_pointer_calls_elsewhere"]
              .count++;
        if (low.find("charactercompare") != std::string::npos)
          out.codeStyle[inCandidate ? "string_compares_in_mesh_loops"
                                    : "string_compares_elsewhere"]
              .count++;
        if (!c.isRuntimeCall && !c.isIndirect && inCandidate)
          out.codeStyle["procedure_calls_in_mesh_loops"].count++;
        auto pos = low.find("mpi_");
        if (pos != std::string::npos && c.runtimeCategory == "mpi") {
          llvm::StringRef rest = llvm::StringRef(low).drop_front(pos + 4);
          std::string op = "other";
          for (llvm::StringRef k : kMpiOps)
            if (rest.starts_with(k)) {
              op = k.str();
              break;
            }
          out.mpi[op].count++;
          if (op == "isend" || op == "irecv" || op == "send" || op == "recv" ||
              op == "sendrecv" || op == "startall" ||
              llvm::StringRef(op).contains("neighbor"))
            p2pProcs.insert(inv.symName);
        }
      }
      walkOpsIterative<fir::DispatchOp>(
          const_cast<mlir::func::FuncOp &>(inv.funcOp).getOperation(),
          [&](fir::DispatchOp d) {
            bool inCandidate = false;
            for (mlir::Operation *p = d; p && !inCandidate;
                 p = p->getParentOp())
              inCandidate = candidateOps.count(p);
            out.codeStyle[inCandidate ? "dynamic_dispatch_in_mesh_loops"
                                      : "dynamic_dispatch_elsewhere"]
                .count++;
          });
    }
  }
  std::set<std::string> exchangeCallers;
  for (const std::string &p : p2pProcs)
    exchangeCallers.insert(callersOf[p].begin(), callersOf[p].end());
  out.size["procedures_with_point_to_point_mpi"] = p2pProcs.size();
  out.size["procedures_calling_point_to_point_ones"] = exchangeCallers.size();

  size_t failed = 0;
  for (const LoadedUnit &u : wp.units)
    failed += u.parseFailed || u.meta.status == "failed";
  out.size["source_files"] = wp.units.size();
  out.size["source_files_not_analysed"] = failed;
  out.size["procedures"] = procs;
  out.size["procedures_with_mesh_loops"] = candidateFuncs.size();
  out.size["sets"] = model.sets.size();
  out.size["maps"] = model.maps.size();
  out.size["dats"] = model.dats.size();

  for (const CsrLoopInfo &c : model.csrLoops) {
    // The reasons are fixed phrases and IR operation names.
    std::string why = c.whyOther.empty() ? "" : " (" + c.whyOther + ")";
    auto &s = out.csr[c.kind + why + " -> " + c.verdict];
    s.count++;
    s.selfNs += static_cast<uint64_t>(c.selfMs * 1e6);
  }

  // Where host code touches set data between loops: an upper bound on the
  // host_begin/host_end regions, one per procedure and one per procedure that
  // ran.
  std::set<std::string> offProcs, offProcsRun, ran;
  if (out.hasProfile)
    ran.insert(rtFusion->exercisedProcs.begin(),
               rtFusion->exercisedProcs.end());
  for (const OffLoopAccess &a : model.offLoopAccesses) {
    out.offLoop[a.kind].count++;
    offProcs.insert(a.enclosingFuncSym);
    if (ran.count(a.enclosingFuncSym))
      offProcsRun.insert(a.enclosingFuncSym);
  }
  out.hostRegions["procedures_using_set_data_off_loop"] = offProcs.size();
  if (out.hasProfile)
    out.hostRegions["procedures_using_set_data_off_loop_and_run"] =
        offProcsRun.size();
  return out;
}

} // namespace fua

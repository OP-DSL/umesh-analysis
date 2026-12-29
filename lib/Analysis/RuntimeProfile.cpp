//===- RuntimeProfile.cpp - Dynamic execution profile loader & fusion -----===//

#include "FUA/Analysis/RuntimeProfile.h"

#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <unordered_map>

namespace fua {

namespace {

std::string stripCtxSuffix(llvm::StringRef loopId) {
  auto pos = loopId.rfind("_ctx_");
  if (pos == llvm::StringRef::npos || pos + 5 >= loopId.size())
    return loopId.str();
  llvm::StringRef tail = loopId.drop_front(pos + 5);
  bool allDigits = !tail.empty() &&
                   std::all_of(tail.begin(), tail.end(), [](char c) {
                     return c >= '0' && c <= '9';
                   });
  return allDigits ? loopId.take_front(pos).str() : loopId.str();
}

uint64_t jsonU64(const llvm::json::Object &obj, llvm::StringRef key) {
  if (auto v = obj.getInteger(key))
    return *v >= 0 ? static_cast<uint64_t>(*v) : 0;
  if (auto n = obj.getNumber(key))
    return *n >= 0.0 ? static_cast<uint64_t>(*n) : 0;
  return 0;
}

int64_t jsonI64(const llvm::json::Object &obj, llvm::StringRef key,
                int64_t def = 0) {
  if (auto v = obj.getInteger(key))
    return *v;
  return def;
}

std::string formatSizeKey(const std::vector<int64_t> &sizes) {
  std::ostringstream os;
  for (size_t i = 0; i < sizes.size(); ++i) {
    if (i > 0)
      os << ",";
    os << sizes[i];
  }
  return os.str();
}

struct DisjointSet {
  std::vector<size_t> parent;
  explicit DisjointSet(size_t n) : parent(n) {
    std::iota(parent.begin(), parent.end(), 0);
  }
  size_t find(size_t x) {
    while (parent[x] != x) {
      parent[x] = parent[parent[x]];
      x = parent[x];
    }
    return x;
  }
  void unite(size_t a, size_t b) {
    a = find(a);
    b = find(b);
    if (a != b)
      parent[b] = a;
  }
};

} // namespace

llvm::Expected<RuntimeProfile> loadRuntimeProfile(llvm::StringRef jsonPath) {
  auto bufOrErr = llvm::MemoryBuffer::getFile(jsonPath);
  if (!bufOrErr)
    return llvm::createStringError(bufOrErr.getError(),
                                   "cannot read runtime profile '%s'",
                                   jsonPath.str().c_str());

  auto valOrErr = llvm::json::parse((*bufOrErr)->getBuffer());
  if (!valOrErr)
    return valOrErr.takeError();

  const auto *root = valOrErr->getAsObject();
  if (!root)
    return llvm::createStringError(std::errc::invalid_argument,
                                   "runtime profile root is not a JSON object");

  RuntimeProfile prof;
  prof.sourcePath = jsonPath.str();
  if (auto s = root->getString("project_name"))
    prof.projectName = s->str();
  prof.mpiRank = static_cast<int>(jsonI64(*root, "mpi_rank", 0));
  prof.interruptedBySignal =
      static_cast<int>(jsonI64(*root, "interrupted_by_signal", 0));
  prof.totalProgramWallNs = jsonU64(*root, "total_program_wall_ns");
  prof.totalTrackedLoopWallNs = jsonU64(*root, "total_tracked_loop_wall_ns");
  prof.instrumentedLoops =
      static_cast<int>(jsonI64(*root, "instrumented_loops", 0));
  prof.exercisedLoops = static_cast<int>(jsonI64(*root, "exercised_loops", 0));
  prof.instrumentedProcs =
      static_cast<int>(jsonI64(*root, "instrumented_procs", 0));
  prof.exercisedProcs = static_cast<int>(jsonI64(*root, "exercised_procs", 0));

  if (const auto *procsArr = root->getArray("procedures")) {
    for (const auto &pv : *procsArr) {
      const auto *po = pv.getAsObject();
      if (!po)
        continue;
      RuntimeProcRecord pr;
      pr.procIdx = static_cast<int32_t>(jsonI64(*po, "proc_idx", -1));
      if (auto s = po->getString("sym_name"))
        pr.symName = s->str();
      if (auto s = po->getString("display_name"))
        pr.displayName = s->str();
      if (auto s = po->getString("rel_path"))
        pr.relPath = s->str();
      pr.sourceLine = static_cast<int32_t>(jsonI64(*po, "source_line", 0));
      pr.invocations = jsonU64(*po, "invocations");
      pr.wallNs = jsonU64(*po, "wall_ns");
      pr.selfNs = jsonU64(*po, "self_ns");
      prof.procedures.push_back(std::move(pr));
    }
  }

  if (const auto *loopsArr = root->getArray("loops")) {
    for (const auto &lv : *loopsArr) {
      const auto *lo = lv.getAsObject();
      if (!lo)
        continue;
      RuntimeLoopRecord lr;
      lr.loopIdx = static_cast<int32_t>(jsonI64(*lo, "loop_idx", -1));
      if (auto s = lo->getString("loop_id"))
        lr.loopId = s->str();
      if (auto s = lo->getString("enclosing_func"))
        lr.enclosingFunc = s->str();
      if (auto s = lo->getString("rel_path"))
        lr.relPath = s->str();
      lr.sourceLine = static_cast<int32_t>(jsonI64(*lo, "source_line", 0));
      lr.exercised = lo->getBoolean("exercised").value_or(false);
      lr.invocations = jsonU64(*lo, "invocations");
      lr.totalIters = jsonU64(*lo, "total_iters");
      lr.minTrip = jsonI64(*lo, "min_trip", 0);
      lr.maxTrip = jsonI64(*lo, "max_trip", 0);
      lr.wallNs = jsonU64(*lo, "wall_ns");
      lr.selfNs = lo->get("self_ns") ? jsonU64(*lo, "self_ns") : lr.wallNs;

      if (const auto *cp = lo->getObject("csr_probe")) {
        RuntimeCsrProbe p;
        p.samples = jsonI64(*cp, "samples", 0);
        p.rows = jsonI64(*cp, "rows", 0);
        p.entries = jsonI64(*cp, "entries", 0);
        p.minRow = jsonI64(*cp, "min_row", 0);
        p.maxRow = jsonI64(*cp, "max_row", 0);
        p.diagonal = jsonI64(*cp, "diagonal", 0);
        p.external = jsonI64(*cp, "external", 0);
        p.duplicates = jsonI64(*cp, "duplicates", 0);
        p.unpaired = jsonI64(*cp, "unpaired", 0);
        if (const auto *vArr = cp->getArray("values"))
          for (const auto &vv : *vArr)
            if (const auto *vo = vv.getAsObject())
              p.values.push_back({jsonI64(*vo, "index", -1),
                                  jsonI64(*vo, "samples", 0),
                                  jsonI64(*vo, "sym_diff_e15", 0),
                                  jsonI64(*vo, "anti_diff_e15", 0)});
        lr.csr = std::move(p);
      }

      if (const auto *bArr = lo->getArray("bounds")) {
        for (const auto &bv : *bArr) {
          const auto *bo = bv.getAsObject();
          if (!bo)
            continue;
          RuntimeBoundObs b;
          b.lb = jsonI64(*bo, "lb", 0);
          b.ub = jsonI64(*bo, "ub", 0);
          b.step = jsonI64(*bo, "step", 1);
          b.trip = jsonI64(*bo, "trip", 0);
          b.count = jsonU64(*bo, "count");
          lr.bounds.push_back(b);
        }
      }

      if (const auto *cArr = lo->getArray("call_contexts")) {
        for (const auto &cv : *cArr) {
          const auto *co = cv.getAsObject();
          if (!co)
            continue;
          RuntimeCallCtxObs c;
          c.invocations = jsonU64(*co, "invocations");
          c.wallNs = jsonU64(*co, "wall_ns");
          if (const auto *stArr = co->getArray("stack")) {
            for (const auto &sv : *stArr) {
              if (auto s = sv.getAsString())
                c.stack.push_back(s->str());
            }
          }
          lr.callContexts.push_back(std::move(c));
        }
      }

      if (const auto *aArr = lo->getArray("args")) {
        for (const auto &av : *aArr) {
          const auto *ao = av.getAsObject();
          if (!ao)
            continue;
          RuntimeArgRecord ar;
          ar.slot = static_cast<int32_t>(jsonI64(*ao, "slot", 0));
          if (auto s = ao->getString("local_expr"))
            ar.localExpr = s->str();
          if (auto s = ao->getString("target_name"))
            ar.targetName = s->str();
          if (auto s = ao->getString("target_key"))
            ar.targetKey = s->str();
          ar.isMap = ao->getBoolean("is_map").value_or(false);

          if (const auto *obsArr = ao->getArray("observations")) {
            for (const auto &ov : *obsArr) {
              const auto *oo = ov.getAsObject();
              if (!oo)
                continue;
              RuntimeArgObs ob;
              ob.addrU64 = jsonU64(*oo, "addr_u64");
              if (auto s = oo->getString("addr"))
                ob.addrHex = s->str();
              ob.totalElems = jsonI64(*oo, "total_elems", -1);
              ob.elemBytes =
                  static_cast<int32_t>(jsonI64(*oo, "elem_bytes", 0));
              ob.rank = static_cast<int32_t>(jsonI64(*oo, "rank", 0));
              if (const auto *dArr = oo->getArray("dims")) {
                for (const auto &dv : *dArr) {
                  if (auto di = dv.getAsInteger())
                    ob.dims.push_back(*di);
                }
              }
              ob.count = jsonU64(*oo, "count");
              ob.allocId = jsonU64(*oo, "alloc_id");
              ob.allocBaseU64 = jsonU64(*oo, "alloc_base_u64");
              ob.allocBytes = jsonU64(*oo, "alloc_bytes");
              ob.allocOffset = jsonU64(*oo, "alloc_offset");
              ar.observations.push_back(std::move(ob));
            }
          }

          if (const auto *mp = ao->getObject("map_probe")) {
            ar.mapProbe.valid = true;
            ar.mapProbe.rank = static_cast<int32_t>(jsonI64(*mp, "rank", 0));
            ar.mapProbe.count = jsonI64(*mp, "count", 0);
            ar.mapProbe.minVal = jsonI64(*mp, "min_val", 0);
            ar.mapProbe.maxVal = jsonI64(*mp, "max_val", 0);
            ar.mapProbe.hasNegative =
                mp->getBoolean("has_negative").value_or(false);
            ar.mapProbe.hasZero = mp->getBoolean("has_zero").value_or(false);
            ar.mapProbe.allUnique =
                mp->getBoolean("all_unique").value_or(false);
            ar.mapProbe.isPermutation =
                mp->getBoolean("is_permutation").value_or(false);
          }

          lr.args.push_back(std::move(ar));
        }
      }

      prof.loops.push_back(std::move(lr));
    }
  }

  return prof;
}

RuntimeFusionResult fuseRuntimeProfile(const WholeProgram &wp,
                                       const MeshModel &model,
                                       const RuntimeProfile &profile) {
  RuntimeFusionResult res;
  res.loaded = true;
  res.profilePath = profile.sourcePath;
  res.mpiRank = profile.mpiRank;
  res.interruptedBySignal = profile.interruptedBySignal;
  res.totalProgramWallNs = profile.totalProgramWallNs;
  res.totalTrackedLoopWallNs = profile.totalTrackedLoopWallNs;
  res.loopViews.resize(model.loops.size());
  res.exercisedMask.assign(model.loops.size(), false);

  // Build lookup tables for runtime loops: by loop_id and by (rel_path, line).
  std::unordered_map<std::string, size_t> rtById;
  std::map<std::string, std::vector<size_t>> rtByFile;
  for (size_t i = 0; i < profile.loops.size(); ++i) {
    const auto &rl = profile.loops[i];
    if (!rl.loopId.empty())
      rtById[rl.loopId] = i;
    if (!rl.relPath.empty())
      rtByFile[rl.relPath].push_back(i);
  }

  double totalLoopNsD =
      profile.totalTrackedLoopWallNs > 0
          ? static_cast<double>(profile.totalTrackedLoopWallNs)
          : 0.0;

  // Runtime loop -> index of the static loop that decides its bucket.
  std::map<size_t, size_t> decidingLoop;
  auto severityRank = [](mlir::op2map::LoopClassification c) {
    using C = mlir::op2map::LoopClassification;
    switch (c) {
    case C::non_op2:
      return 4;
    case C::underdefined:
      return 3;
    case C::op2_near_miss:
      return 2;
    case C::op2_conformant:
      return 1;
    default:
      return 0;
    }
  };

  // 1. Match static model.loops to runtime records
  for (size_t i = 0; i < model.loops.size(); ++i) {
    const auto &lp = model.loops[i];
    std::optional<size_t> matchIdx;

    std::string baseId = stripCtxSuffix(lp.loopId);
    if (auto it = rtById.find(lp.loopId); it != rtById.end()) {
      matchIdx = it->second;
    } else if (auto it2 = rtById.find(baseId); it2 != rtById.end()) {
      matchIdx = it2->second;
    } else if (lp.sourceLine > 0) {
      std::string relPath;
      if (auto uIt = wp.funcToUnitIdx.find(lp.enclosingFuncSym);
          uIt != wp.funcToUnitIdx.end() && uIt->second < wp.units.size())
        relPath = wp.units[uIt->second].meta.relPath;
      if (!relPath.empty()) {
        if (auto fIt = rtByFile.find(relPath); fIt != rtByFile.end()) {
          int bestDist = 1; // exact line; ids cover shifted headers
          for (size_t rIdx : fIt->second) {
            int d = std::abs(static_cast<int>(lp.sourceLine) -
                             profile.loops[rIdx].sourceLine);
            if (d < bestDist) {
              bestDist = d;
              matchIdx = rIdx;
            }
          }
        }
      }
    }

    if (!matchIdx)
      continue;

    const auto &rl = profile.loops[*matchIdx];
    res.matchedLoops++;
    if (rl.exercised) {
      auto [dIt, isNew] = decidingLoop.emplace(*matchIdx, i);
      if (!isNew && severityRank(lp.classification) >
                        severityRank(model.loops[dIt->second].classification))
        dIt->second = i;
    }
    RuntimeLoopView view;
    view.profileIndex = *matchIdx;
    view.exercised = rl.exercised;
    view.invocations = rl.invocations;
    view.totalIters = rl.totalIters;
    view.minTrip = rl.minTrip;
    view.maxTrip = rl.maxTrip;
    view.wallTimeMs = static_cast<double>(rl.wallNs) / 1.0e6;
    view.wallTimePct =
        totalLoopNsD > 0.0 ? (100.0 * static_cast<double>(rl.wallNs) / totalLoopNsD)
                           : 0.0;
    view.selfTimeMs = static_cast<double>(rl.selfNs) / 1.0e6;
    view.bounds = rl.bounds;
    view.callContexts = rl.callContexts;
    view.args = rl.args;

    if (view.exercised) {
      res.exercisedLoops++;
      res.exercisedMask[i] = true;
    } else {
      res.unexercisedLoops++;
    }
    res.loopViews[i] = std::move(view);
  }

  // Time-weighted coverage.
  {
    std::map<std::string, RuntimeCoverage::Bucket> buckets;
    uint64_t attributed = 0;
    for (const auto &[rtIdx, staticIdx] : decidingLoop) {
      const auto &lp = model.loops[staticIdx];
      bool arrayStmt =
          lp.loopKind == "whole_array" || lp.loopKind == "array_reduction";
      std::string name =
          mlir::op2map::stringifyLoopClassification(lp.classification).str();
      if (arrayStmt)
        name += " (array statement)";
      auto &b = buckets[name];
      b.name = name;
      b.loops++;
      b.selfNs += profile.loops[rtIdx].selfNs;
      attributed += profile.loops[rtIdx].selfNs;
    }
    for (auto &[_, b] : buckets)
      res.coverage.buckets.push_back(b);
    std::stable_sort(res.coverage.buckets.begin(), res.coverage.buckets.end(),
                     [](const auto &a, const auto &b) {
                       return a.selfNs > b.selfNs;
                     });
    for (const auto &p : profile.procedures) {
      res.coverage.outsideLoopsNs += p.selfNs;
      if (p.invocations > 0)
        res.exercisedProcs.push_back(p.symName);
    }
    attributed += res.coverage.outsideLoopsNs;
    res.coverage.programNs = profile.totalProgramWallNs;
    if (profile.totalProgramWallNs > attributed)
      res.coverage.unattributedNs = profile.totalProgramWallNs - attributed;
  }

  // 2. Runtime Array Pointer & Interval Alias Equivalence Classes!
  struct FlatObs {
    uint64_t addr = 0;
    uint64_t spanBytes = 0; // known size starting at `addr`
    uint64_t allocId = 0;
    uint64_t backingBase = 0;
    uint64_t backingBytes = 0;
    std::string targetKey;
    std::string targetName;
    std::string localExpr;
    std::string enclosingFunc;
    std::vector<int64_t> dims;
    int32_t elemBytes = 0;
    uint64_t hits = 0;
  };
  std::vector<FlatObs> flatObs;

  // Also track multi-instance static arrays (same targetKey at multiple distinct addresses)
  struct MultiInstAgg {
    std::string targetName;
    std::set<uint64_t> addrs;
    std::set<int64_t> entitySizes;
  };
  std::map<std::string, MultiInstAgg> multiInstMap;

  for (const auto &rl : profile.loops) {
    if (!rl.exercised)
      continue;
    for (const auto &ar : rl.args) {
      for (const auto &ob : ar.observations) {
        if (ob.addrU64 == 0)
          continue;
        FlatObs fo;
        fo.addr = ob.addrU64;
        if (ob.totalElems > 0 && ob.elemBytes > 0)
          fo.spanBytes =
              static_cast<uint64_t>(ob.totalElems) * static_cast<uint64_t>(ob.elemBytes);
        fo.allocId = ob.allocId;
        if (ob.allocId != 0 && ob.allocBytes > 0) {
          fo.backingBase = ob.allocBaseU64;
          fo.backingBytes = ob.allocBytes;
        } else {
          fo.backingBase = fo.addr;
          fo.backingBytes = fo.spanBytes;
        }
        fo.targetKey = ar.targetKey;
        fo.targetName = ar.targetName;
        fo.localExpr = ar.localExpr;
        fo.enclosingFunc = rl.enclosingFunc;
        fo.dims = ob.dims;
        fo.elemBytes = ob.elemBytes;
        fo.hits = ob.count;
        flatObs.push_back(std::move(fo));

        if (!ar.targetKey.empty()) {
          auto &mi = multiInstMap[ar.targetKey];
          if (mi.targetName.empty())
            mi.targetName = ar.targetName;
          mi.addrs.insert(ob.addrU64);
          if (!ob.dims.empty() && ob.dims.back() > 0)
            mi.entitySizes.insert(ob.dims.back());
        }
      }
    }
  }

  // Sort by (backingBase asc, backingBytes desc) so enclosing buffers precede sub-slices
  std::sort(flatObs.begin(), flatObs.end(),
            [](const FlatObs &a, const FlatObs &b) {
              if (a.backingBase != b.backingBase)
                return a.backingBase < b.backingBase;
              if (a.backingBytes != b.backingBytes)
                return a.backingBytes > b.backingBytes;
              return a.addr < b.addr;
            });

  if (!flatObs.empty()) {
    DisjointSet dsu(flatObs.size());

    // Union exact addresses & matching allocIds first
    std::unordered_map<uint64_t, size_t> firstByAddr;
    std::unordered_map<uint64_t, size_t> firstByAlloc;
    for (size_t i = 0; i < flatObs.size(); ++i) {
      auto [itA, insA] = firstByAddr.emplace(flatObs[i].addr, i);
      if (!insA)
        dsu.unite(itA->second, i);
      if (flatObs[i].allocId != 0) {
        auto [itM, insM] = firstByAlloc.emplace(flatObs[i].allocId, i);
        if (!insM)
          dsu.unite(itM->second, i);
      }
    }

    // Sweep line for interval containment: addr_j inside [backingBase_i, backingBase_i + backingBytes_i)
    size_t activeIdx = 0;
    uint64_t activeEnd = flatObs[0].backingBase + flatObs[0].backingBytes;
    for (size_t i = 1; i < flatObs.size(); ++i) {
      uint64_t curAddr = flatObs[i].addr;
      uint64_t curBase = flatObs[i].backingBase;
      uint64_t curEnd = curBase + flatObs[i].backingBytes;
      if (activeEnd > flatObs[activeIdx].backingBase && curAddr < activeEnd) {
        dsu.unite(activeIdx, i);
        if (curEnd > activeEnd)
          activeEnd = curEnd;
      } else if (curEnd >= activeEnd) {
        activeIdx = i;
        activeEnd = curEnd;
      }
    }

    std::map<size_t, std::vector<size_t>> clusters;
    for (size_t i = 0; i < flatObs.size(); ++i)
      clusters[dsu.find(i)].push_back(i);

    res.totalDistinctBuffers = clusters.size();

    size_t groupSeq = 0;
    for (const auto &[rootIdx, idxs] : clusters) {
      uint64_t minBase = UINT64_MAX;
      uint64_t maxEnd = 0;
      for (size_t idx : idxs) {
        minBase = std::min(minBase, flatObs[idx].backingBase);
        uint64_t e = flatObs[idx].backingBase + flatObs[idx].backingBytes;
        if (e > maxEnd)
          maxEnd = e;
      }

      // Deduplicate members by (targetKey, localExpr, enclosingFunc, offsetBytes)
      std::map<std::string, RuntimeAliasMember> memMap;
      bool hasSlice = false;
      std::set<int64_t> offsetZeroEntitySizes;
      for (size_t idx : idxs) {
        const auto &fo = flatObs[idx];
        uint64_t off = (fo.addr >= minBase) ? (fo.addr - minBase) : 0;
        if (off > 0)
          hasSlice = true;
        std::string mk = fo.targetKey + "|" + fo.localExpr + "|" +
                         fo.enclosingFunc + "|" + std::to_string(off);
        auto &m = memMap[mk];
        if (m.hits == 0) {
          m.targetKey = fo.targetKey;
          m.targetName = fo.targetName;
          m.localExpr = fo.localExpr;
          m.enclosingFunc = fo.enclosingFunc;
          m.offsetBytes = off;
          m.relation = off == 0 ? "exact_alias" : "slice_alias";
          m.observedDims = fo.dims;
          m.elemBytes = fo.elemBytes;
        }
        m.hits += fo.hits;
        if (off == 0 && !fo.dims.empty() && fo.dims.back() > 4)
          offsetZeroEntitySizes.insert(fo.dims.back());
      }

      // Check distinct logical symbols in this buffer group
      std::set<std::string> distinctTargets;
      for (const auto &[_, m] : memMap)
        distinctTargets.insert(m.enclosingFunc + "::" + m.localExpr);

      bool isScratch = offsetZeroEntitySizes.size() > 1;
      if (distinctTargets.size() >= 2 || hasSlice || isScratch) {
        RuntimeAliasGroup grp;
        grp.groupId = "rt_alias_" + std::to_string(++groupSeq);
        grp.backingBaseU64 = minBase;
        grp.backingBytes = (maxEnd > minBase) ? (maxEnd - minBase) : 0;
        grp.isMultiShapeScratch = isScratch;
        for (auto &[_, m] : memMap)
          grp.members.push_back(std::move(m));
        std::sort(grp.members.begin(), grp.members.end(),
                  [](const RuntimeAliasMember &a, const RuntimeAliasMember &b) {
                    if (a.offsetBytes != b.offsetBytes)
                      return a.offsetBytes < b.offsetBytes;
                    return a.hits > b.hits;
                  });
        res.aliasGroups.push_back(std::move(grp));
      }
    }
  }

  for (const auto &[tk, agg] : multiInstMap) {
    if (agg.addrs.size() >= 2) {
      RuntimeMultiInstanceArray mi;
      mi.targetKey = tk;
      mi.targetName = agg.targetName;
      mi.distinctAddresses = agg.addrs.size();
      mi.distinctEntitySizes.assign(agg.entitySizes.begin(),
                                    agg.entitySizes.end());
      res.multiInstanceArrays.push_back(std::move(mi));
    }
  }

  // 3. Runtime Set Size Equivalence Clustering!
  struct SetEqAgg {
    std::vector<int64_t> sizes;
    std::set<std::string> setSyms;
    std::set<std::string> extentLabels;
    std::set<std::string> loopIds;
    std::set<std::string> arrayNames;
  };
  std::map<std::string, SetEqAgg> eqMap;

  // Map observed runtime size -> matching set symbols (for map codomain verification)
  std::map<int64_t, std::set<std::string>> sizeToSetSyms;

  for (size_t i = 0; i < model.loops.size(); ++i) {
    if (!res.loopViews[i] || !res.loopViews[i]->exercised)
      continue;
    const auto &view = *res.loopViews[i];
    std::set<int64_t> tripSet;
    for (const auto &b : view.bounds) {
      if (b.trip > 4)
        tripSet.insert(b.trip);
    }
    if (tripSet.empty())
      continue;
    std::vector<int64_t> sizes(tripSet.begin(), tripSet.end());
    std::string skey = formatSizeKey(sizes);
    auto &agg = eqMap[skey];
    if (agg.sizes.empty())
      agg.sizes = sizes;
    agg.loopIds.insert(model.loops[i].loopId);

    std::string setSym =
        i < model.loopIterationSetSym.size() ? model.loopIterationSetSym[i] : "";
    if (!setSym.empty()) {
      agg.setSyms.insert(setSym);
      for (int64_t sz : sizes)
        sizeToSetSyms[sz].insert(setSym);
    }
    if (!model.loops[i].inferredExtentName.empty())
      agg.extentLabels.insert(model.loops[i].inferredExtentName);
    else if (!model.loops[i].boundExprStr.empty())
      agg.extentLabels.insert(model.loops[i].boundExprStr);
  }

  // Also add observed array entity extents (last Fortran dimension > 4)
  std::map<std::string, std::set<int64_t>> arrayEntitySizes;
  for (const auto &rl : profile.loops) {
    if (!rl.exercised)
      continue;
    for (const auto &ar : rl.args) {
      for (const auto &ob : ar.observations) {
        if (!ob.dims.empty() && ob.dims.back() > 4) {
          std::string label =
              !ar.targetName.empty() ? ar.targetName : ar.localExpr;
          arrayEntitySizes[label].insert(ob.dims.back());
        }
      }
    }
  }
  for (const auto &[arrName, szSet] : arrayEntitySizes) {
    std::vector<int64_t> sizes(szSet.begin(), szSet.end());
    std::string skey = formatSizeKey(sizes);
    auto it = eqMap.find(skey);
    if (it != eqMap.end()) {
      it->second.arrayNames.insert(arrName);
    } else {
      auto &agg = eqMap[skey];
      agg.sizes = sizes;
      agg.arrayNames.insert(arrName);
    }
  }

  size_t eqSeq = 0;
  for (const auto &[_, agg] : eqMap) {
    RuntimeSetEquivalence eq;
    eq.groupId = "rt_set_eq_" + std::to_string(++eqSeq);
    eq.observedSizes = agg.sizes;
    eq.setSyms.assign(agg.setSyms.begin(), agg.setSyms.end());
    eq.extentLabels.assign(agg.extentLabels.begin(), agg.extentLabels.end());
    eq.loopIds.assign(agg.loopIds.begin(), agg.loopIds.end());
    eq.arrayNames.assign(agg.arrayNames.begin(), agg.arrayNames.end());
    res.setEquivalences.push_back(std::move(eq));
  }
  std::sort(res.setEquivalences.begin(), res.setEquivalences.end(),
            [](const RuntimeSetEquivalence &a, const RuntimeSetEquivalence &b) {
              int64_t am = a.observedSizes.empty() ? 0 : a.observedSizes.back();
              int64_t bm = b.observedSizes.empty() ? 0 : b.observedSizes.back();
              return am > bm;
            });

  // 4. Empirical Map Value Probes!
  std::set<std::string> seenMapProbes;
  for (const auto &rl : profile.loops) {
    if (!rl.exercised)
      continue;
    for (const auto &ar : rl.args) {
      if (!ar.mapProbe.valid)
        continue;
      std::string dedup =
          (!ar.targetKey.empty() ? ar.targetKey : ar.localExpr) + "|" + rl.loopId;
      if (!seenMapProbes.insert(dedup).second)
        continue;
      RuntimeMapObservation obs;
      obs.targetKey = ar.targetKey;
      obs.targetName = !ar.targetName.empty() ? ar.targetName : ar.localExpr;
      obs.loopId = rl.loopId;
      obs.probe = ar.mapProbe;
      if (auto sIt = sizeToSetSyms.find(ar.mapProbe.maxVal);
          sIt != sizeToSetSyms.end()) {
        obs.matchingTargetSets.assign(sIt->second.begin(), sIt->second.end());
      }
      res.mapObservations.push_back(std::move(obs));
    }
  }

  return res;
}

} // namespace fua

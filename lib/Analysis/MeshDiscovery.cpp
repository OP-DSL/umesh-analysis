//===- MeshDiscovery.cpp - Global set, halo subset, map & dat unification -===//

#include "FUA/Analysis/MeshDiscovery.h"

#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <unordered_set>

namespace fua {

namespace {

std::string sanitizeSym(llvm::StringRef raw) {
  std::string out;
  out.reserve(raw.size());
  for (char c : raw) {
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '_')
      out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    else
      out.push_back('_');
  }
  while (!out.empty() && out.front() == '_')
    out.erase(out.begin());
  if (out.empty() || std::isdigit(static_cast<unsigned char>(out.front())))
    out = "s_" + out;
  return out;
}

std::string extractLeafName(llvm::StringRef s) {
  auto p = s.rfind('%');
  if (p != llvm::StringRef::npos && p + 1 < s.size())
    return s.drop_front(p + 1).lower();
  auto col = s.rfind("::");
  if (col != llvm::StringRef::npos && col + 2 < s.size())
    return s.drop_front(col + 2).lower();
  return s.lower();
}

std::string typeToString(mlir::Type ty) {
  if (!ty)
    return "unknown";
  std::string s;
  llvm::raw_string_ostream os(s);
  ty.print(os);
  return s;
}

// Check if an extent expression represents a shared max-capacity buffer (e.g. nsz = MAX(nel2, nnd2)).
std::unordered_set<std::string> detectMaxCapacityExtents(const WholeProgram &wp) {
  std::unordered_set<std::string> maxExtents;
  for (const auto &[sym, inv] : wp.funcBySymbol) {
    mlir::func::FuncOp fn = inv->funcOp;
    walkOpsIterative<hlfir::AssignOp>(fn.getOperation(), [&](hlfir::AssignOp asgn) {
      if (auto mx = asgn.getRhs().getDefiningOp<mlir::arith::MaxSIOp>()) {
        if (auto des = asgn.getLhs().getDefiningOp<hlfir::DesignateOp>()) {
          if (des.getComponent().has_value())
            maxExtents.insert(des.getComponent()->getValue().lower());
        } else if (const auto *v = inv->lookupVar(asgn.getLhs())) {
          maxExtents.insert(llvm::StringRef(v->shortName).lower());
        }
      }
    });
  }
  return maxExtents;
}

std::string inferSubsetKind(const std::string &subLeaf,
                            const std::string &supLeaf) {
  if (subLeaf == supLeaf)
    return "";
  if (subLeaf.size() + 1 == supLeaf.size() &&
      supLeaf.rfind(subLeaf, 0) == 0 && std::isdigit(static_cast<unsigned char>(supLeaf.back())))
    return "owned";
  if (!subLeaf.empty() && subLeaf.back() == '1')
    return "halo1";
  if (!subLeaf.empty() && subLeaf.back() == '2')
    return "halo2";
  if ((subLeaf == "ncp" && supLeaf == "mcp") ||
      (subLeaf == "nmx" && supLeaf == "mmx"))
    return "active_subset";
  return "subset";
}

// Extract the primary scalar extent leaf from a declared shape expression,
// handling ScalarVar (`n_cells`), Affine (`n_cells + 1`), and Flang's
// shape_shift span (`n_cells - (-n_bnd_cells) + 1` -> prefers `n_cells`).
std::string extractExtentScalarLeaf(const ExprPtr &expr) {
  if (!expr)
    return "";
  if (expr->kind == ExprKind::ScalarVar)
    return extractLeafName(expr->name);
  if (expr->kind == ExprKind::Affine && expr->affineBase)
    return extractExtentScalarLeaf(expr->affineBase);
  if (expr->kind == ExprKind::Binary) {
    std::vector<std::string> leaves;
    std::function<void(const ExprPtr &, int)> collect = [&](const ExprPtr &e,
                                                            int depth) {
      if (!e || depth > 24)
        return;
      if (e->kind == ExprKind::ScalarVar) {
        std::string lf = extractLeafName(e->name);
        if (!lf.empty())
          leaves.push_back(lf);
      } else if (e->kind == ExprKind::Affine) {
        collect(e->affineBase, depth + 1);
      } else if (e->kind == ExprKind::Binary) {
        collect(e->lhs, depth + 1);
        collect(e->rhs, depth + 1);
      }
    };
    collect(expr, 0);
    if (leaves.empty())
      return "";
    // Prefer primary entity count over boundary/ghost/halo offset terms!
    for (const auto &lf : leaves) {
      if (lf.find("bnd") == std::string::npos &&
          lf.find("ghost") == std::string::npos &&
          lf.find("halo") == std::string::npos)
        return lf;
    }
    return leaves.front();
  }
  return "";
}

// Extract base entity noun from a range-array leaf name:
// e.g. `l_cell_grid%n_regions` -> `cell`, `l_face_...` -> `face`, `last_elem_...` -> `elem`.
std::string extractRangeEntityStem(llvm::StringRef rangeLeaf) {
  std::string s = rangeLeaf.lower();
  for (const char *pfx : {"l_", "f_", "last_", "first_", "end_", "start_", "hi_", "lo_"}) {
    if (llvm::StringRef(s).starts_with(pfx)) {
      s = s.substr(std::strlen(pfx));
      break;
    }
  }
  auto us = s.find('_');
  if (us != std::string::npos && us >= 3)
    s = s.substr(0, us);
  // Strip trailing plural 's' for uniform stem matching
  if (s.size() > 3 && s.back() == 's')
    s.pop_back();
  return s;
}

// Check if a leaf extent name looks like a real mesh set size vs a small loop/config count.
bool isLikelyNonMeshExtent(const std::string &leaf) {
  return leaf.empty() || leaf == "implicit" || leaf == "1" || leaf == "2" ||
         leaf == "3" || leaf == "4" || leaf == "nstep" || leaf == "nproc" ||
         leaf == "ntimer" || leaf == "nshape" || leaf == "npatch" ||
         leaf == "nflag" || leaf == "len";
}

} // namespace

MeshModel runMeshDiscovery(const WholeProgram &wp,
                           const WholeProgramAnalysisResult &wpRes,
                           const DomainHints &hints) {
  MeshModel model;
  model.projectName = wp.manifest.projectName;
  model.loops = wpRes.loops;

  auto maxCapExtents = detectMaxCapacityExtents(wp);

  // Step 1: Collect all candidate extents (keyed by normalized leaf extent name when field-based,
  // e.g. `sizes%nel2` -> leaf `nel2`, unifying `runtime%sizes%nel2` and `sizes%nel2` across TUs!).
  struct ExtentEvidence {
    std::string leaf;
    std::string displayExpr;
    std::string canonicalKey;
    int allocCount = 0;
    int loopCount = 0;
    bool isDynamic = false;
    bool isMaxCap = false;
    std::set<std::string> backedByAllocLeaf; // active extent seen on arrays allocated with allocLeaf
  };
  std::map<std::string, ExtentEvidence> extents;

  auto touchExtent = [&](const std::string &key, const std::string &disp) -> ExtentEvidence & {
    std::string leaf = extractLeafName(disp.empty() ? key : disp);
    auto &ev = extents[leaf];
    if (ev.leaf.empty()) {
      ev.leaf = leaf;
      ev.canonicalKey = key;
      ev.displayExpr = disp.empty() ? leaf : disp;
      ev.isMaxCap = maxCapExtents.count(leaf) > 0;
    } else if (ev.displayExpr.find('%') == std::string::npos &&
               disp.find('%') != std::string::npos) {
      ev.displayExpr = disp;
    }
    return ev;
  };

  // Seed user hints first.
  std::unordered_map<std::string, std::string> hintAliasToSet;
  std::unordered_map<std::string, bool> hintSetDynamic;
  for (const auto &sh : hints.sets) {
    hintSetDynamic[sh.canonicalName] = sh.isDynamic;
    for (const auto &al : sh.extentAliases) {
      hintAliasToSet[al] = sh.canonicalName;
      auto &ev = touchExtent("hint:" + al, al);
      ev.isDynamic = ev.isDynamic || sh.isDynamic;
    }
  }

  // Gather evidence from StorageObjects (allocations + observed kernel call bindings!).
  std::unordered_map<std::string, std::string> storageAllocLeaf;
  for (const auto &[sid, obj] : wpRes.storage.objects) {
    std::string allocLeaf;
    if (!obj.allocatedExtents.empty()) {
      const auto &entityExt = obj.allocatedExtents.back();
      if (entityExt && entityExt->kind == ExprKind::ScalarVar) {
        auto &ev = touchExtent(entityExt->canonicalKey, entityExt->name);
        ev.allocCount++;
        if (obj.isDynamic)
          ev.isDynamic = true;
        allocLeaf = ev.leaf;
        storageAllocLeaf[sid] = allocLeaf;
      }
    }

    // Also inspect observed bindings: if non-maxCap storage allocated with `nel2` is bound
    // at call sites to `nel` or `nel1`, record subset relationship `nel ⊆ nel2`!
    bool isMaxCapStorage = !allocLeaf.empty() && maxCapExtents.count(allocLeaf);
    for (const auto &ob : obj.observedBindings) {
      if (ob.activeExtentName.empty())
        continue;
      auto &aev = touchExtent(ob.activeExtentKey, ob.activeExtentName);
      if (!allocLeaf.empty() && !isMaxCapStorage && allocLeaf != aev.leaf) {
        aev.backedByAllocLeaf.insert(allocLeaf);
      }
    }
  }

  // Gather evidence from loops.
  for (const auto &lp : model.loops) {
    if (!lp.inferredExtentName.empty()) {
      auto &ev = touchExtent(lp.inferredExtentKey, lp.inferredExtentName);
      ev.loopCount++;
    }
    // Also record subset evidence when a loop over `inferredExtentName` directly accesses
    // a non-maxCap storage allocated with `allocLeaf`!
    if (!lp.inferredExtentName.empty()) {
      std::string loopLeaf = extractLeafName(lp.inferredExtentName);
      for (const auto &acc : lp.accesses) {
        if (acc.targetKind != "dat" || acc.indirectionDepth != 0)
          continue;
        auto aIt = storageAllocLeaf.find(acc.targetKey);
        if (aIt != storageAllocLeaf.end() && !aIt->second.empty() &&
            !maxCapExtents.count(aIt->second) && aIt->second != loopLeaf) {
          extents[loopLeaf].backedByAllocLeaf.insert(aIt->second);
        }
      }
    }
  }

  // Step 2: Determine parent/subset hierarchy among extents!
  // An extent `sub` is a subset of `sup` if:
  //   (a) explicit hint says `sub <= sup`, OR
  //   (b) `sub` is uniquely (or predominantly) backed by non-maxCap storages allocated with `sup`
  //       (and `sup` has allocations >= `sub`'s allocations, avoiding circularity)!
  std::unordered_map<std::string, std::string> subsetToParentLeaf;
  std::unordered_map<std::string, std::string> subsetKindMap;

  for (const auto &rel : hints.subsets) {
    subsetToParentLeaf[rel.subsetExtent] = rel.supersetExtent;
    subsetKindMap[rel.subsetExtent] = rel.subsetKind;
  }

  // Count how many distinct non-maxCap storages link (subLeaf -> allocLeaf).
  std::map<std::string, std::map<std::string, int>> subSupVotes;
  for (const auto &[sid, obj] : wpRes.storage.objects) {
    auto aIt = storageAllocLeaf.find(sid);
    if (aIt == storageAllocLeaf.end() || maxCapExtents.count(aIt->second))
      continue;
    const std::string &allocLeaf = aIt->second;
    std::set<std::string> seenActiveForThisObj;
    for (const auto &ob : obj.observedBindings) {
      std::string al = extractLeafName(ob.activeExtentName);
      if (!al.empty() && al != allocLeaf && !isLikelyNonMeshExtent(al))
        seenActiveForThisObj.insert(al);
    }
    for (const auto &al : seenActiveForThisObj)
      subSupVotes[al][allocLeaf]++;
  }

  // Also vote from direct loop accesses on non-maxCap storages.
  for (const auto &lp : model.loops) {
    if (lp.inferredExtentName.empty())
      continue;
    std::string loopLeaf = extractLeafName(lp.inferredExtentName);
    if (isLikelyNonMeshExtent(loopLeaf))
      continue;
    for (const auto &acc : lp.accesses) {
      if (acc.targetKind != "dat" || acc.indirectionDepth != 0)
        continue;
      auto aIt = storageAllocLeaf.find(acc.targetKey);
      if (aIt != storageAllocLeaf.end() && !maxCapExtents.count(aIt->second) &&
          aIt->second != loopLeaf) {
        subSupVotes[loopLeaf][aIt->second]++;
      }
    }
  }

  for (const auto &[subLeaf, votes] : subSupVotes) {
    if (subsetToParentLeaf.count(subLeaf))
      continue;
    // Skip if subLeaf itself has many direct allocations (it's a root set, not a subset!)
    if (extents.count(subLeaf) && extents[subLeaf].allocCount >= 3)
      continue;
    std::string bestSup;
    int bestCount = 0;
    int totalCount = 0;
    for (const auto &[sup, cnt] : votes) {
      totalCount += cnt;
      if (cnt > bestCount) {
        bestCount = cnt;
        bestSup = sup;
      }
    }
    // Require clear majority (>65% of votes) so polymorphic scratch params like `nsize`
    // (called on BOTH nel and ncp!) don't wrongly collapse nel and ncp together!
    if (!bestSup.empty() && bestCount >= 2 && bestCount * 100 >= totalCount * 65) {
      // Avoid cycles
      if (subsetToParentLeaf.find(bestSup) == subsetToParentLeaf.end() ||
          subsetToParentLeaf[bestSup] != subLeaf) {
        subsetToParentLeaf[subLeaf] = bestSup;
        subsetKindMap[subLeaf] = inferSubsetKind(subLeaf, bestSup);
      }
    }
  }

  // Link range-array slice subsets (e.g. `l_cell_n_regions` / `l_face_n_regions`)
  // to their matching root mesh entity set (`n_cells` / `n_faces` / `n_nodes` / `n_edges` / `n_elems`)!
  for (const auto &[subLeaf, ev] : extents) {
    if (subsetToParentLeaf.count(subLeaf))
      continue;
    if (!llvm::StringRef(ev.canonicalKey).starts_with("range:"))
      continue;
    std::string stem = extractRangeEntityStem(subLeaf);
    if (stem.size() < 3)
      continue;
    std::string bestParent;
    int bestScore = 0;
    for (const auto &[candLeaf, cev] : extents) {
      if (candLeaf == subLeaf ||
          llvm::StringRef(cev.canonicalKey).starts_with("range:"))
        continue;
      if (cev.isMaxCap || isLikelyNonMeshExtent(candLeaf))
        continue;
      // Match `n_<stem>s`, `n_<stem>`, `n<stem>s`, `n<stem>` (avoiding `n_bnd_cells` if `n_cells` exists)
      bool matches = (candLeaf == "n_" + stem + "s" ||
                      candLeaf == "n_" + stem ||
                      candLeaf == "n" + stem + "s" ||
                      candLeaf == "n" + stem);
      if (!matches)
        continue;
      int score = 10 + cev.allocCount * 3 + cev.loopCount;
      if (candLeaf.find("bnd") == std::string::npos)
        score += 100;
      if (score > bestScore) {
        bestScore = score;
        bestParent = candLeaf;
      }
    }
    if (!bestParent.empty()) {
      subsetToParentLeaf[subLeaf] = bestParent;
      subsetKindMap[subLeaf] = "region_slice";
    }
  }

  // Helper: find root family extent leaf (following subsetToParentLeaf).
  auto rootLeafOf = [&](std::string leaf) -> std::string {
    int guard = 0;
    while (guard++ < 8) {
      auto it = subsetToParentLeaf.find(leaf);
      if (it == subsetToParentLeaf.end() || it->second == leaf)
        break;
      leaf = it->second;
    }
    return leaf;
  };

  // Propagate `isDynamic` between root family and its active subsets (e.g. mcp <-> ncp, mmx <-> nmx).
  for (const auto &[subLeaf, supLeaf] : subsetToParentLeaf) {
    std::string root = rootLeafOf(supLeaf);
    if (extents[root].isDynamic || extents[subLeaf].isDynamic) {
      extents[root].isDynamic = true;
      extents[subLeaf].isDynamic = true;
    }
  }

  // Step 3: Materialize DiscoveredSets!
  auto getSetSymForLeaf = [&](const std::string &leaf) -> std::string {
    if (auto it = hintAliasToSet.find(leaf); it != hintAliasToSet.end())
      return "set_" + sanitizeSym(it->second);
    return "set_" + sanitizeSym(leaf);
  };

  // Emit root sets first, then subset sets.
  auto emitSetForLeaf = [&](const std::string &leaf) {
    if (isLikelyNonMeshExtent(leaf))
      return;
    auto evIt = extents.find(leaf);
    if (evIt == extents.end())
      return;
    const auto &ev = evIt->second;
    if (ev.isMaxCap)
      return; // Scratch capacity MAX(nel2, nnd2) is NOT a mesh set!
    if (ev.allocCount == 0 && ev.loopCount == 0 && !subsetToParentLeaf.count(leaf) &&
        !hintAliasToSet.count(leaf))
      return;

    std::string sym = getSetSymForLeaf(leaf);
    if (model.setBySym.count(sym)) {
      model.extentKeyToSetSym[ev.canonicalKey] = sym;
      model.extentKeyToSetSym[leaf] = sym;
      return;
    }

    DiscoveredSet ds;
    ds.symName = sym;
    ds.displayName = hintAliasToSet.count(leaf) ? hintAliasToSet[leaf] : leaf;
    ds.extentKey = ev.canonicalKey;
    ds.extentExpr = ev.displayExpr;
    ds.isDynamic = ev.isDynamic;
    if (auto pIt = subsetToParentLeaf.find(leaf); pIt != subsetToParentLeaf.end()) {
      std::string parentSym = getSetSymForLeaf(pIt->second);
      if (parentSym != sym) {
        ds.parentSetSym = parentSym;
        ds.subsetKind = subsetKindMap.count(leaf) ? subsetKindMap[leaf] : "subset";
      }
    }
    if (ev.allocCount > 0 && ev.loopCount > 0) {
      ds.confidence = "high";
      ds.inferredFrom = "alloc+loop";
    } else if (ev.allocCount > 0) {
      ds.confidence = "high";
      ds.inferredFrom = "allocation";
    } else if (!ds.parentSetSym.empty()) {
      ds.confidence = "high";
      ds.inferredFrom = "subset_binding";
    } else {
      ds.confidence = "medium";
      ds.inferredFrom = "loop_bound";
    }

    size_t idx = model.sets.size();
    model.sets.push_back(std::move(ds));
    model.setBySym[sym] = idx;
    model.extentKeyToSetSym[ev.canonicalKey] = sym;
    model.extentKeyToSetSym[leaf] = sym;
  };

  for (const auto &[leaf, ev] : extents) {
    if (!subsetToParentLeaf.count(leaf))
      emitSetForLeaf(leaf);
  }
  for (const auto &[leaf, ev] : extents) {
    if (subsetToParentLeaf.count(leaf))
      emitSetForLeaf(leaf);
  }

  // Helper: map any extent leaf -> its root family set symbol (for dat ownership & scratch conflict checks).
  auto resolveRootSetSym = [&](const std::string &leaf) -> std::string {
    std::string root = rootLeafOf(leaf);
    if (auto it = model.extentKeyToSetSym.find(root);
        it != model.extentKeyToSetSym.end())
      return it->second;
    if (auto it = model.extentKeyToSetSym.find(leaf);
        it != model.extentKeyToSetSym.end())
      return it->second;
    return "";
  };

  auto resolveExactSetSym = [&](const std::string &extentKey,
                                const std::string &extentName) -> std::string {
    if (auto it = model.extentKeyToSetSym.find(extentKey);
        it != model.extentKeyToSetSym.end())
      return it->second;
    std::string leaf = extractLeafName(extentName);
    if (auto it = model.extentKeyToSetSym.find(leaf);
        it != model.extentKeyToSetSym.end())
      return it->second;
    return "";
  };

  // Step 4: Discover Dats & detect scratch-buffer cross-set / cross-rank conflicts!
  std::unordered_set<std::string> usedDatSyms;
  auto makeUniqueDatSym = [&](const std::string &base) {
    std::string cand = "dat_" + sanitizeSym(base);
    if (usedDatSyms.insert(cand).second)
      return cand;
    for (int k = 2;; ++k) {
      std::string next = cand + "_" + std::to_string(k);
      if (usedDatSyms.insert(next).second)
        return next;
    }
  };

  for (const auto &[sid, obj] : wpRes.storage.objects) {
    std::string allocLeaf;
    if (!obj.allocatedExtents.empty() && obj.allocatedExtents.back() &&
        obj.allocatedExtents.back()->kind == ExprKind::ScalarVar) {
      allocLeaf = extractLeafName(obj.allocatedExtents.back()->name);
    }

    // Collect all distinct root set families this storage is bound to!
    std::set<std::string> touchedRootSets;
    std::set<int> observedRanks;
    std::string primarySetSym;

    if (!allocLeaf.empty() && !maxCapExtents.count(allocLeaf)) {
      primarySetSym = resolveRootSetSym(allocLeaf);
      if (!primarySetSym.empty())
        touchedRootSets.insert(primarySetSym);
    }
    for (const auto &ob : obj.observedBindings) {
      std::string al = extractLeafName(ob.activeExtentName);
      std::string rs = resolveRootSetSym(al);
      if (!rs.empty()) {
        touchedRootSets.insert(rs);
        if (primarySetSym.empty())
          primarySetSym = rs;
      }
      if (!ob.activeShape.empty())
        observedRanks.insert(static_cast<int>(ob.activeShape.size()));
    }

    // Also infer set from direct accesses in loops if still empty.
    if (primarySetSym.empty()) {
      for (const auto &lp : model.loops) {
        std::string lpRoot =
            resolveRootSetSym(extractLeafName(lp.inferredExtentName));
        if (lpRoot.empty())
          continue;
        for (const auto &acc : lp.accesses) {
          if (acc.targetKey == sid && acc.indirectionDepth == 0) {
            touchedRootSets.insert(lpRoot);
            if (primarySetSym.empty())
              primarySetSym = lpRoot;
          }
        }
      }
    }

    if (primarySetSym.empty())
      continue;

    DiscoveredDat dat;
    dat.symName = makeUniqueDatSym(obj.displayName);
    dat.displayName = obj.displayName;
    dat.storageId = sid;
    dat.setSym = primarySetSym;
    dat.elementType = obj.elementType;
    dat.elementTypeStr = typeToString(obj.elementType);
    dat.storageKind = obj.storageKind;
    dat.aliasGroup = obj.aliasGroup;
    dat.isDynamic = obj.isDynamic;
    dat.handleAliases = obj.handleAliases;

    // Determine per-entity shape from allocatedExtents (all dims except the last entity dim).
    if (obj.allocatedExtents.size() >= 2) {
      for (size_t d = 0; d + 1 < obj.allocatedExtents.size(); ++d) {
        if (obj.allocatedExtents[d] &&
            obj.allocatedExtents[d]->kind == ExprKind::ConstInt)
          dat.perEntityShape.push_back(obj.allocatedExtents[d]->constVal);
        else
          dat.perEntityShape.push_back(-1);
      }
    } else {
      dat.perEntityShape.push_back(1);
    }

    // Scratch cross-set & cross-rank conflict detection!
    if (touchedRootSets.size() > 1) {
      dat.scratchConflict = true;
      dat.scratchSets.assign(touchedRootSets.begin(), touchedRootSets.end());
      std::string setList;
      for (const auto &s : dat.scratchSets) {
        if (!setList.empty())
          setList += ", ";
        setList += s;
      }
      dat.issues.push_back(
          {diag::E_SCRATCH_SET_ALIAS_CONFLICT, DiagnosticSeverity::Warning,
           "Storage '" + dat.displayName +
               "' is reused across incompatible mesh sets: " + setList,
           "storage"});
    }
    if (observedRanks.size() > 1) {
      dat.issues.push_back(
          {diag::E_SCRATCH_RANK_REINTERPRET, DiagnosticSeverity::Warning,
           "Storage '" + dat.displayName +
               "' is reinterpreted across multiple ranks (e.g. 1D and 2D)",
           "storage"});
    }

    size_t dIdx = model.dats.size();
    model.dats.push_back(std::move(dat));
    model.datByStorageId[sid] = dIdx;
    if (auto sIt = model.setBySym.find(primarySetSym); sIt != model.setBySym.end())
      model.sets[sIt->second].datCount++;
  }

  // Step 4b: Also infer Dats for wrapper-allocated derived-type components
  // (e.g., `component:_QMgrid_modTgrid_type%sx`, `component:_QMfield_modTfield_type%density`)
  // and globals that were allocated inside helper wrappers rather than direct `allocate(...)`.
  {
    struct InferredDatAgg {
      std::string displayName;
      mlir::Type elemType;
      std::vector<int64_t> perEntityShape;
      std::map<std::string, int> setVotes;
    };
    std::map<std::string, InferredDatAgg> inferredDats;

    for (const auto &lp : model.loops) {
      std::string lpRoot =
          resolveRootSetSym(extractLeafName(lp.inferredExtentName));
      bool isRegionOrCSR = false;
      for (const auto &iss : lp.issues) {
        if (iss.code == diag::E_VARIABLE_ARITY_CSR)
          isRegionOrCSR = true;
      }
      if (lpRoot.find("region") != std::string::npos)
        isRegionOrCSR = true;

      for (const auto &acc : lp.accesses) {
        if (acc.targetKind != "dat" || model.datByStorageId.count(acc.targetKey))
          continue;
        bool isCanonicalComp =
            llvm::StringRef(acc.targetKey).starts_with("component:") ||
            llvm::StringRef(acc.targetKey).starts_with("global:");
        if (!isCanonicalComp)
          continue;

        auto &agg = inferredDats[acc.targetKey];
        if (agg.displayName.empty()) {
          agg.displayName = acc.targetName;
          agg.elemType = acc.elementType;
          agg.perEntityShape = acc.perEntityShape;
        }
        if (!acc.targetDeclaredExtents.empty()) {
          std::string declLeaf =
              extractExtentScalarLeaf(acc.targetDeclaredExtents.back());
          std::string declRoot = resolveRootSetSym(declLeaf);
          if (!declRoot.empty())
            agg.setVotes[declRoot] += 10;
        }
        if (acc.indirectionDepth == 0 && !lpRoot.empty()) {
          agg.setVotes[lpRoot] += isRegionOrCSR ? 1 : 5;
        }
      }
    }

    for (const auto &[key, agg] : inferredDats) {
      if (agg.setVotes.empty())
        continue;
      std::string bestSet;
      int bestScore = 0;
      for (const auto &[setSym, score] : agg.setVotes) {
        if (score > bestScore) {
          bestScore = score;
          bestSet = setSym;
        }
      }
      if (bestSet.empty())
        continue;

      DiscoveredDat dat;
      dat.symName = makeUniqueDatSym(agg.displayName);
      dat.displayName = agg.displayName;
      dat.storageId = key;
      dat.setSym = bestSet;
      dat.elementType = agg.elemType;
      dat.elementTypeStr = typeToString(agg.elemType);
      dat.storageKind = llvm::StringRef(key).starts_with("component:")
                            ? "derived_component"
                            : "module_global";
      dat.aliasGroup = "ag_inf_" + std::to_string(model.dats.size() + 1);
      dat.perEntityShape =
          agg.perEntityShape.empty() ? std::vector<int64_t>{1}
                                     : agg.perEntityShape;

      size_t dIdx = model.dats.size();
      model.dats.push_back(std::move(dat));
      model.datByStorageId[key] = dIdx;
      if (auto sIt = model.setBySym.find(bestSet); sIt != model.setBySym.end())
        model.sets[sIt->second].datCount++;
    }
  }

  // Step 5: Discover Maps (fixed-arity, permutation, CSR, linked-list) from all loops!
  struct MapAgg {
    std::string storageId;
    std::string name;
    std::string fromSet;
    std::string toSet;
    std::map<std::string, int> fromVotes;
    std::map<std::string, int> toVotes;
    int64_t arity = -1;
    mlir::op2map::MapKind kind = mlir::op2map::MapKind::unknown;
    std::string layout = "scalar";
    std::vector<DiagnosticItem> issues;
  };
  std::map<std::string, MapAgg> mapAggs;

  auto getOrInitMap = [&](const std::string &key, const std::string &name) -> MapAgg & {
    auto &ma = mapAggs[key];
    if (ma.storageId.empty()) {
      ma.storageId = key;
      ma.name = name;
      if (const auto *obj = wpRes.storage.lookup(key)) {
        if (obj->allocatedExtents.size() >= 2 && obj->allocatedExtents[0] &&
            obj->allocatedExtents[0]->kind == ExprKind::ConstInt) {
          ma.arity = obj->allocatedExtents[0]->constVal;
          ma.layout = "arity_major";
          ma.kind = mlir::op2map::MapKind::fixed_arity;
        } else if (obj->allocatedExtents.size() == 1) {
          ma.arity = 1;
          ma.layout = "scalar";
          ma.kind = mlir::op2map::MapKind::fixed_arity;
        }
      }
      if (hints.isPermutationHint(name) ||
          llvm::StringRef(name).lower().find("sort") != std::string::npos ||
          llvm::StringRef(name).lower().find("perm") != std::string::npos) {
        ma.kind = mlir::op2map::MapKind::permutation;
        ma.arity = 1;
      }
    }
    return ma;
  };

  model.loopIterationSetSym.resize(model.loops.size());
  for (size_t i = 0; i < model.loops.size(); ++i) {
    auto &lp = model.loops[i];
    std::string iterSet =
        resolveExactSetSym(lp.inferredExtentKey, lp.inferredExtentName);
    model.loopIterationSetSym[i] = iterSet;
    std::string iterRoot =
        resolveRootSetSym(extractLeafName(lp.inferredExtentName));
    if (!iterSet.empty() && model.setBySym.count(iterSet)) {
      model.sets[model.setBySym[iterSet]].loopCount++;
      if (model.sets[model.setBySym[iterSet]].isDynamic) {
        bool hasDyn = false;
        for (const auto &iss : lp.issues)
          if (iss.code == diag::E_DYNAMIC_SET_ITERATION)
            hasDyn = true;
        if (!hasDyn) {
          lp.issues.push_back(
              {diag::E_DYNAMIC_SET_ITERATION, DiagnosticSeverity::Info,
               "Loop iterates over dynamically resized set '" + iterSet + "'",
               "fir.do_loop"});
        }
      }
    }

    // Check CSR / linked-list maps from loop issues!
    bool loopHasCSR = false;
    bool loopHasLL = false;
    bool loopHasSignedMap = false;
    for (const auto &iss : lp.issues) {
      if (iss.code == diag::E_VARIABLE_ARITY_CSR)
        loopHasCSR = true;
      if (iss.code == diag::E_LINKED_LIST_TRAVERSAL)
        loopHasLL = true;
      if (iss.code == diag::E_SIGNED_DUAL_PURPOSE_MAP)
        loopHasSignedMap = true;
    }

    for (const auto &acc : lp.accesses) {
      if (acc.mapChainKeys.empty())
        continue;
      // Resolve target dat's set (toSet)
      std::string targetSet;
      if (auto dIt = model.datByStorageId.find(acc.targetKey);
          dIt != model.datByStorageId.end()) {
        targetSet = model.dats[dIt->second].setSym;
      } else if (!acc.targetDeclaredExtents.empty()) {
        std::string declLeaf =
            extractExtentScalarLeaf(acc.targetDeclaredExtents.back());
        targetSet = resolveRootSetSym(declLeaf);
      }

      int voteWeight = loopHasCSR ? 1 : 5;
      if (iterRoot.find("region") != std::string::npos)
        voteWeight = 1;

      for (size_t mIdx = 0; mIdx < acc.mapChainKeys.size(); ++mIdx) {
        const std::string &mKey = acc.mapChainKeys[mIdx];
        const std::string &mName =
            mIdx < acc.mapChainNames.size() ? acc.mapChainNames[mIdx] : mKey;
        auto &ma = getOrInitMap(mKey, mName);
        if (!iterRoot.empty())
          ma.fromVotes[iterRoot] += voteWeight;
        if (mIdx + 1 == acc.mapChainKeys.size() && !targetSet.empty())
          ma.toVotes[targetSet] += voteWeight;
        if (!acc.mapCols.empty()) {
          int64_t maxCol = *std::max_element(acc.mapCols.begin(), acc.mapCols.end());
          if (maxCol + 1 > ma.arity &&
              ma.kind != mlir::op2map::MapKind::csr_variable_arity &&
              ma.kind != mlir::op2map::MapKind::linked_list) {
            ma.arity = maxCol + 1;
            if (ma.kind == mlir::op2map::MapKind::unknown)
              ma.kind = mlir::op2map::MapKind::fixed_arity;
            if (ma.arity > 1 && ma.layout == "scalar")
              ma.layout = "arity_major";
          }
        }
        if (loopHasCSR &&
            (llvm::StringRef(mName).lower().find("fcp") != std::string::npos ||
             llvm::StringRef(mName).lower().find("ncp") != std::string::npos ||
             llvm::StringRef(mName).lower().find("row") != std::string::npos ||
             llvm::StringRef(mName).lower().find("ptr") != std::string::npos)) {
          ma.kind = mlir::op2map::MapKind::csr_variable_arity;
          ma.arity = -1;
          ma.layout = "csr";
        }
        if (loopHasSignedMap && mIdx + 1 == acc.mapChainKeys.size()) {
          bool dup = false;
          for (const auto &is : ma.issues)
            if (is.code == diag::E_SIGNED_DUAL_PURPOSE_MAP)
              dup = true;
          if (!dup)
            ma.issues.push_back(
                {diag::E_SIGNED_DUAL_PURPOSE_MAP, DiagnosticSeverity::Warning,
                 "Map '" + mName +
                     "' carries negative/signed sentinel indices",
                 "map"});
        }
      }
    }

    // Also register CSR count/offset arrays (e.g. imxncp) and linked-list arrays (icpnext)
    if (loopHasCSR) {
      for (const auto &acc : lp.accesses) {
        std::string low = llvm::StringRef(acc.targetName).lower();
        if (low.find("ncp") != std::string::npos ||
            low.find("fcp") != std::string::npos) {
          auto &ma = getOrInitMap(acc.targetKey, acc.targetName);
          ma.kind = mlir::op2map::MapKind::csr_variable_arity;
          ma.arity = -1;
          ma.layout = "csr";
          if (ma.fromSet.empty() && !iterRoot.empty())
            ma.fromSet = iterRoot;
        }
      }
    }
    if (loopHasLL) {
      for (const auto &iss : lp.issues) {
        if (iss.code == diag::E_LINKED_LIST_TRAVERSAL) {
          auto q1 = iss.detail.find('\'');
          auto q2 = iss.detail.rfind('\'');
          if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1 + 1) {
            std::string llName = iss.detail.substr(q1 + 1, q2 - q1 - 1);
            std::string llKey = "ll:" + llName;
            for (const auto &[sid, obj] : wpRes.storage.objects) {
              if (llvm::StringRef(obj.displayName).lower() ==
                  llvm::StringRef(llName).lower()) {
                llKey = sid;
                break;
              }
            }
            auto &ma = getOrInitMap(llKey, llName);
            ma.kind = mlir::op2map::MapKind::linked_list;
            ma.arity = -1;
            ma.layout = "linked_list";
            if (auto dIt = model.datByStorageId.find(llKey);
                dIt != model.datByStorageId.end()) {
              ma.fromSet = model.dats[dIt->second].setSym;
              ma.toSet = model.dats[dIt->second].setSym;
            }
          }
        }
      }
    }
  }

  // Also ensure any known integer connectivity storage in BookLeaf-style code (e.g. ielmat with negative values)
  // that was read directly in a loop with `< 0` test gets flagged cleanly if present.
  std::unordered_set<std::string> usedMapSyms;
  std::string fallbackSetSym =
      model.sets.empty() ? "set_unknown" : model.sets.front().symName;
  if (model.sets.empty()) {
    DiscoveredSet unk;
    unk.symName = "set_unknown";
    unk.displayName = "unknown";
    unk.extentExpr = "unknown";
    unk.confidence = "low";
    unk.inferredFrom = "fallback";
    model.setBySym[unk.symName] = model.sets.size();
    model.sets.push_back(std::move(unk));
  }

  for (auto &[key, ma] : mapAggs) {
    // Resolve winning fromSet / toSet from weighted votes (preserving explicit overrides like linked-list).
    auto pickBest = [](const std::map<std::string, int> &votes) -> std::string {
      std::string best;
      int bestScore = 0;
      for (const auto &[s, sc] : votes) {
        if (sc > bestScore) {
          bestScore = sc;
          best = s;
        }
      }
      return best;
    };
    if (ma.fromSet.empty())
      ma.fromSet = pickBest(ma.fromVotes);
    if (ma.toSet.empty())
      ma.toSet = pickBest(ma.toVotes);
    if (ma.kind == mlir::op2map::MapKind::permutation &&
        ma.toSet.empty() && !ma.fromSet.empty())
      ma.toSet = ma.fromSet;

    // Only emit maps that actually look like mesh connectivity (either backed by a known StorageObject
    // or having resolved fromSet/toSet).
    if (ma.fromSet.empty() && ma.toSet.empty())
      continue;
    std::string sym = "map_" + sanitizeSym(ma.name);
    if (!usedMapSyms.insert(sym).second)
      sym += "_" + std::to_string(model.maps.size() + 1);

    DiscoveredMap dm;
    dm.symName = sym;
    dm.displayName = ma.name;
    dm.storageId = ma.storageId;
    dm.fromSetSym = ma.fromSet.empty() ? fallbackSetSym : ma.fromSet;
    dm.toSetSym = ma.toSet.empty() ? dm.fromSetSym : ma.toSet;
    dm.arity = ma.arity;
    dm.kind = ma.kind;
    dm.layout = ma.layout;
    dm.issues = ma.issues;
    if (dm.kind == mlir::op2map::MapKind::fixed_arity && dm.arity <= 0)
      dm.arity = 1;

    model.mapByStorageId[ma.storageId] = model.maps.size();
    model.maps.push_back(std::move(dm));
  }

  // Re-run classification for loops whose dynamic-set / non-mesh status changed:
  // NOTE: `E_DYNAMIC_SET_ITERATION` is informative (does NOT downgrade op2_conformant unless user requests).
  for (size_t i = 0; i < model.loops.size(); ++i) {
    auto &lp = model.loops[i];
    if (lp.nestRole == "container")
      continue; // drives other loops; not itself a loop over a set
    if (hints.isNonMeshModuleHint(lp.enclosingFuncDisplay)) {
      lp.classification = mlir::op2map::LoopClassification::non_mesh;
      continue;
    }
    // Keep op2_conformant even with informational E_DYNAMIC_SET_ITERATION
    bool onlyInfoDyn = true;
    for (const auto &iss : lp.issues) {
      if (iss.code != diag::E_DYNAMIC_SET_ITERATION)
        onlyInfoDyn = false;
    }
    if (onlyInfoDyn && !model.loopIterationSetSym[i].empty() &&
        !lp.hasFixedSmallTripCount) {
      bool touchesDat = false;
      for (const auto &a : lp.accesses)
        if (a.targetKind == "dat")
          touchesDat = true;
      if (touchesDat)
        lp.classification = mlir::op2map::LoopClassification::op2_conformant;
    }
  }

  // `do region; do s = first(region), last(region)` has the same bounds shape
  // as a CSR row loop, but there the outer loop is only a driver.
  std::unordered_set<const mlir::Operation *> drivers;
  for (const AnalyzedLoop &lp : model.loops)
    if (lp.nestRole == "container")
      drivers.insert(lp.anchorOp);
  for (const LoadedUnit &unit : wp.units)
    for (const FunctionInventory &inv : unit.functions)
      for (CsrLoopInfo &info : analyzeCsrLoops(inv))
        // row(i) .. row(i+1)-1 is kept even then: trip counts will tell.
        if (!drivers.count(info.outerOp) || info.rowForm == "offsets")
          model.csrLoops.push_back(std::move(info));

  // Every loop reported as variable arity gets an entry, once per source loop.
  std::set<std::pair<const mlir::Operation *, const mlir::Operation *>> listed;
  for (const CsrLoopInfo &c : model.csrLoops)
    listed.emplace(c.outerOp, c.innerOp);
  for (const AnalyzedLoop &lp : model.loops)
    for (const AnalyzedLoop::VariableArityLoop &v : lp.variableArityLoops)
      if (listed.emplace(lp.anchorOp, v.op).second) {
        CsrLoopInfo info = describeUnmatchedCsrLoop(lp, v);
        if (drivers.count(lp.anchorOp))
          info.whyOther = info.whyNotEvaluated =
              "outer loop only drives the loops inside it";
        model.csrLoops.push_back(std::move(info));
      }

  // Two diagnostics the CSR structure explains: `row(i+1)` is not a stencil,
  // and a(j) is written by the one row that owns entry j.
  std::unordered_map<const mlir::Operation *, std::vector<const CsrLoopInfo *>>
      csrByOuter;
  for (const CsrLoopInfo &c : model.csrLoops)
    csrByOuter[c.outerOp].push_back(&c);
  for (AnalyzedLoop &lp : model.loops) {
    auto it = csrByOuter.find(lp.anchorOp);
    if (!lp.anchorOp || it == csrByOuter.end())
      continue;
    auto names = [](const DiagnosticItem &iss, llvm::StringRef array) {
      llvm::StringRef rest(iss.detail);
      size_t open = rest.find('\'');
      if (open == llvm::StringRef::npos)
        return false;
      rest = rest.drop_front(open + 1);
      rest = rest.take_front(rest.find('\''));
      size_t comp = rest.rfind('%');
      return array == (comp == llvm::StringRef::npos ? rest
                                                     : rest.drop_front(comp + 1));
    };
    size_t before = lp.issues.size();
    llvm::erase_if(lp.issues, [&](const DiagnosticItem &iss) {
      for (const CsrLoopInfo *c : it->second) {
        if (iss.code == diag::E_STENCIL_SHIFTED_INDEX &&
            c->rowForm == "offsets" && names(iss, c->rowName))
          return true;
        if (iss.code == diag::E_LOOP_CARRIED_DEP && c->rowForm != "counts" &&
            llvm::any_of(c->writtenEntryArrays, [&](const std::string &a) {
              return names(iss, a);
            }))
          return true;
      }
      return false;
    });
    if (lp.issues.size() != before && lp.nestRole != "container")
      lp.classification = classifyAnalyzedLoop(lp);
  }

  return model;
}

void runOffLoopAudit(const WholeProgram &wp,
                     const WholeProgramAnalysisResult &wpRes,
                     const DomainHints &hints, MeshModel &model) {
  std::unordered_set<std::string> dedupKeys;
  auto pushUnique = [&](OffLoopAccess ola) {
    std::string k = ola.targetSym + "|" + ola.enclosingFuncSym + "|" +
                    ola.kind + "|" + ola.sourceLoc;
    if (dedupKeys.insert(k).second)
      model.offLoopAccesses.push_back(std::move(ola));
  };

  // 1. Dynamic reallocations (`MOVE_ALLOC`) and scratch conflicts directly from StorageObjects / Dats!
  for (const auto &dat : model.dats) {
    if (const auto *obj = wpRes.storage.lookup(dat.storageId)) {
      for (const auto &lc : obj->lifecycleSites) {
        if (lc.kind == "move_alloc") {
          OffLoopAccess ola;
          ola.targetSym = dat.symName;
          ola.targetName = dat.displayName;
          ola.targetStorageId = dat.storageId;
          ola.enclosingFuncSym = lc.enclosingFunc;
          ola.enclosingFuncDisplay = lc.enclosingFunc;
          ola.kind = "realloc";
          ola.mode = mlir::op2map::AccessMode::rw;
          ola.detail = "Dynamic reallocation (MOVE_ALLOC) on set dat '" +
                       dat.displayName + "'";
          ola.sourceLoc = lc.sourceLoc;
          ola.issues.push_back(
              {diag::E_OFF_LOOP_REALLOC, DiagnosticSeverity::Warning,
               ola.detail, "fir.call"});
          pushUnique(std::move(ola));
        }
      }
    }
    if (dat.scratchConflict) {
      OffLoopAccess ola;
      ola.targetSym = dat.symName;
      ola.targetName = dat.displayName;
      ola.targetStorageId = dat.storageId;
      ola.enclosingFuncSym = "<whole_program>";
      ola.enclosingFuncDisplay = "<whole_program>";
      ola.kind = "scratch_conflict";
      ola.mode = mlir::op2map::AccessMode::rw;
      ola.detail = "Scratch array reused across multiple mesh sets";
      ola.issues = dat.issues;
      pushUnique(std::move(ola));
    }
  }

  // 2. Whole-array operations touching discovered Dats!
  for (const auto &lp : model.loops) {
    if (lp.loopKind != "whole_array" && lp.loopKind != "array_reduction")
      continue;
    for (const auto &acc : lp.accesses) {
      auto dIt = model.datByStorageId.find(acc.targetKey);
      if (dIt == model.datByStorageId.end())
        continue;
      const auto &dat = model.dats[dIt->second];
      OffLoopAccess ola;
      ola.targetSym = dat.symName;
      ola.targetName = dat.displayName;
      ola.targetStorageId = dat.storageId;
      ola.enclosingFuncSym = lp.enclosingFuncSym;
      ola.enclosingFuncDisplay = lp.enclosingFuncDisplay;
      ola.kind = "whole_array_op";
      ola.mode = acc.mode;
      ola.detail = "Fortran " + lp.loopKind + " operation on '" +
                   dat.displayName + "'";
      ola.sourceLoc = lp.sourceLoc;
      ola.issues.push_back(
          {diag::E_OFF_LOOP_WHOLE_ARRAY, DiagnosticSeverity::Info, ola.detail,
           "hlfir.assign"});
      pushUnique(std::move(ola));
    }
  }

  // 3. Scan call sites across all functions for:
  //    - Single-element scalar getter/setter calls (e.g. utils_kn_get / utils_kn_set)
  //    - MPI / halo exchanges passing a discovered Dat or handle
  //    - File I/O calls (SILO / HDF5 / Fortran WRITE) passing a discovered Dat
  for (const auto &[sym, inv] : wp.funcBySymbol) {
    for (const auto &cs : inv->calls) {
      if (cs.isIndirect || cs.calleeSymbol.empty())
        continue;
      std::string calleeDisp = demangleFlangSymbol(cs.calleeSymbol);
      std::string calleeLow = llvm::StringRef(calleeDisp).lower();

      bool isScalarAccessor =
          calleeLow.find("kn_get") != std::string::npos ||
          calleeLow.find("kn_set") != std::string::npos;
      // Avoid matching hydro_kn_getforce / getdt / getenergy etc.: check exact get/set helpers!
      if (isScalarAccessor) {
        auto lastCol = calleeLow.rfind("::");
        std::string proc = lastCol == std::string::npos
                               ? calleeLow
                               : calleeLow.substr(lastCol + 2);
        isScalarAccessor = (proc.ends_with("_get") || proc.ends_with("_set") ||
                            proc.find("_get_") != std::string::npos ||
                            proc.find("_set_") != std::string::npos ||
                            proc == "utils_kn_get" || proc == "utils_kn_set" ||
                            proc.rfind("utils_kn_get", 0) == 0 ||
                            proc.rfind("utils_kn_set", 0) == 0);
      }

      bool isHaloOrMPI =
          cs.runtimeCategory == "mpi" ||
          hints.isHaloRoutineHint(calleeDisp) ||
          calleeLow.find("typh_add_quant") != std::string::npos ||
          calleeLow.find("typh_start_exch") != std::string::npos ||
          calleeLow.find("typh_finish_exch") != std::string::npos ||
          calleeLow.find("typh_exchange") != std::string::npos;

      bool isIO =
          cs.runtimeCategory == "io" ||
          hints.isIORoutineHint(calleeDisp) ||
          calleeLow.find("silo") != std::string::npos ||
          calleeLow.find("io_kn_") != std::string::npos;

      if (!isScalarAccessor && !isHaloOrMPI && !isIO)
        continue;

      for (mlir::Value opnd : cs.operands) {
        std::string storageId;
        if (auto hk = extractHandleTableAccess(opnd, wp)) {
          if (const auto *obj = wpRes.storage.lookupHandle(*hk))
            storageId = obj->id;
        } else if (auto comp = extractDerivedComponentArray(opnd, *inv)) {
          storageId = comp->first;
        } else if (const auto *v = inv->lookupVar(opnd); v && v->isGlobal) {
          storageId = "global:" + v->globalSymbol;
        }
        if (storageId.empty())
          continue;

        auto dIt = model.datByStorageId.find(storageId);
        if (dIt == model.datByStorageId.end())
          continue;
        const auto &dat = model.dats[dIt->second];

        OffLoopAccess ola;
        ola.targetSym = dat.symName;
        ola.targetName = dat.displayName;
        ola.targetStorageId = dat.storageId;
        ola.enclosingFuncSym = inv->symName;
        ola.enclosingFuncDisplay = inv->displayName;
        ola.sourceLoc = cs.sourceLoc;

        if (isScalarAccessor) {
          ola.kind = "scalar_access";
          ola.mode = calleeLow.find("set") != std::string::npos
                         ? mlir::op2map::AccessMode::write
                         : mlir::op2map::AccessMode::read;
          ola.detail = "Single-element scalar accessor call '" + calleeDisp + "'";
          ola.issues.push_back(
              {diag::E_OFF_LOOP_SCALAR_ACCESS, DiagnosticSeverity::Warning,
               ola.detail, "fir.call"});
        } else if (isHaloOrMPI) {
          ola.kind = "halo_exchange";
          ola.mode = mlir::op2map::AccessMode::rw;
          ola.detail = "MPI/halo exchange registration or transfer via '" +
                       calleeDisp + "'";
          ola.issues.push_back(
              {diag::E_OFF_LOOP_HALO_EXCHANGE, DiagnosticSeverity::Info,
               ola.detail, "fir.call"});
        } else {
          ola.kind = "io";
          ola.mode = mlir::op2map::AccessMode::read;
          ola.detail = "I/O routine access via '" + calleeDisp + "'";
          ola.issues.push_back(
              {diag::E_OFF_LOOP_IO, DiagnosticSeverity::Info, ola.detail,
               "fir.call"});
        }
        pushUnique(std::move(ola));
      }
    }
  }
}

} // namespace fua

//===- OP2MapToUMesh.cpp - Project OP2-conformant loops to op2-mlir UMesh -===//

#include "FUA/Conversion/OP2MapToUMesh.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <unordered_map>

namespace fua {

namespace {

std::string safeMLIRIdent(llvm::StringRef raw) {
  std::string out;
  out.reserve(raw.size());
  for (char c : raw) {
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '_')
      out.push_back(c);
    else
      out.push_back('_');
  }
  if (out.empty() || std::isdigit(static_cast<unsigned char>(out.front())))
    out = "u_" + out;
  return out;
}

std::string mlirElemType(mlir::Type ty) {
  if (!ty)
    return "f64";
  if (ty.isF64())
    return "f64";
  if (ty.isF32())
    return "f32";
  if (ty.isInteger(32))
    return "i32";
  if (ty.isInteger(64))
    return "i64";
  if (ty.isInteger(8) || ty.isInteger(1))
    return "i8";
  return "f64";
}

std::string umeshModeStr(mlir::op2map::AccessMode m) {
  using M = mlir::op2map::AccessMode;
  switch (m) {
  case M::read:
    return "read";
  case M::write:
    return "write";
  case M::rw:
    return "rw";
  case M::inc:
    return "inc";
  case M::min:
    return "min";
  case M::max:
    return "max";
  default:
    return "rw";
  }
}

bool isOnlyPermutationNearMiss(const AnalyzedLoop &lp) {
  if (lp.classification != mlir::op2map::LoopClassification::op2_near_miss)
    return false;
  bool sawPerm = false;
  for (const auto &iss : lp.issues) {
    if (iss.code == diag::E_DOUBLE_INDIRECTION_PERMUTATION ||
        iss.code == diag::E_PERMUTATION_INDIRECT_WRITE)
      sawPerm = true;
    else if (iss.code != diag::E_INVERTED_ARITY_OUTER_LOOP &&
             iss.code != diag::E_DYNAMIC_SET_ITERATION)
      return false;
  }
  return sawPerm;
}

} // namespace

UMeshEmitStats emitUMeshMLIR(const MeshModel &model, llvm::raw_ostream &os,
                             const UMeshEmitOptions &opts) {
  UMeshEmitStats stats;

  os << "//===----------------------------------------------------------------------===//\n";
  os << "// Raised UMesh MLIR (compatible with op2-mlir/include/Dialects/UMesh/UMeshOps.td)\n";
  os << "// Source project: " << model.projectName << "\n";
  os << "//===----------------------------------------------------------------------===//\n\n";
  os << "module {\n";

  // Pre-collect loops eligible for UMesh raising.
  struct RaisedLoopEntry {
    size_t loopIdx;
    std::string kernelSym;
    std::string funcSym;
    bool relaxedPerm = false;
  };
  std::vector<RaisedLoopEntry> eligible;
  std::set<std::string> usedSyms;

  for (size_t i = 0; i < model.loops.size(); ++i) {
    const auto &lp = model.loops[i];
    if (opts.exercisedMask && i < opts.exercisedMask->size() &&
        !(*opts.exercisedMask)[i]) {
      stats.skippedNonConformant++;
      continue;
    }
    if (!opts.includeWholeArrayLoops &&
        (lp.loopKind == "whole_array" || lp.loopKind == "array_reduction")) {
      stats.skippedNonConformant++;
      continue;
    }

    bool conformant =
        lp.classification == mlir::op2map::LoopClassification::op2_conformant;
    bool relaxed = !conformant && opts.relaxPermutationMaps &&
                   isOnlyPermutationNearMiss(lp);

    if (!conformant && !relaxed) {
      stats.skippedNonConformant++;
      continue;
    }
    if (i >= model.loopIterationSetSym.size() ||
        model.loopIterationSetSym[i].empty()) {
      stats.skippedNonConformant++;
      continue;
    }

    std::string base = safeMLIRIdent(lp.loopId);
    std::string ksym = "kernel_" + base;
    std::string fsym = "raised_" + base;
    if (!usedSyms.insert(fsym).second) {
      ksym += "_" + std::to_string(i);
      fsym += "_" + std::to_string(i);
    }
    eligible.push_back({i, ksym, fsym, relaxed});
    stats.emittedLoops++;
    if (relaxed)
      stats.relaxedPermutationLoops++;
  }

  // Emit private kernel declarations + raised wrapper functions.
  for (const auto &entry : eligible) {
    const auto &lp = model.loops[entry.loopIdx];
    const std::string &iterSetSym = model.loopIterationSetSym[entry.loopIdx];

    // Collect distinct sets, topologies, fields, and access descriptors for this loop.
    struct DescPlan {
      bool isGlobal = false;
      bool isIndirect = false;
      std::string fieldVar;
      std::string fieldType;
      std::string elemType;
      int64_t dim = 1;
      std::string topoVar;
      std::string topoType;
      int64_t mapCol = 0;
      std::string mode;
      std::string descVar;
      std::string descType;
      std::string globalMemrefVar;
      std::string globalMemrefType;
    };

    std::vector<std::string> funcArgDecls;
    std::vector<std::string> bodyLines;
    std::vector<DescPlan> plans;

    std::unordered_map<std::string, std::string> setSymToSsa;
    std::unordered_map<std::string, std::string> datKeyToFieldSsa;
    std::unordered_map<std::string, std::string> datKeyToFieldTy;
    std::unordered_map<std::string, std::string> mapKeyToTopoSsa;
    std::unordered_map<std::string, std::string> mapKeyToTopoTy;
    int ssaCounter = 0;

    auto ensureSet = [&](const std::string &setSym) -> std::string {
      auto it = setSymToSsa.find(setSym);
      if (it != setSymToSsa.end())
        return it->second;
      std::string szArg = "%sz_" + safeMLIRIdent(setSym);
      std::string setVar = "%" + safeMLIRIdent(setSym);
      funcArgDecls.push_back(szArg + ": index");
      bodyLines.push_back("    " + setVar + " = umesh.create_entity_set " +
                          szArg + " : !umesh.entity_set");
      setSymToSsa[setSym] = setVar;
      return setVar;
    };

    std::string iterSetSsa = ensureSet(iterSetSym);

    for (const auto &acc : lp.accesses) {
      if (acc.targetKind == "global") {
        std::string elemTy = mlirElemType(acc.elementType);
        std::string mVar = "%gbl_" + std::to_string(++ssaCounter);
        std::string mTy = "memref<1x" + elemTy + ">";
        funcArgDecls.push_back(mVar + ": " + mTy);
        std::string dVar = "%gdesc_" + std::to_string(ssaCounter);
        std::string mode = umeshModeStr(acc.mode);
        std::string fieldTy = "!umesh.field<!umesh.entity_set, " + elemTy + ", 1>";
        std::string dTy = "!umesh.access_desc<" + fieldTy + ", \"" + mode + "\">";
        bodyLines.push_back("    " + dVar + " = umesh.global_access " + mVar +
                            ", \"" + mode + "\" : " + mTy + " -> " + dTy);
        DescPlan p;
        p.isGlobal = true;
        p.descVar = dVar;
        p.descType = dTy;
        plans.push_back(std::move(p));
        continue;
      }

      if (acc.targetKind != "dat")
        continue;

      // Determine effective indirection (dropping outer permutation map if relaxed)
      std::vector<std::string> effMapKeys = acc.mapChainKeys;
      std::vector<std::string> effMapNames = acc.mapChainNames;
      if (entry.relaxedPerm && !effMapKeys.empty()) {
        bool firstIsPerm = (effMapKeys.size() == 2);
        if (!firstIsPerm) {
          if (auto mIt = model.mapByStorageId.find(effMapKeys.front());
              mIt != model.mapByStorageId.end() &&
              model.maps[mIt->second].kind == mlir::op2map::MapKind::permutation) {
            firstIsPerm = true;
          } else if (!effMapNames.empty()) {
            std::string low = llvm::StringRef(effMapNames.front()).lower();
            if (low.find("sort") != std::string::npos ||
                low.find("perm") != std::string::npos)
              firstIsPerm = true;
          }
        }
        if (firstIsPerm) {
          effMapKeys.erase(effMapKeys.begin());
          if (!effMapNames.empty())
            effMapNames.erase(effMapNames.begin());
        }
      }
      // Skip the permutation map read itself when relaxed
      if (entry.relaxedPerm && effMapKeys.empty()) {
        std::string low = llvm::StringRef(acc.targetName).lower();
        if (low.find("sort") != std::string::npos ||
            low.find("perm") != std::string::npos)
          continue;
      }

      // Skip direct reads of connectivity maps already used as topologies for indirect args.
      if (effMapKeys.empty() && model.mapByStorageId.count(acc.targetKey)) {
        bool usedAsMapInLoop = false;
        for (const auto &other : lp.accesses) {
          for (const auto &mk : other.mapChainKeys)
            if (mk == acc.targetKey)
              usedAsMapInLoop = true;
        }
        if (usedAsMapInLoop)
          continue;
      }

      // Resolve dat metadata
      std::string datSetSym = iterSetSym;
      std::string elemTy = mlirElemType(acc.elementType);
      int64_t dim = 1;
      if (auto dIt = model.datByStorageId.find(acc.targetKey);
          dIt != model.datByStorageId.end()) {
        const auto &d = model.dats[dIt->second];
        datSetSym = d.setSym;
        elemTy = mlirElemType(d.elementType);
        if (!d.perEntityShape.empty() && d.perEntityShape[0] > 0)
          dim = d.perEntityShape[0];
      } else if (!acc.perEntityShape.empty() && acc.perEntityShape[0] > 0) {
        dim = acc.perEntityShape[0];
      }

      std::string fieldSsa;
      std::string fieldTy;
      if (auto fIt = datKeyToFieldSsa.find(acc.targetKey);
          fIt != datKeyToFieldSsa.end()) {
        fieldSsa = fIt->second;
        fieldTy = datKeyToFieldTy[acc.targetKey];
      } else {
        std::string setSsa = ensureSet(datSetSym);
        std::string bufVar =
            "%buf_" + safeMLIRIdent(acc.targetName) + "_" + std::to_string(++ssaCounter);
        std::string memTy = dim == 1 ? ("memref<?x" + elemTy + ">")
                                     : ("memref<?x" + std::to_string(dim) + "x" +
                                        elemTy + ">");
        funcArgDecls.push_back(bufVar + ": " + memTy);
        fieldSsa = "%fld_" + safeMLIRIdent(acc.targetName) + "_" +
                   std::to_string(ssaCounter);
        fieldTy = "!umesh.field<!umesh.entity_set, " + elemTy + ", " +
                  std::to_string(dim) + ">";
        bodyLines.push_back("    " + fieldSsa + " = umesh.create_field " +
                            setSsa + ", " + bufVar +
                            " : !umesh.entity_set, " + memTy + " -> " + fieldTy);
        datKeyToFieldSsa[acc.targetKey] = fieldSsa;
        datKeyToFieldTy[acc.targetKey] = fieldTy;
      }

      std::string mode = umeshModeStr(acc.mode);
      if (effMapKeys.empty()) {
        std::string dVar = "%desc_" + std::to_string(++ssaCounter);
        std::string dTy =
            "!umesh.access_desc<" + fieldTy + ", \"" + mode + "\">";
        bodyLines.push_back("    " + dVar + " = umesh.direct_access " +
                            fieldSsa + ", \"" + mode + "\" : " + fieldTy +
                            " -> " + dTy);
        DescPlan p;
        p.descVar = dVar;
        p.descType = dTy;
        plans.push_back(std::move(p));
      } else {
        // Single indirect access via topology!
        const std::string &mKey = effMapKeys.back();
        std::string mName =
            !effMapNames.empty() ? effMapNames.back() : "map";
        int64_t arity = 1;
        std::string toSetSym = datSetSym;
        if (auto mIt = model.mapByStorageId.find(mKey);
            mIt != model.mapByStorageId.end()) {
          const auto &dm = model.maps[mIt->second];
          if (dm.arity > 0)
            arity = dm.arity;
          toSetSym = dm.toSetSym;
        }
        if (arity <= 0)
          arity = std::max<int64_t>(1, static_cast<int64_t>(acc.mapCols.size()));

        std::string topoSsa;
        std::string topoTy;
        if (auto tIt = mapKeyToTopoSsa.find(mKey);
            tIt != mapKeyToTopoSsa.end()) {
          topoSsa = tIt->second;
          topoTy = mapKeyToTopoTy[mKey];
        } else {
          std::string toSetSsa = ensureSet(toSetSym);
          std::string connVar = "%conn_" + safeMLIRIdent(mName) + "_" +
                                std::to_string(++ssaCounter);
          std::string connTy =
              "memref<?x" + std::to_string(arity) + "xindex>";
          funcArgDecls.push_back(connVar + ": " + connTy);
          topoSsa = "%topo_" + safeMLIRIdent(mName) + "_" +
                    std::to_string(ssaCounter);
          topoTy = "!umesh.topology<!umesh.entity_set, !umesh.entity_set, " +
                   std::to_string(arity) + ">";
          bodyLines.push_back("    " + topoSsa + " = umesh.create_topology " +
                              iterSetSsa + ", " + toSetSsa + ", " + connVar +
                              ", " + std::to_string(arity) +
                              " : !umesh.entity_set, !umesh.entity_set, " +
                              connTy + " -> " + topoTy);
          mapKeyToTopoSsa[mKey] = topoSsa;
          mapKeyToTopoTy[mKey] = topoTy;
        }

        std::vector<int64_t> cols = acc.mapCols;
        if (cols.empty()) {
          for (int64_t c = 0; c < arity; ++c)
            cols.push_back(c);
        } else {
          std::sort(cols.begin(), cols.end());
          cols.erase(std::unique(cols.begin(), cols.end()), cols.end());
        }

        for (int64_t col : cols) {
          if (col < 0)
            col = 0;
          std::string dVar = "%desc_" + std::to_string(++ssaCounter);
          std::string dTy = "!umesh.access_desc<" + fieldTy + ", \"" + mode +
                            "\", " + topoTy + ">";
          bodyLines.push_back("    " + dVar + " = umesh.indirect_access " +
                              fieldSsa + ", " + topoSsa + ", " +
                              std::to_string(col) + ", \"" + mode + "\" : " +
                              fieldTy + ", " + topoTy + " -> " + dTy);
          DescPlan p;
          p.isIndirect = true;
          p.descVar = dVar;
          p.descType = dTy;
          plans.push_back(std::move(p));
        }
      }
    }

    if (plans.empty()) {
      stats.emittedLoops--;
      stats.skippedNonConformant++;
      continue;
    }

    // Kernel declaration (matches op2-mlir external kernel ABI: one !llvm.ptr per access descriptor).
    os << "  // Source: " << lp.enclosingFuncDisplay;
    if (!lp.sourceLoc.empty())
      os << " (" << lp.sourceLoc << ")";
    if (entry.relaxedPerm)
      os << " [relaxed permutation map]";
    os << "\n";
    os << "  func.func private @" << entry.kernelSym << "(";
    for (size_t k = 0; k < plans.size(); ++k) {
      if (k > 0)
        os << ", ";
      os << "%karg" << k << ": !llvm.ptr";
    }
    os << ")\n";

    os << "  func.func @" << entry.funcSym << "(";
    for (size_t k = 0; k < funcArgDecls.size(); ++k) {
      if (k > 0)
        os << ", ";
      os << funcArgDecls[k];
    }
    os << ") {\n";
    for (const auto &line : bodyLines)
      os << line << "\n";

    os << "    umesh.iterate " << iterSetSsa << " accesses(";
    for (size_t k = 0; k < plans.size(); ++k) {
      if (k > 0)
        os << ", ";
      os << plans[k].descVar;
    }
    os << " : ";
    for (size_t k = 0; k < plans.size(); ++k) {
      if (k > 0)
        os << ", ";
      os << plans[k].descType;
    }
    os << ") kernel @" << entry.kernelSym << " {\n";
    os << "    } {umesh.assume_valid_maps}\n";
    os << "    return\n";
    os << "  }\n\n";
  }

  os << "}\n";
  return stats;
}

} // namespace fua

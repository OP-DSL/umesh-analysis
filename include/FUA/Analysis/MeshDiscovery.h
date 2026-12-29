//===- MeshDiscovery.h - Global set, halo subset, map & dat unification -*- C++ -*-===//

#ifndef FUA_ANALYSIS_MESHDISCOVERY_H
#define FUA_ANALYSIS_MESHDISCOVERY_H

#include "FUA/Analysis/CsrAnalysis.h"
#include "FUA/Analysis/DomainHints.h"
#include "FUA/Analysis/InterproceduralBinding.h"
#include "FUA/Dialect/OP2Map/OP2MapDialect.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace fua {

struct DiscoveredSet {
  std::string symName;      // MLIR symbol, e.g. "set_nel2" or "set_cells"
  std::string displayName;  // human-readable name
  std::string extentKey;    // canonical symbolic extent key
  std::string extentExpr;   // display extent expression (e.g. "sizes%nel2")
  std::string parentSetSym; // non-empty if halo/subset of another set (e.g. nel -> set_nel2)
  std::string subsetKind;   // "" | "owned" | "halo1" | "halo2" | "active_subset"
  bool isDynamic = false;
  std::string confidence = "medium"; // "high" | "medium" | "low"
  std::string inferredFrom;
  int datCount = 0;
  int loopCount = 0;
};

struct DiscoveredMap {
  std::string symName;
  std::string displayName;
  std::string storageId;
  std::string fromSetSym;
  std::string toSetSym;
  int64_t arity = -1; // >0 for fixed arity, -1 for dynamic
  mlir::op2map::MapKind kind = mlir::op2map::MapKind::unknown;
  int32_t indexBase = 1;
  std::string layout = "scalar"; // "arity_major" | "entity_major" | "scalar" | "csr" | "linked_list"
  std::vector<DiagnosticItem> issues;
};

struct DiscoveredDat {
  std::string symName;
  std::string displayName;
  std::string storageId;
  std::string setSym;
  std::string elementTypeStr;
  mlir::Type elementType;
  std::vector<int64_t> perEntityShape;
  std::string storageKind;
  std::string aliasGroup;
  bool isDynamic = false;
  bool scratchConflict = false;
  std::vector<std::string> scratchSets;
  std::vector<std::string> handleAliases;
  std::vector<DiagnosticItem> issues;
};

struct OffLoopAccess {
  std::string targetSym;
  std::string targetName;
  std::string targetStorageId;
  std::string enclosingFuncSym;
  std::string enclosingFuncDisplay;
  std::string kind; // "scalar_access"|"whole_array_op"|"halo_exchange"|"io"|"realloc"|"scratch_conflict"
  mlir::op2map::AccessMode mode = mlir::op2map::AccessMode::unknown;
  std::string detail;
  std::string sourceLoc;
  std::vector<DiagnosticItem> issues;
};

struct MeshModel {
  std::string projectName;
  std::vector<DiscoveredSet> sets;
  std::vector<DiscoveredMap> maps;
  std::vector<DiscoveredDat> dats;
  std::vector<AnalyzedLoop> loops;
  std::vector<OffLoopAccess> offLoopAccesses;
  std::vector<CsrLoopInfo> csrLoops;

  // Lookup maps
  std::unordered_map<std::string, size_t> setBySym;
  std::unordered_map<std::string, std::string> extentKeyToSetSym;
  std::unordered_map<std::string, size_t> datByStorageId;
  std::unordered_map<std::string, size_t> mapByStorageId;
  // Loop index -> resolved iteration set sym
  std::vector<std::string> loopIterationSetSym;
};

// Perform global set/halo/map/dat unification and refine loop classifications.
MeshModel runMeshDiscovery(const WholeProgram &wp,
                           const WholeProgramAnalysisResult &wpRes,
                           const DomainHints &hints);

// Scan the whole program for off-loop accesses to all discovered Dats and Maps.
void runOffLoopAudit(const WholeProgram &wp,
                     const WholeProgramAnalysisResult &wpRes,
                     const DomainHints &hints, MeshModel &model);

} // namespace fua

#endif // FUA_ANALYSIS_MESHDISCOVERY_H

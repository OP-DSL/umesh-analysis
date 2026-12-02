//===- DomainHints.h - Optional user mesh_hints.yaml config -----*- C++ -*-===//

#ifndef FUA_ANALYSIS_DOMAINHINTS_H
#define FUA_ANALYSIS_DOMAINHINTS_H

#include "llvm/Support/Error.h"

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fua {

struct SetHint {
  std::string canonicalName;
  std::vector<std::string> extentAliases; // e.g. ["nel", "nel1", "nel2"]
  bool isDynamic = false;
};

struct SubsetRelationHint {
  std::string subsetExtent;   // e.g. "nel"
  std::string supersetExtent; // e.g. "nel2"
  std::string subsetKind;     // "owned" | "halo1" | "halo2"
};

struct DomainHints {
  std::vector<SetHint> sets;
  std::vector<SubsetRelationHint> subsets;
  std::unordered_set<std::string> permutationMaps;
  std::unordered_set<std::string> haloRoutines;
  std::unordered_set<std::string> ioRoutines;
  std::unordered_set<std::string> nonMeshModules;

  bool isPermutationHint(llvm::StringRef name) const;
  bool isHaloRoutineHint(llvm::StringRef name) const;
  bool isIORoutineHint(llvm::StringRef name) const;
  bool isNonMeshModuleHint(llvm::StringRef name) const;
};

llvm::Expected<DomainHints> loadDomainHints(llvm::StringRef yamlPath);

} // namespace fua

#endif // FUA_ANALYSIS_DOMAINHINTS_H

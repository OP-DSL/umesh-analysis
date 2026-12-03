//===- InterproceduralBinding.h - Context-sensitive top-down binding & analysis -*- C++ -*-===//

#ifndef FUA_ANALYSIS_INTERPROCEDURALBINDING_H
#define FUA_ANALYSIS_INTERPROCEDURALBINDING_H

#include "FUA/Analysis/CalleeSummary.h"
#include "FUA/Analysis/DomainHints.h"
#include "FUA/Analysis/LoopAccessAnalysis.h"
#include "FUA/Analysis/ProjectManifest.h"
#include "FUA/Analysis/StorageIdentity.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace fua {

struct CallContextBinding {
  std::string contextId;
  std::string callerDisplay;
  std::string callSiteLoc;
  // formal canonicalKey -> canonical storageId
  std::unordered_map<std::string, std::string> storageKeyRemap;
  // formal canonicalKey -> human-readable storage name
  std::unordered_map<std::string, std::string> storageNameRemap;
  // formal scalar canonicalKey -> symbolic scalar expr (e.g. sizes%nel vs sizes%ncp)
  std::unordered_map<std::string, ExprPtr> scalarBindings;

  std::string signatureKey() const;
};

struct WholeProgramAnalysisResult {
  StorageRegistry storage;
  CalleeSummaryTable calleeSummaries;
  std::vector<AnalyzedLoop> loops;
  // Map funcSym -> distinct contexts analyzed
  std::unordered_map<std::string, std::vector<CallContextBinding>> contextsByFunc;
};

// Run StorageIdentity + CalleeSummary + Context-Sensitive Top-Down Binding +
// LoopAccessAnalysis across the entire WholeProgram.
WholeProgramAnalysisResult
runWholeProgramLoopAnalysis(const WholeProgram &wp, const DomainHints &hints,
                            bool strictConsoleIO = false);

} // namespace fua

#endif // FUA_ANALYSIS_INTERPROCEDURALBINDING_H

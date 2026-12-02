//===- CalleeSummary.h - Bottom-up interprocedural callee effect analysis -*- C++ -*-===//

#ifndef FUA_ANALYSIS_CALLEESUMMARY_H
#define FUA_ANALYSIS_CALLEESUMMARY_H

#include "FUA/Analysis/DomainHints.h"
#include "FUA/Analysis/LoopAccessAnalysis.h"
#include "FUA/Analysis/ProjectManifest.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace fua {

struct CalleeSummaryTable {
  std::unordered_map<std::string, CalleeEffectHook> summaries;
  // Direct call graph: callerSym -> deduplicated calleeSyms
  std::unordered_map<std::string, std::vector<std::string>> callGraph;
  // Reverse call graph: calleeSym -> callers
  std::unordered_map<std::string, std::vector<std::string>> callersOf;
  std::unordered_set<std::string> recursiveFuncs;

  CalleeEffectHook lookup(llvm::StringRef sym) const;
};

CalleeSummaryTable runCalleeSummaryAnalysis(const WholeProgram &wp,
                                            const DomainHints &hints);

} // namespace fua

#endif // FUA_ANALYSIS_CALLEESUMMARY_H

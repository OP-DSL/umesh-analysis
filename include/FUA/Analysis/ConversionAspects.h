//===- ConversionAspects.h - What would conversion take? ------*- C++ -*-===//
//
// Turns diagnostics into conversion work, and summarises the traits of the
// code that decide between conversion strategies.
//
// CodebaseAspects holds only numbers and words from fixed vocabularies in
// this library. Nothing read from the analysed code (names, paths, literals,
// diagnostic details) may be stored in it, so that the report made from it
// can be shared.
//
//===----------------------------------------------------------------------===//

#ifndef FUA_ANALYSIS_CONVERSIONASPECTS_H
#define FUA_ANALYSIS_CONVERSIONASPECTS_H

#include "FUA/Analysis/MeshDiscovery.h"
#include "FUA/Analysis/RuntimeProfile.h"

#include <map>
#include <string>
#include <vector>

namespace fua {

// Ordered by how much stands in the way.
enum class Remedy {
  None,           // plain OP2 loop
  Automatic,      // the converter can rewrite it deterministically
  LibraryFeature, // needs something OP2 lacks (variable arity, arg-min)
  Check,          // legal only if a property of the data holds
  AnalyzerGap,    // the analyzer could not decide
  SourceChange,   // I/O, allocation, MPI, ... inside the loop
  KeepOutside,    // order-dependent; stays in user space (solver)
  Driver,         // only calls other loops; nothing to convert
};

llvm::StringRef remedyName(Remedy r);
Remedy remedyForCode(llvm::StringRef code);

// `view` may be null. Observed trip counts identify driver loops, observed
// map contents settle write conflicts.
Remedy remedyForLoop(const AnalyzedLoop &loop, const RuntimeLoopView *view);

// Copy CSR probe results and times into model.csrLoops and settle verdicts
// that depend on them.
void applyCsrProfile(MeshModel &model, const RuntimeProfile &profile);

struct CodebaseAspects {
  struct Share {
    uint64_t count = 0;
    uint64_t selfNs = 0;
  };
  using Table = std::map<std::string, Share>;

  bool hasProfile = false;
  uint64_t programNs = 0;

  std::map<std::string, uint64_t> size;
  Table loopRoles;
  Table remedies;        // source loops by Remedy
  Table blockers;        // by the set of diagnostic codes that must be solved
  Table dataAccess;      // array references in candidate loops, by storage form
  Table mapArity;        // discovered maps
  Table codeStyle;       // calls, storage association, character handling
  Table mpi;             // call sites by operation
  Table csr;             // by kind and verdict
  Table offLoop;         // set data used outside loops, by kind
  std::map<std::string, uint64_t> hostRegions;
};

CodebaseAspects computeAspects(const WholeProgram &wp, const MeshModel &model,
                               const RuntimeFusionResult *rtFusion);

} // namespace fua

#endif // FUA_ANALYSIS_CONVERSIONASPECTS_H

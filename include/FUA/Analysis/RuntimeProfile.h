//===- RuntimeProfile.h - Dynamic execution profile fusion ------*- C++ -*-===//
//
// Loads JSON output produced by `libfua_rt` (via `fua-instrument`) and fuses
// dynamic execution counts, wall times, trip counts, runtime pointer/interval
// aliasing, set-size equivalences, and one-shot map probes with the static
// MeshModel produced by `fua-analyze`.
//
//===----------------------------------------------------------------------===//

#ifndef FUA_ANALYSIS_RUNTIMEPROFILE_H
#define FUA_ANALYSIS_RUNTIMEPROFILE_H

#include "FUA/Analysis/MeshDiscovery.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace fua {

struct RuntimeBoundObs {
  int64_t lb = 0;
  int64_t ub = 0;
  int64_t step = 1;
  int64_t trip = 0;
  uint64_t count = 0;
};

struct RuntimeCallCtxObs {
  uint64_t invocations = 0;
  uint64_t wallNs = 0;
  std::vector<std::string> stack;
};

struct RuntimeArgObs {
  uint64_t addrU64 = 0;
  std::string addrHex;
  int64_t totalElems = -1;
  int32_t elemBytes = 0;
  int32_t rank = 0;
  std::vector<int64_t> dims;
  uint64_t count = 0;
  uint64_t allocId = 0;
  uint64_t allocBaseU64 = 0;
  uint64_t allocBytes = 0;
  uint64_t allocOffset = 0;
};

struct RuntimeMapProbe {
  bool valid = false;
  int32_t rank = 0;
  int64_t count = 0;
  int64_t minVal = 0;
  int64_t maxVal = 0;
  bool hasNegative = false;
  bool hasZero = false;
  bool allUnique = false;
  bool isPermutation = false;
};

struct RuntimeArgRecord {
  int32_t slot = 0;
  std::string localExpr;
  std::string targetName;
  std::string targetKey;
  bool isMap = false;
  std::vector<RuntimeArgObs> observations;
  RuntimeMapProbe mapProbe;
};

struct RuntimeLoopRecord {
  int32_t loopIdx = -1;
  std::string loopId;
  std::string enclosingFunc;
  std::string relPath;
  int32_t sourceLine = 0;
  bool exercised = false;
  uint64_t invocations = 0;
  uint64_t totalIters = 0;
  int64_t minTrip = 0;
  int64_t maxTrip = 0;
  uint64_t wallNs = 0;
  uint64_t selfNs = 0; // excludes instrumented loops nested inside
  std::vector<RuntimeBoundObs> bounds;
  std::vector<RuntimeCallCtxObs> callContexts;
  std::vector<RuntimeArgRecord> args;
  std::optional<RuntimeCsrProbe> csr;
};

struct RuntimeProcRecord {
  int32_t procIdx = -1;
  std::string symName;
  std::string displayName;
  std::string relPath;
  int32_t sourceLine = 0;
  uint64_t invocations = 0;
  uint64_t wallNs = 0;
  uint64_t selfNs = 0;
};

struct RuntimeProfile {
  std::string sourcePath;
  std::string projectName;
  int mpiRank = 0;
  int interruptedBySignal = 0;
  uint64_t totalProgramWallNs = 0;
  uint64_t totalTrackedLoopWallNs = 0;
  int instrumentedLoops = 0;
  int exercisedLoops = 0;
  int instrumentedProcs = 0;
  int exercisedProcs = 0;
  std::vector<RuntimeLoopRecord> loops;
  std::vector<RuntimeProcRecord> procedures;
};

struct RuntimeLoopView {
  size_t profileIndex = 0; // same for all call contexts of one source loop
  bool exercised = false;
  uint64_t invocations = 0;
  uint64_t totalIters = 0;
  int64_t minTrip = 0;
  int64_t maxTrip = 0;
  double wallTimeMs = 0.0;
  double wallTimePct = 0.0;
  double selfTimeMs = 0.0;
  std::vector<RuntimeBoundObs> bounds;
  std::vector<RuntimeCallCtxObs> callContexts;
  std::vector<RuntimeArgRecord> args;
};

struct RuntimeAliasMember {
  std::string targetKey;
  std::string targetName;
  std::string localExpr;
  std::string enclosingFunc;
  std::string relation; // "exact_alias" | "slice_alias"
  uint64_t offsetBytes = 0;
  std::vector<int64_t> observedDims;
  int32_t elemBytes = 0;
  uint64_t hits = 0;
};

struct RuntimeAliasGroup {
  std::string groupId;
  uint64_t backingBaseU64 = 0;
  uint64_t backingBytes = 0;
  bool isMultiShapeScratch = false;
  std::vector<RuntimeAliasMember> members;
};

struct RuntimeMultiInstanceArray {
  std::string targetKey;
  std::string targetName;
  size_t distinctAddresses = 0;
  std::vector<int64_t> distinctEntitySizes;
};

struct RuntimeSetEquivalence {
  std::string groupId;
  std::vector<int64_t> observedSizes;
  std::vector<std::string> setSyms;
  std::vector<std::string> extentLabels;
  std::vector<std::string> loopIds;
  std::vector<std::string> arrayNames;
};

struct RuntimeMapObservation {
  std::string targetKey;
  std::string targetName;
  std::string loopId;
  RuntimeMapProbe probe;
  std::vector<std::string> matchingTargetSets;
};

// Program time split without double counting. Each source loop counts once,
// under the least favourable classification among its call contexts.
struct RuntimeCoverage {
  struct Bucket {
    std::string name;
    uint64_t selfNs = 0;
    size_t loops = 0;
  };
  std::vector<Bucket> buckets; // descending time
  uint64_t outsideLoopsNs = 0; // in instrumented procedures, outside any loop
  uint64_t unattributedNs = 0; // never inside an instrumented region
  uint64_t programNs = 0;
};

struct RuntimeFusionResult {
  RuntimeCoverage coverage;
  std::vector<std::string> exercisedProcs; // symbols
  bool loaded = false;
  std::string profilePath;
  int mpiRank = 0;
  int interruptedBySignal = 0;
  uint64_t totalProgramWallNs = 0;
  uint64_t totalTrackedLoopWallNs = 0;
  size_t matchedLoops = 0;
  size_t exercisedLoops = 0;
  size_t unexercisedLoops = 0;
  size_t totalDistinctBuffers = 0;

  // 1-to-1 parallel to `model.loops` (nullopt if loop was not instrumented)
  std::vector<std::optional<RuntimeLoopView>> loopViews;
  // 1-to-1 parallel to `model.loops` (true if confirmed exercised at runtime)
  std::vector<bool> exercisedMask;

  std::vector<RuntimeAliasGroup> aliasGroups;
  std::vector<RuntimeMultiInstanceArray> multiInstanceArrays;
  std::vector<RuntimeSetEquivalence> setEquivalences;
  std::vector<RuntimeMapObservation> mapObservations;
};

llvm::Expected<RuntimeProfile> loadRuntimeProfile(llvm::StringRef jsonPath);

RuntimeFusionResult fuseRuntimeProfile(const WholeProgram &wp,
                                       const MeshModel &model,
                                       const RuntimeProfile &profile);

} // namespace fua

#endif // FUA_ANALYSIS_RUNTIMEPROFILE_H

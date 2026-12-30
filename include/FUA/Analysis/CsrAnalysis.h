//===- CsrAnalysis.h - Row loops over neighbours: edge-loop feasibility -*- C++ -*-===//
//
// Finds `do i; do j = row(i), row(i+1)-1; k = col(j); ...` (and counted
// `do j = 1, cnt(i)`) loops and answers:
//   * is the row update a pure reduction, or a recurrence (Gauss-Seidel, ILU)?
//   * would an edge loop (each pair i-k visited once) save floating-point work?
//
// The second question is settled numerically. The inner body is interpreted
// for entry (i,k) and for entry (k,i) with fixed-seed pseudo-random data. A
// result that appears in both evaluations, up to sign, needs computing once
// per pair. This is evidence rather than proof, but a false match requires a
// coincidence to 11 digits in every trial.
//
//===----------------------------------------------------------------------===//

#ifndef FUA_ANALYSIS_CSRANALYSIS_H
#define FUA_ANALYSIS_CSRANALYSIS_H

#include "FUA/Analysis/HLFIRInventory.h"
#include "FUA/Analysis/LoopAccessAnalysis.h"

#include <optional>
#include <string>
#include <vector>

namespace fua {

struct CsrEntryArray {
  std::string name;
  std::string localExpr; // empty if it cannot be named at the loop
  int elemBytes = 0;
  // Relation a(i,k) vs a(k,i) assumed in the best case:
  // "symmetric" | "antisymmetric"
  std::string assumed = "symmetric";
  // From the runtime probe: "symmetric_exact" | "symmetric_roundoff" |
  // "antisymmetric_exact" | "antisymmetric_roundoff" | "unrelated" | ""
  std::string observed;
};

struct RuntimeCsrValue {
  int64_t index = -1; // into CsrLoopInfo::entryArrays
  int64_t samples = 0;
  int64_t symDiffE15 = 0; // largest relative |a-aT|, in units of 1e-15
  int64_t antiDiffE15 = 0;
};

struct RuntimeCsrProbe {
  int64_t samples = 0, rows = 0, entries = 0, minRow = 0, maxRow = 0;
  int64_t diagonal = 0, external = 0, duplicates = 0, unpaired = 0;
  std::vector<RuntimeCsrValue> values;
};

struct CsrLoopInfo {
  std::string funcSym;
  std::string funcDisplay;
  std::string sourceFile;
  unsigned outerLine = 0;
  unsigned innerLine = 0;
  mlir::Operation *outerOp = nullptr;
  mlir::Operation *innerOp = nullptr;

  // "offsets" | "start_end" | "counts", or "unmatched": reported as variable
  // arity, but not a row loop this analysis can take apart (see whyOther).
  std::string rowForm;
  std::string rowName, rowExpr;
  std::string colName, colExpr;
  // What the entries hold: "neighbor_ids" | "edge_ids" | "none"
  std::string entries = "none";

  // "gather"         row result is a sum over entries
  // "gather_extremum" ... a min/max over entries
  // "pair_scatter"   updates both ends: an edge loop stored in CSR form
  // "entry_update"   writes one value per entry
  // "recurrence"     reads neighbours that the same sweep updates
  // "other"
  std::string kind = "other";
  std::string whyOther;
  bool orderGuard = false; // tests k > i or k < i
  bool selfGuard = false;  // tests k == i or k /= i
  bool needsRowTemp = false; // scalar accumulator used after the inner loop

  bool evaluated = false; // the numeric comparison below was possible
  std::string whyNotEvaluated;
  // Contribution of (k,i) relative to (i,k), entry arrays taken as `assumed`.
  std::string pairSymmetry = "none"; // "symmetric" | "antisymmetric" | "none"
  double flopsPerEntry = 0;       // row loop
  double flopsPerPairGeneral = 0; // edge loop, unrelated a(i,k) and a(k,i)
  double flopsPerPairAssumed = 0; // edge loop, entry arrays as `assumed`
  std::vector<CsrEntryArray> entryArrays;
  std::vector<std::string> writtenEntryArrays; // short names

  // "edge_loop_saves_flops"             whatever the entry values
  // "edge_loop_saves_flops_if_values"   if entry arrays are as `assumed`
  // "edge_loop_same_flops"
  // "entry_loop"                        plain loop over entries, no races
  // "already_edge_loop"
  // "keep_in_solver"                    recurrence
  // "inspect"
  // With a profile also "edge_loop_saves_flops_observed": the entry arrays
  // were as `assumed` whenever they were sampled.
  std::string verdict = "inspect";

  // From an instrumented run.
  bool exercised = false;
  uint64_t invocations = 0;
  double selfMs = 0;
  std::optional<RuntimeCsrProbe> probe;
};

std::vector<CsrLoopInfo> analyzeCsrLoops(const FunctionInventory &inv);

// Entry for a variable-arity loop that analyzeCsrLoops did not match. The
// reason contains no names from the code.
CsrLoopInfo describeUnmatchedCsrLoop(const AnalyzedLoop &outer,
                                     const AnalyzedLoop::VariableArityLoop &v);

} // namespace fua

#endif // FUA_ANALYSIS_CSRANALYSIS_H

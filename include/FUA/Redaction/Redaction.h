//===- Redaction.h - Zero-leak MLIR anonymizer & diagnostic bundle auditor -*- C++ -*-===//

#ifndef FUA_REDACTION_REDACTION_H
#define FUA_REDACTION_REDACTION_H

#include "FUA/Analysis/MeshDiscovery.h"
#include "llvm/Support/Error.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"

#include <string>
#include <unordered_set>
#include <vector>

namespace fua {

struct AnonymizeOptions {
  bool scrubFloatConstants = true;
  bool scrubLargeIntConstants = true;
  bool scrubStringLiterals = true;
  bool stripModuleMetadata = true;
  bool pruneUnusedRecordFields = false;
};

// Anonymize an MLIR ModuleOp in place (renaming all symbols, derived types,
// fields, uniq_name/bindc_name attrs, locations, string literals, and
// non-structural numeric constants while keeping valid verifiable MLIR).
void anonymizeModuleInPlace(mlir::ModuleOp mod,
                            const AnonymizeOptions &opts = {});

// Extract a minimal standalone anonymized reproducer ModuleOp containing
// `targetFn` (and declaration stubs for referenced globals/callees).
mlir::OwningOpRef<mlir::ModuleOp>
extractMinimalAnonymizedReproducer(mlir::func::FuncOp targetFn,
                                   const WholeProgram &wp,
                                   mlir::MLIRContext &anonCtx,
                                   const AnonymizeOptions &opts = {});

struct LeakFinding {
  std::string file;
  size_t lineNumber = 0;
  std::string leakedToken;
  std::string reason; // "forbidden_symbol" | "mangled_prefix" | "path_leak" | "not_anonymized"
};

struct RedactionAuditResult {
  bool passed = false;
  size_t bytesScanned = 0;
  size_t filesScanned = 0;
  std::vector<LeakFinding> findings;
};

struct ForbiddenLexicon {
  std::unordered_set<std::string> tokens; // lowercased forbidden tokens
};

// Build the complete forbidden-token lexicon from a WholeProgram (all source paths,
// filenames, module/function/variable/type/field names, and string literals).
ForbiddenLexicon buildForbiddenLexicon(const WholeProgram &wp);

// Audit arbitrary text against the forbidden lexicon + structural leak invariants
// (zero _QM/_QP/_QF/_QQclX prefixes, zero absolute host paths / .f90 filenames).
void auditTextForLeaks(llvm::StringRef content, llvm::StringRef label,
                       const ForbiddenLexicon &lexicon,
                       RedactionAuditResult &result);

struct RedactedBundleOptions {
  size_t maxReproducers = 15;
  bool verifyRedaction = true;
  bool verifyReproducers = true;
};

struct RedactedBundleSummary {
  size_t totalClusters = 0;
  size_t reproducersEmitted = 0;
  size_t reproducersVerified = 0;
  RedactionAuditResult audit;
  std::string bundleMarkdownPath;
  std::vector<std::string> reproducerPaths;
};

// Generate the complete zero-leak LLM diagnostic bundle in `outDir`:
//   - llm_diagnostics_bundle.md
//   - reproducers/repro_001_<CODE>.anon.mlir ...
// If verifyRedaction is true and ANY leak is found, deletes generated files and
// returns an error naming the leaked token locally.
llvm::Expected<RedactedBundleSummary>
exportRedactedDiagnosticBundle(const WholeProgram &wp,
                               const WholeProgramAnalysisResult &wpRes,
                               const MeshModel &model,
                               llvm::StringRef outDir,
                               const RedactedBundleOptions &opts = {});

// Register `--fua-anonymize` pass in fua-opt for Lit testing.
void registerFUAAnonymizePass();

} // namespace fua

#endif // FUA_REDACTION_REDACTION_H

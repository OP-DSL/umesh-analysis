//===- DiagnosticCodes.h - Canonical OP2 conformance diagnostics -*- C++ -*-===//

#ifndef FUA_ANALYSIS_DIAGNOSTICCODES_H
#define FUA_ANALYSIS_DIAGNOSTICCODES_H

#include "llvm/ADT/StringRef.h"

namespace fua {

enum class DiagnosticSeverity { Info, Warning, Error };

inline llvm::StringRef severityToString(DiagnosticSeverity sev) {
  switch (sev) {
  case DiagnosticSeverity::Info:
    return "info";
  case DiagnosticSeverity::Warning:
    return "warning";
  case DiagnosticSeverity::Error:
    return "error";
  }
  return "info";
}

// Canonical diagnostic code constants shared across op2map MLIR attributes,
// JSON/Markdown codebase reports, and zero-leak redacted diagnostic bundles.
namespace diag {

// Indirection & arity
inline constexpr const char *E_DOUBLE_INDIRECTION = "E_DOUBLE_INDIRECTION";
inline constexpr const char *E_DOUBLE_INDIRECTION_PERMUTATION =
    "E_DOUBLE_INDIRECTION_PERMUTATION";
inline constexpr const char *E_VARIABLE_ARITY_CSR = "E_VARIABLE_ARITY_CSR";
inline constexpr const char *E_LINKED_LIST_TRAVERSAL =
    "E_LINKED_LIST_TRAVERSAL";
inline constexpr const char *E_SIGNED_DUAL_PURPOSE_MAP =
    "E_SIGNED_DUAL_PURPOSE_MAP";
inline constexpr const char *E_RUNTIME_COMPONENT_INDEX =
    "E_RUNTIME_COMPONENT_INDEX";
inline constexpr const char *E_MAP_SET_MISMATCH = "E_MAP_SET_MISMATCH";

// Access & dependence
inline constexpr const char *E_INDIRECT_RW_CONFLICT = "E_INDIRECT_RW_CONFLICT";
inline constexpr const char *E_INDIRECT_WRITE_CONFLICT =
    "E_INDIRECT_WRITE_CONFLICT";
inline constexpr const char *E_PERMUTATION_INDIRECT_WRITE =
    "E_PERMUTATION_INDIRECT_WRITE";
inline constexpr const char *E_LOOP_CARRIED_DEP = "E_LOOP_CARRIED_DEP";
inline constexpr const char *E_ARGMIN_ARGMAX_REDUCTION =
    "E_ARGMIN_ARGMAX_REDUCTION";
inline constexpr const char *E_STENCIL_SHIFTED_INDEX =
    "E_STENCIL_SHIFTED_INDEX";
inline constexpr const char *E_NON_AFFINE_INDEX = "E_NON_AFFINE_INDEX";
inline constexpr const char *E_INVERTED_ARITY_OUTER_LOOP =
    "E_INVERTED_ARITY_OUTER_LOOP";
inline constexpr const char *E_DYNAMIC_SET_ITERATION =
    "E_DYNAMIC_SET_ITERATION";
inline constexpr const char *W_AMBIGUOUS_LOOP_NEST = "W_AMBIGUOUS_LOOP_NEST";

// Control flow & side effects
inline constexpr const char *E_DYNAMIC_ALLOC_IN_LOOP =
    "E_DYNAMIC_ALLOC_IN_LOOP";
inline constexpr const char *E_IO_IN_LOOP = "E_IO_IN_LOOP";
inline constexpr const char *W_CONSOLE_IO_IN_LOOP = "W_CONSOLE_IO_IN_LOOP";
inline constexpr const char *E_MPI_IN_LOOP = "E_MPI_IN_LOOP";
inline constexpr const char *E_EARLY_EXIT_OR_RETURN = "E_EARLY_EXIT_OR_RETURN";
inline constexpr const char *E_UNSTRUCTURED_CFG_GOTO =
    "E_UNSTRUCTURED_CFG_GOTO";
inline constexpr const char *E_INDIRECT_PROC_PTR_CALL =
    "E_INDIRECT_PROC_PTR_CALL";
inline constexpr const char *E_RECURSION = "E_RECURSION";
inline constexpr const char *E_GLOBAL_STATE_MUTATION =
    "E_GLOBAL_STATE_MUTATION";

// Underdefined / analysis bailouts
inline constexpr const char *E_UNDERDEFINED_LOOP_BOUND =
    "E_UNDERDEFINED_LOOP_BOUND";
inline constexpr const char *E_UNDERDEFINED_INDEX_EXPR =
    "E_UNDERDEFINED_INDEX_EXPR";
inline constexpr const char *E_UNDERDEFINED_BASE_ARRAY =
    "E_UNDERDEFINED_BASE_ARRAY";
inline constexpr const char *E_UNRESOLVED_CALLEE = "E_UNRESOLVED_CALLEE";
inline constexpr const char *E_SHAPE_ERASURE_UNRESOLVED =
    "E_SHAPE_ERASURE_UNRESOLVED";
inline constexpr const char *E_UNSUPPORTED_HLFIR_OP = "E_UNSUPPORTED_HLFIR_OP";
inline constexpr const char *E_FRONTEND_FLANG_ERROR = "E_FRONTEND_FLANG_ERROR";

// Data & off-loop anomalies
inline constexpr const char *E_SCRATCH_SET_ALIAS_CONFLICT =
    "E_SCRATCH_SET_ALIAS_CONFLICT";
inline constexpr const char *E_SCRATCH_RANK_REINTERPRET =
    "E_SCRATCH_RANK_REINTERPRET";
inline constexpr const char *E_OFF_LOOP_SCALAR_ACCESS =
    "E_OFF_LOOP_SCALAR_ACCESS";
inline constexpr const char *E_OFF_LOOP_WHOLE_ARRAY = "E_OFF_LOOP_WHOLE_ARRAY";
inline constexpr const char *E_OFF_LOOP_HALO_EXCHANGE =
    "E_OFF_LOOP_HALO_EXCHANGE";
inline constexpr const char *E_OFF_LOOP_REALLOC = "E_OFF_LOOP_REALLOC";
inline constexpr const char *E_OFF_LOOP_IO = "E_OFF_LOOP_IO";

} // namespace diag
} // namespace fua

#endif // FUA_ANALYSIS_DIAGNOSTICCODES_H

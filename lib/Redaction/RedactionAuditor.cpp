//===- RedactionAuditor.cpp - Zero-leak audit & diagnostic bundle export --===//

#include "FUA/Analysis/LoopAccessAnalysis.h"
#include "FUA/Dialect/Dialects.h"
#include "FUA/Redaction/Redaction.h"

#include "llvm/Support/FileSystem.h"
#include "llvm/Support/PrettyStackTrace.h"
#include "llvm/Support/raw_ostream.h"
#include "mlir/IR/Verifier.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>

namespace fua {

namespace {

// Strict allowlist of MLIR/FIR/HLFIR/LLVM/op2map syntax keywords and generic
// English diagnostic terms that may legitimately appear in anonymized bundles.
const std::unordered_set<std::string> &getSyntaxAllowlist() {
  static const std::unordered_set<std::string> kAllow = {
      // Dialects & MLIR core
      "module", "func", "return", "call", "index", "none", "void", "true",
      "false", "dense", "tensor", "vector", "memref", "array", "type", "attr",
      "attrs", "private", "public", "constant", "attributes", "loc",
      "arith", "math", "llvm", "dlti", "hlfir", "op2map", "umesh",
      // Ops & attributes
      "addf", "addi", "subf", "subi", "mulf", "muli", "divf", "divsi", "divui",
      "remsi", "remui", "negf", "cmpf", "cmpi", "select", "extsi", "extui",
      "trunci", "sitofp", "fptosi", "bitcast", "index_cast", "minimumf",
      "maximumf", "minnumf", "maxnumf", "minsi", "maxsi", "absi", "absf",
      "sqrt", "powf", "fpowi", "copysign", "fastmath", "contract", "overflow",
      "declare", "designate", "assign", "elemental", "where", "yield",
      "yield_element", "copy_in", "copy_out", "associate", "end_associate",
      "destroy", "no_reassoc", "as_expr", "concat", "char_trim", "product",
      "minval", "maxval", "count", "shape", "shape_shift", "shift", "slice",
      "do_loop", "unordered", "iter_args", "step", "result", "store", "load",
      "alloca", "allocmem", "freemem", "embox", "rebox", "emboxchar",
      "unboxchar", "box_addr", "box_dims", "box_elesize", "boxchar",
      "boxproc", "convert", "address_of", "global", "has_value", "zero_bits",
      "absent", "coordinate_of", "string_lit", "dummy_scope", "dscope",
      "select_case", "select_rank", "select_type", "point", "closed",
      "interval",
      "heap", "char", "logical", "complex", "llvm_ptr", "cond_br", "switch",
      "uniq_name", "bindc_name", "fortran_attrs", "intent_in", "intent_out",
      "intent_inout", "allocatable", "pointer", "target", "parameter",
      "optional", "contiguous", "value", "read_only", "adapt", "valuebyref",
      "move", "typeparams", "alignment", "linkonce_odr", "internal", "external",
      "default", "reassoc", "nnan", "ninf", "nsz", "arcp", "afn",
      // Generic diagnostic/report words (never codebase-specific!)
      "unit", "file", "line", "pass", "code", "detail", "summary", "severity",
      "warning", "error", "info", "count", "total", "failed", "succeeded",
      "units", "loops", "loop", "sets", "maps", "dats", "kind", "mode",
      "read", "write", "unknown", "depth", "cols", "comp", "static", "runtime",
      "dynamic", "global", "local", "scalar", "fixed_arity", "permutation",
      "linked_list", "csr_variable_arity", "subset_filter", "op2_conformant",
      "op2_near_miss", "non_op2", "underdefined", "non_mesh", "do_loop",
      "cfg_loop", "whole_array", "array_reduction", "reproducer", "reproducers",
      "cluster", "clusters", "diagnostic", "diagnostics", "bundle", "redacted",
      "anonymized", "verified", "flang", "mlir", "version", "telemetry",
      "histogram", "histograms", "occurrences", "opcode", "opcodes",
      "frontend", "sanitized", "templates", "path", "symbol", "symbols",
      "extracted", "isolated", "analysis", "tool", "report", "safe", "zero",
      "leaks", "audit", "passed", "table", "section", "markdown", "size",
      "data", "time", "step", "index", "bound", "bounds", "flag", "work",
      "mask", "temp", "next", "prev", "node", "edge", "cell", "face", "mesh",
      "array", "field", "struct", "record", "block", "region", "entry",
      "exit", "return", "else", "then", "while", "goto", "alloc", "dealloc",
      "realloc", "rank", "dims", "shape", "order", "base", "from", "with",
      "into", "over", "each", "only", "none", "both", "some", "that", "this",
      "when", "have", "been", "were", "will", "note", "notes", "hint", "hints",
      "expected", "declared", "explicit", "implicit", "reference", "procedure",
      "interface", "distinct", "numbers", "dummy", "arguments", "entity",
      "declarations", "semantic", "parse", "syntax", "found", "derived",
      "cannot", "like", "function", "subroutine", "module", "statement",
      "expression", "variable", "constant", "integer", "real", "double",
      "precision", "character", "must", "type", "types", "string", "strings",
      "literal", "literals", "stripped", "context", "dependent", "confirmed",
      "inline", "locally", "reproduce", "pointers", "aliases", "resolved",
      "discovered", "breakdown", "environment", "proprietary", "filenames",
      "directory", "paths", "identifiers", "names", "structural", "constants",
      "have", "been", "all", "and", "the", "for", "are", "not", "via", "any",
      "yes", "no", "metric", "value", "defined", "procedures", "off",
      "accesses", "analyzed", "contexts", "classification", "template",
      "minimal", "redactionauditor", "fortran_umesh_analyzer", "fortran",
      "analyzer", "fua_opt",
      "fua_loop_analysis", "anon", "repro", "unit_0001", "file", "files",
      "llvm_diagnostics_bundle", "llm_diagnostics_bundle", "version",
      "clobber", "strict", "zero_leak", "target", "triple", "data_layout",
      "defaultkind", "relocation_model", "endianness", "mangling_mode",
      "legal_int_widths", "stack_alignment", "x86_64", "unknown", "linux",
      "gnu", "little", "fast", "nsw", "nuw", "exact", "inbounds", "undef",
      "poison", "switch", "case", "br", "cond", "pred", "succ", "true",
      "false", "olt", "ole", "ogt", "oge", "oeq", "one", "ult", "ule", "ugt",
      "uge", "ueq", "une", "slt", "sle", "sgt", "sge", "eq", "ne", "ordered",
      "unordered", "byval", "sret", "nocapture", "readonly", "writeonly",
      "noalias", "nonnull", "signext", "zeroext", "internal_name", "bindc",
      "dummy", "scope", "var_attrs", "proc_attrs", "fir_type", "hlfir_expr",
      "alloc", "dealloc", "move_alloc", "box_type", "shape_type", "slice_type",
      "kind", "rank", "dims", "lower", "upper", "extent", "stride", "offset",
      "shift", "origin", "index_type", "char_type", "ref_type", "ptr_type",
      "heap_type", "array_type", "record_type", "sequence", "packed",
      "field", "fields", "component", "components", "is_triplet", "ordered",
      "unordered", "reduction", "reductions", "direct", "indirect", "access",
      "iterate", "catalog", "entity", "entities", "topology", "descriptor",
      "off_loop_access", "inferred", "confidence", "parent", "subset",
      "subsets", "halo", "halos", "owned", "ghost", "ghosts", "core",
      "scratch", "conflict", "conflicts", "alias", "group", "storage",
      "module_global", "derived_component", "handle_slot", "local_alloc",
      "arity", "arity_major", "entity_major", "csr", "fixed", "variable",
      "signed", "dual", "purpose", "sentinel", "permutation", "bijection",
      "argmin", "argmax", "carried", "dependence", "stencil", "shifted",
      "affine", "inverted", "outer", "inner", "early", "unstructured",
      "unresolved", "callee", "callees", "unsupported", "frontend",
      "extraction", "erasure", "reinterpret", "reinterpretation", "off_loop",
      "whole", "exchange", "transfer", "registration", "accessor", "single",
      "element", "multi", "material", "region", "regions", "materials",
      "nodes", "cells", "edges", "faces", "vertices", "elements", "quad",
      "tetrahedra", "triangles", "mixed", "active", "capacity", "buffer",
      "buffers", "handle", "handles", "table", "pointer", "pointers",
      "allocatable", "allocatables", "assumed", "explicit", "implicit",
      "contiguous", "volatile", "optional", "pure", "recursive", "elemental",
      "private", "public", "save", "common", "equivalence", "namelist",
      "include", "contains", "submodule", "interface", "generic", "operator",
      "assignment", "class", "extends", "abstract", "deferred", "nopass",
      "pass", "final", "block", "associate", "concurrent", "forall", "where",
      "elsewhere", "select", "cycle", "stop", "error_stop", "print", "open",
      "close", "inquire", "rewind", "backspace", "endfile", "flush", "wait",
      "format", "namelist", "data", "dimension", "intent", "intrinsic",
      "non_intrinsic", "only", "external", "value", "asynchronous", "bind",
      "protected", "codimension", "contiguous", "target", "parameter",
      "logical", "complex", "character", "integer", "real", "double",
      "precision", "kind", "len", "stat", "errmsg", "source", "mold",
      "iostat", "iomsg", "unit", "fmt", "nml", "rec", "pos", "advance",
      "access", "action", "blank", "delim", "direct", "encoding", "form",
      "pad", "position", "round", "sign", "status", "exist", "opened",
      "number", "named", "name", "sequential", "formatted", "unformatted",
      "recl", "nextrec", "size", "pending", "stream", "convert", "decimal",
      // Diagnostic codes themselves
      "e_double_indirection", "e_double_indirection_permutation",
      "e_variable_arity_csr", "e_linked_list_traversal",
      "e_signed_dual_purpose_map", "e_runtime_component_index",
      "e_map_set_mismatch", "e_indirect_rw_conflict",
      "e_indirect_write_conflict", "e_permutation_indirect_write",
      "e_loop_carried_dep",
      "e_argmin_argmax_reduction", "e_stencil_shifted_index",
      "e_non_affine_index", "e_inverted_arity_outer_loop",
      "e_dynamic_set_iteration", "e_dynamic_alloc_in_loop", "e_io_in_loop",
      "w_console_io_in_loop", "e_mpi_in_loop", "e_early_exit_or_return",
      "e_unstructured_cfg_goto",
      "e_indirect_proc_ptr_call", "e_recursion", "e_global_state_mutation",
      "e_underdefined_loop_bound", "e_underdefined_index_expr",
      "e_underdefined_base_array", "e_unresolved_callee",
      "e_shape_erasure_unresolved", "e_unsupported_hlfir_op",
      "e_frontend_flang_error", "e_scratch_set_alias_conflict",
      "e_scratch_rank_reinterpret", "e_off_loop_scalar_access",
      "e_off_loop_whole_array", "e_off_loop_halo_exchange",
      "e_off_loop_realloc", "e_off_loop_io",
      // Sanitizer placeholder/template tokens emitted by fua_extract::sanitize_flang_message
      "text", "directive", "truncated"
  };
  return kAllow;
}

void addForbiddenToken(llvm::StringRef raw, ForbiddenLexicon &lex) {
  const auto &allow = getSyntaxAllowlist();
  // Split into identifier-like runs [A-Za-z0-9_]+
  size_t i = 0;
  while (i < raw.size()) {
    while (i < raw.size() &&
           !std::isalnum(static_cast<unsigned char>(raw[i])) && raw[i] != '_')
      ++i;
    size_t start = i;
    while (i < raw.size() &&
           (std::isalnum(static_cast<unsigned char>(raw[i])) || raw[i] == '_'))
      ++i;
    if (i > start) {
      std::string tok = raw.slice(start, i).lower();
      // Ignore pure numbers, synthetic MLIR arg names (arg0, arg1, ...),
      // very short tokens (<4 chars), synthetic anon IDs (fn_0001, v_0001, T_0001),
      // _Fortran runtime names, and syntax allowlist keywords.
      if (tok.size() < 4)
        continue;
      if (tok.rfind("arg", 0) == 0 && tok.size() > 3 &&
          std::all_of(tok.begin() + 3, tok.end(), [](char c) {
            return std::isdigit(static_cast<unsigned char>(c));
          }))
        continue;
      bool allDigits =
          std::all_of(tok.begin(), tok.end(), [](char c) {
            return std::isdigit(static_cast<unsigned char>(c)) || c == '_';
          });
      if (allDigits)
        continue;
      if (tok.rfind("_fortran", 0) == 0 || tok.rfind("fortran", 0) == 0 ||
          tok.rfind("iso_c_", 0) == 0 || tok.rfind("iso_fortran", 0) == 0 ||
          tok.rfind("__fortran", 0) == 0 || tok.rfind("__builtin", 0) == 0 ||
          tok.rfind("__address", 0) == 0)
        continue;
      if (allow.count(tok))
        continue;
      lex.tokens.insert(std::move(tok));
    }
  }
}

void collectRecordTypeNames(mlir::Type rootTy, ForbiddenLexicon &lex,
                            std::unordered_set<const void *> &visited) {
  if (!rootTy)
    return;
  llvm::SmallVector<mlir::Type, 32> worklist;
  worklist.push_back(rootTy);
  while (!worklist.empty()) {
    mlir::Type ty = worklist.pop_back_val();
    if (!ty || !visited.insert(ty.getAsOpaquePointer()).second)
      continue;
    if (auto rec = llvm::dyn_cast<fir::RecordType>(ty)) {
      std::string rn = rec.getName().str();
      if (rn.find("__fortran_builtins") == std::string::npos) {
        addForbiddenToken(rn, lex);
        addForbiddenToken(demangleFlangSymbol(rn), lex);
        for (const auto &[fname, fty] : rec.getTypeList()) {
          addForbiddenToken(fname, lex);
          if (fty)
            worklist.push_back(fty);
        }
      }
      continue;
    }
    // Push only immediate child types (PreOrder + skip prevents recursive descent).
    ty.walk<mlir::WalkOrder::PreOrder>([&](mlir::Type sub) -> mlir::WalkResult {
      if (sub == ty)
        return mlir::WalkResult::advance();
      if (sub)
        worklist.push_back(sub);
      return mlir::WalkResult::skip();
    });
  }
}

} // namespace

ForbiddenLexicon buildForbiddenLexicon(const WholeProgram &wp) {
  ForbiddenLexicon lex;

  addForbiddenToken(wp.manifest.projectName, lex);
  // Path segments from sourceRoot and all unit paths!
  for (const auto &u : wp.units) {
    std::filesystem::path p(u.meta.sourcePath);
    addForbiddenToken(p.stem().string(), lex);
    for (const auto &part : p) {
      std::string ps = part.string();
      if (ps != "/" && ps != "home" && ps != "usr" && ps != "tmp" &&
          ps != "src" && ps != "lib" && ps != "bin" && ps != "build")
        addForbiddenToken(ps, lex);
    }
    for (const auto &m : u.meta.modulesDefined)
      addForbiddenToken(m, lex);
    for (const auto &m : u.meta.modulesUsed)
      addForbiddenToken(m, lex);
    // Units that failed Flang extraction have no HLFIR, so their identifiers are not
    // reachable via funcBySymbol/globalBySymbol below. Their sanitized frontend
    // errors ARE exported, so cover them with fua-extract's source-level scan.
    for (const auto &n : u.meta.declaredNames)
      addForbiddenToken(n, lex);
  }

  std::unordered_set<const void *> visitedTypes;
  for (const auto &[sym, inv] : wp.funcBySymbol) {
    addForbiddenToken(sym, lex);
    addForbiddenToken(inv->displayName, lex);
    // Name of the main program (its symbol is always _QQmain) or bind(C) name.
    if (inv->funcOp)
      if (auto bn = inv->funcOp->getAttrOfType<mlir::StringAttr>(
              "fir.bindc_name"))
        addForbiddenToken(bn.getValue(), lex);
    for (const auto &v : inv->vars) {
      addForbiddenToken(v.uniqName, lex);
      addForbiddenToken(v.shortName, lex);
      if (v.typeInfo.elementType)
        collectRecordTypeNames(v.typeInfo.elementType, lex, visitedTypes);
      if (v.hlfirBase)
        collectRecordTypeNames(v.hlfirBase.getType(), lex, visitedTypes);
    }
  }
  for (const auto &[sym, gVal] : wp.globalBySymbol) {
    fir::GlobalOp g = gVal;
    if (!llvm::StringRef(sym).starts_with("_QMiso_")) {
      addForbiddenToken(sym, lex);
      addForbiddenToken(demangleFlangSymbol(sym), lex);
      addForbiddenToken(extractShortVarName(sym), lex);
    }
    collectRecordTypeNames(g.getType(), lex, visitedTypes);
  }

  return lex;
}

namespace {
/// `v_0012` for prefix "v_".
bool isSyntheticId(llvm::StringRef s, llvm::StringRef prefix) {
  return s.consume_front(prefix) && !s.empty() &&
         llvm::all_of(s, [](char c) { return llvm::isDigit(c); });
}

bool isSyntheticSymbol(llvm::StringRef s) {
  return s.starts_with("_Fortran") || s.starts_with("llvm.") || s == "malloc" ||
         s == "free" ||
         llvm::any_of(llvm::ArrayRef<llvm::StringRef>{"fn_", "ext_", "glb_",
                                                      "str_", "sym_", "meth_"},
                      [&](llvm::StringRef p) { return isSyntheticId(s, p); });
}

/// Every symbol and variable name in a reproducer must be one the anonymizer
/// generated. Unlike the lexicon, this does not need to know the original name.
void auditReproducerNames(llvm::StringRef line, size_t ln,
                          llvm::StringRef label, RedactionAuditResult &result) {
  auto report = [&](llvm::StringRef name) {
    result.findings.push_back(
        {label.str(), ln, name.str(), "not_anonymized"});
  };
  for (size_t at = line.find('@'); at != llvm::StringRef::npos;
       at = line.find('@', at + 1)) {
    llvm::StringRef name = line.drop_front(at + 1);
    if (name.consume_front("\""))
      name = name.take_until([](char c) { return c == '"'; });
    else
      name = name.take_while([](char c) {
        return llvm::isAlnum(c) || c == '_' || c == '$' || c == '.' || c == '-';
      });
    if (!isSyntheticSymbol(name))
      report(name);
  }
  // Matches `fir.bindc_name` as well.
  for (llvm::StringRef key : {"bindc_name = \"", "uniq_name = \""}) {
    for (size_t at = line.find(key); at != llvm::StringRef::npos;
         at = line.find(key, at + 1)) {
      llvm::StringRef name = line.drop_front(at + key.size()).take_until([](char c) {
        return c == '"';
      });
      if (!isSyntheticId(name, "v_") && !name.starts_with(".tmp"))
        report(name);
    }
  }
}
} // namespace

void auditTextForLeaks(llvm::StringRef content, llvm::StringRef label,
                       const ForbiddenLexicon &lexicon,
                       RedactionAuditResult &result) {
  result.filesScanned++;
  result.bytesScanned += content.size();

  llvm::SmallVector<llvm::StringRef> lines;
  content.split(lines, '\n');

  for (size_t lineIdx = 0; lineIdx < lines.size(); ++lineIdx) {
    llvm::StringRef line = lines[lineIdx];
    size_t ln = lineIdx + 1;

    // Invariant 1: ZERO raw Flang mangled prefixes (_QM, _QP, _QF, _QQclX)
    for (const char *prefix : {"_QM", "_QP", "_QF", "_QQclX"}) {
      if (line.contains(prefix)) {
        result.findings.push_back(
            {label.str(), ln, prefix, "mangled_prefix"});
      }
    }

    // Invariant 2: ZERO absolute paths or Fortran file extensions
    for (const char *pat : {"/home/", "/Users/", "/opt/", ".f90", ".F90",
                            ".f95", ".F95", ".f03", ".f08"}) {
      if (line.contains(pat)) {
        result.findings.push_back({label.str(), ln, pat, "path_leak"});
      }
    }

    if (label.starts_with("reproducers/"))
      auditReproducerNames(line, ln, label, result);

    // Invariant 3: Tokenize line and check every identifier against forbidden lexicon!
    size_t i = 0;
    while (i < line.size()) {
      while (i < line.size() &&
             !std::isalnum(static_cast<unsigned char>(line[i])) &&
             line[i] != '_')
        ++i;
      size_t start = i;
      while (i < line.size() &&
             (std::isalnum(static_cast<unsigned char>(line[i])) ||
              line[i] == '_'))
        ++i;
      if (i > start) {
        std::string tok = line.slice(start, i).lower();
        if (tok.size() >= 4 && lexicon.tokens.count(tok)) {
          result.findings.push_back(
              {label.str(), ln, tok, "forbidden_symbol"});
        }
      }
    }
  }
}

llvm::Expected<RedactedBundleSummary>
exportRedactedDiagnosticBundle(const WholeProgram &wp,
                               const WholeProgramAnalysisResult &wpRes,
                               const MeshModel &model, llvm::StringRef outDir,
                               const RedactedBundleOptions &opts) {
  RedactedBundleSummary summary;
  std::filesystem::path baseDir(outDir.str());
  std::filesystem::path reproDir = baseDir / "reproducers";
  std::filesystem::create_directories(reproDir);

  ForbiddenLexicon lexicon = buildForbiddenLexicon(wp);

  // 1. Collect failure clusters (prioritizing underdefined, unsupported ops, unresolved callees,
  //    then near-miss & non-op2 patterns).
  struct Cluster {
    std::string code;
    std::string opKind;
    std::string loopKind;
    int priority = 0; // higher = more important for debugging the tool
    int count = 0;
    std::string sampleFuncSym;
    std::string sampleLoopCls;
  };
  std::map<std::string, Cluster> clusters;

  auto issuePriority = [](llvm::StringRef code) -> int {
    if (code == diag::E_UNSUPPORTED_HLFIR_OP ||
        code == diag::E_UNDERDEFINED_INDEX_EXPR ||
        code == diag::E_UNDERDEFINED_LOOP_BOUND ||
        code == diag::E_UNDERDEFINED_BASE_ARRAY ||
        code == diag::E_SHAPE_ERASURE_UNRESOLVED)
      return 100;
    if (code == diag::E_UNRESOLVED_CALLEE ||
        code == diag::E_NON_AFFINE_INDEX)
      return 80;
    if (code == diag::E_DOUBLE_INDIRECTION_PERMUTATION ||
        code == diag::E_ARGMIN_ARGMAX_REDUCTION ||
        code == diag::E_RUNTIME_COMPONENT_INDEX)
      return 60;
    return 40;
  };

  for (const auto &lp : model.loops) {
    for (const auto &iss : lp.issues) {
      // Benign console-print warnings on OP2-conformant loops are not failure clusters.
      if (iss.code == diag::W_CONSOLE_IO_IN_LOOP)
        continue;
      std::string key = iss.code + "|" + iss.opKind + "|" + lp.loopKind;
      auto &c = clusters[key];
      if (c.count == 0) {
        c.code = iss.code;
        c.opKind = iss.opKind;
        c.loopKind = lp.loopKind;
        c.priority = issuePriority(iss.code);
        c.sampleFuncSym = lp.enclosingFuncSym;
        c.sampleLoopCls =
            mlir::op2map::stringifyLoopClassification(lp.classification).str();
      }
      c.count++;
    }
  }

  // Sort clusters by priority desc, then count desc.
  std::vector<Cluster> ranked;
  for (const auto &[_, c] : clusters)
    ranked.push_back(c);
  std::sort(ranked.begin(), ranked.end(), [](const Cluster &a, const Cluster &b) {
    if (a.priority != b.priority)
      return a.priority > b.priority;
    return a.count > b.count;
  });
  summary.totalClusters = ranked.size();

  // 2. Generate minimal anonymized .anon.mlir reproducers for top clusters!
  struct EmittedReproInfo {
    std::string filename;
    std::string code;
    std::string opKind;
    std::string loopKind;
    int count = 0;
    bool mlirVerified = false;
    bool reproTriggered = false;
    std::string content;
  };
  std::vector<EmittedReproInfo> emittedRepros;
  std::set<std::string> emittedFuncs;

  for (const auto &c : ranked) {
    if (emittedRepros.size() >= opts.maxReproducers)
      break;
    auto fIt = wp.funcBySymbol.find(c.sampleFuncSym);
    if (fIt == wp.funcBySymbol.end() || fIt->second->isDeclaration)
      continue;
    if (!emittedFuncs.insert(c.sampleFuncSym).second)
      continue;

    mlir::func::FuncOp origFn = fIt->second->funcOp;
    llvm::PrettyStackTraceFormat traceRepro(
        "Exporting anonymized reproducer #%zu (%s)", emittedRepros.size() + 1,
        c.code.c_str());
    mlir::DialectRegistry anonReg;
    registerAllFUADialects(anonReg);
    mlir::MLIRContext isolatedCtx(anonReg);
    isolatedCtx.allowUnregisteredDialects();
    AnonymizeOptions reproAnonOpts;
    reproAnonOpts.pruneUnusedRecordFields = true;
    auto reproMod = extractMinimalAnonymizedReproducer(
        origFn, wp, isolatedCtx, reproAnonOpts);

    bool okVerify = mlir::succeeded(mlir::verify(*reproMod));

    // Optionally re-run intraprocedural LoopAccessAnalysis on the anonymized reproducer
    // to verify it reproduces the diagnostic code cleanly!
    bool triggered = false;
    if (okVerify && opts.verifyReproducers) {
      for (mlir::func::FuncOp afn : reproMod->getOps<mlir::func::FuncOp>()) {
        if (afn.isDeclaration())
          continue;
        FunctionInventory ainv = buildFunctionInventory(afn);
        auto aloops = analyzeFunctionLoops(ainv);
        for (const auto &alp : aloops) {
          for (const auto &aiss : alp.issues) {
            if (aiss.code == c.code)
              triggered = true;
          }
        }
      }
    }

    char fnameBuf[128];
    std::snprintf(fnameBuf, sizeof(fnameBuf), "repro_%03zu_%s.anon.mlir",
                  emittedRepros.size() + 1, c.code.c_str());

    std::string text;
    {
      llvm::raw_string_ostream ros(text);
      ros << "// Redacted Anonymized MLIR Reproducer (Zero-Leak Verified)\n";
      ros << "// Diagnostic: " << c.code << " | Op: " << c.opKind
          << " | LoopKind: " << c.loopKind << " | Occurrences: " << c.count
          << "\n";
      reproMod->print(ros);
    }

    EmittedReproInfo eri;
    eri.filename = fnameBuf;
    eri.code = c.code;
    eri.opKind = c.opKind;
    eri.loopKind = c.loopKind;
    eri.count = c.count;
    eri.mlirVerified = okVerify;
    eri.reproTriggered = triggered;
    eri.content = std::move(text);
    emittedRepros.push_back(std::move(eri));
  }

  // 3. Build llm_diagnostics_bundle.md in memory (ZERO proprietary names/paths!).
  int unitsOk = 0, unitsFailed = 0;
  std::map<std::string, int> sanitizedFrontendHist;
  for (const auto &u : wp.units) {
    if (u.meta.status == "ok" && !u.parseFailed) {
      unitsOk++;
    } else {
      unitsFailed++;
      for (const auto &se : u.meta.sanitizedErrors)
        sanitizedFrontendHist[se]++;
      if (u.meta.sanitizedErrors.empty())
        sanitizedFrontendHist["error: frontend extraction failed"]++;
    }
  }

  std::map<std::string, int> clsHist;
  std::map<std::string, int> diagHist;
  for (const auto &lp : model.loops) {
    clsHist[mlir::op2map::stringifyLoopClassification(lp.classification).str()]++;
    for (const auto &iss : lp.issues)
      diagHist[iss.code]++;
  }
  if (unitsFailed > 0)
    diagHist[diag::E_FRONTEND_FLANG_ERROR] += unitsFailed;

  std::string bundleText;
  {
    llvm::raw_string_ostream bos(bundleText);
    bos << "# Redacted Diagnostic Bundle (`fortran-umesh-analyzer`)\n\n";
    bos << "> All proprietary filenames, directory paths, Fortran identifiers, derived type/field names, string literals, and non-structural constants have been stripped and verified by `RedactionAuditor`.\n\n";

    bos << "## 1. Environment & Telemetry\n\n";
    bos << "| Metric | Value |\n|---|---:|\n";
    bos << "| Tool | `fortran-umesh-analyzer` v0.1 |\n";
    bos << "| Flang frontend | `" << wp.manifest.flangVersion << "` |\n";
    bos << "| Units extracted | " << unitsOk << " / " << wp.units.size()
        << " (" << unitsFailed << " failed) |\n";
    bos << "| Defined procedures | " << wp.funcBySymbol.size() << " |\n";
    bos << "| Resolved pointer aliases | "
        << wpRes.storage.handleToStorageId.size() << " |\n";
    bos << "| Discovered sets | " << model.sets.size() << " |\n";
    bos << "| Discovered maps | " << model.maps.size() << " |\n";
    bos << "| Discovered dats | " << model.dats.size() << " |\n";
    bos << "| Off-loop accesses | " << model.offLoopAccesses.size() << " |\n";
    bos << "| Analyzed loop contexts | " << model.loops.size() << " |\n\n";

    bos << "## 2. Loop Classification Breakdown\n\n";
    bos << "| Classification | Count |\n|---|---:|\n";
    for (const auto &[k, v] : clsHist)
      bos << "| `" << k << "` | " << v << " |\n";

    bos << "\n## 3. Diagnostic Code Histogram\n\n";
    bos << "| Diagnostic Code | Occurrences |\n|---|---:|\n";
    std::vector<std::pair<int, std::string>> dSorted;
    for (const auto &[k, v] : diagHist)
      dSorted.emplace_back(v, k);
    std::sort(dSorted.begin(), dSorted.end(),
              [](const auto &a, const auto &b) { return a.first > b.first; });
    for (const auto &[cnt, code] : dSorted)
      bos << "| `" << code << "` | " << cnt << " |\n";

    if (!sanitizedFrontendHist.empty()) {
      bos << "\n## 4. Sanitized Frontend Extraction Diagnostics\n\n";
      bos << "| Sanitized Flang Error Template | Count |\n|---|---:|\n";
      for (const auto &[tmpl, cnt] : sanitizedFrontendHist)
        bos << "| `" << tmpl << "` | " << cnt << " |\n";
    }

    bos << "\n## 5. Anonymized Minimal MLIR Reproducers\n\n";
    bos << "| File | Diagnostic Code | Op Kind | Loop Kind | Occurrences | MLIR Verified | Repro Confirmed |\n";
    bos << "|---|---|---|---|---:|---|---|\n";
    for (const auto &r : emittedRepros) {
      bos << "| `reproducers/" << r.filename << "` | `" << r.code << "` | `"
          << r.opKind << "` | `" << r.loopKind << "` | " << r.count << " | "
          << (r.mlirVerified ? "yes" : "no") << " | "
          << (r.reproTriggered ? "yes" : "context-dependent") << " |\n";
    }
    bos << "\nReproduce any file locally via:\n```bash\nfua-opt --fua-loop-analysis reproducers/<file>.anon.mlir\n```\n";
  }

  // 4. Mandatory Zero-Leak Audit BEFORE writing any files to disk!
  auditTextForLeaks(bundleText, "llm_diagnostics_bundle.md", lexicon,
                    summary.audit);
  for (const auto &r : emittedRepros) {
    auditTextForLeaks(r.content, "reproducers/" + r.filename, lexicon,
                      summary.audit);
  }
  summary.audit.passed = summary.audit.findings.empty();

  if (opts.verifyRedaction && !summary.audit.passed) {
    std::ostringstream errOs;
    errOs << "REDACTION AUDIT FAILED: detected " << summary.audit.findings.size()
          << " potential leak(s); bundle withheld!\n";
    size_t lim = std::min<size_t>(10, summary.audit.findings.size());
    for (size_t i = 0; i < lim; ++i) {
      const auto &f = summary.audit.findings[i];
      errOs << "  - " << f.file << ":" << f.lineNumber << " [" << f.reason
            << "] token='" << f.leakedToken << "'\n";
    }
    return llvm::createStringError(std::errc::permission_denied, "%s",
                                   errOs.str().c_str());
  }

  // 5. Write verified bundle + reproducers to disk!
  std::error_code ec;
  summary.bundleMarkdownPath =
      (baseDir / "llm_diagnostics_bundle.md").string();
  {
    llvm::raw_fd_ostream os(summary.bundleMarkdownPath, ec,
                            llvm::sys::fs::OF_Text);
    if (ec)
      return llvm::createStringError(ec, "cannot write %s",
                                     summary.bundleMarkdownPath.c_str());
    os << bundleText;
  }

  for (const auto &r : emittedRepros) {
    std::string p = (reproDir / r.filename).string();
    llvm::raw_fd_ostream os(p, ec, llvm::sys::fs::OF_Text);
    if (ec)
      return llvm::createStringError(ec, "cannot write %s", p.c_str());
    os << r.content;
    summary.reproducerPaths.push_back(p);
    summary.reproducersEmitted++;
    if (r.mlirVerified)
      summary.reproducersVerified++;
  }

  return summary;
}

} // namespace fua

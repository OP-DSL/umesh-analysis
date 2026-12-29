//===- fua-analyze.cpp - Whole-program Fortran unstructured-mesh analyzer -===//

#include "FUA/Analysis/DomainHints.h"
#include "FUA/Analysis/InterproceduralBinding.h"
#include "FUA/Analysis/MeshDiscovery.h"
#include "FUA/Analysis/ProjectManifest.h"
#include "FUA/Analysis/RuntimeProfile.h"
#include "FUA/Conversion/OP2MapRaising.h"
#include "FUA/Conversion/OP2MapToUMesh.h"
#include "FUA/Dialect/Dialects.h"
#include "FUA/Redaction/Redaction.h"
#include "FUA/Report/ReportEmitters.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/PrettyStackTrace.h"
#include "llvm/Support/raw_ostream.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Verifier.h"

#include <chrono>
#include <filesystem>
#include <optional>
#include <unordered_map>

#ifdef __linux__
#include <sys/resource.h>
#endif

namespace {

// Raise the soft stack limit up to 64 MB (capped by rlim_max) so MLIR internal
// passes (parseSourceFile, verify, clone) tolerate deeply nested Fortran HLFIR
// even on HPC login nodes with small default soft stack limits.
void ensureGenerousStackLimit() {
#ifdef __linux__
  constexpr rlim_t kDesiredStack = 64ULL * 1024ULL * 1024ULL;
  struct rlimit rl {};
  if (getrlimit(RLIMIT_STACK, &rl) == 0) {
    rlim_t target = kDesiredStack;
    if (rl.rlim_max != RLIM_INFINITY && target > rl.rlim_max)
      target = rl.rlim_max;
    if (rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < target) {
      rl.rlim_cur = target;
      (void)setrlimit(RLIMIT_STACK, &rl);
    }
  }
#endif
}

llvm::cl::opt<std::string> inputFile(
    "input", llvm::cl::desc("Single HLFIR/MLIR input file"),
    llvm::cl::value_desc("filename"));
llvm::cl::opt<std::string> manifestFile(
    "manifest", llvm::cl::desc("Path to project.fua.json from fua-extract"),
    llvm::cl::value_desc("filename"));
llvm::cl::opt<std::string> hintsFile(
    "hints", llvm::cl::desc("Optional path to mesh_hints.yaml"),
    llvm::cl::value_desc("filename"));
llvm::cl::opt<std::string> runtimeProfileFile(
    "runtime-profile",
    llvm::cl::desc("Optional path to fua_runtime_rank0.json produced by an instrumented run"),
    llvm::cl::value_desc("filename"));
llvm::cl::opt<bool> exercisedOnly(
    "exercised-only",
    llvm::cl::desc("When --runtime-profile is given, emit UMesh MLIR only for exercised loops"),
    llvm::cl::init(false));
llvm::cl::opt<std::string> outDir(
    "out-dir", llvm::cl::desc("Output directory for reports and IR"),
    llvm::cl::init("fua_out"));
llvm::cl::opt<bool> emitReports(
    "emit-reports",
    llvm::cl::desc("Emit codebase_map.json, codebase_map.md, and mesh_graph.dot"),
    llvm::cl::init(true));
llvm::cl::opt<bool> emitOP2Map(
    "emit-op2map", llvm::cl::desc("Emit verified codebase.op2map.mlir"),
    llvm::cl::init(false));
llvm::cl::opt<bool> emitUMesh(
    "emit-umesh",
    llvm::cl::desc("Emit op2-mlir compatible raised_loops.umesh.mlir"),
    llvm::cl::init(false));
llvm::cl::opt<bool> relaxPermutationMaps(
    "relax-permutation-maps",
    llvm::cl::desc("Allow relaxing permutation double-indirections in UMesh raising"),
    llvm::cl::init(false));
llvm::cl::opt<bool> strictConsoleIO(
    "strict-console-io",
    llvm::cl::desc("Treat console write/print statements in loops as hard E_IO_IN_LOOP errors instead of permissive W_CONSOLE_IO_IN_LOOP warnings"),
    llvm::cl::init(false));
llvm::cl::opt<bool> emitLLMDiagnostics(
    "emit-llm-diagnostics",
    llvm::cl::desc("Export zero-leak anonymized diagnostic bundle & reproducers"),
    llvm::cl::init(false));
llvm::cl::opt<bool> verifyRedaction(
    "verify-redaction",
    llvm::cl::desc("Hard-fail if RedactionAuditor detects any proprietary token leak"),
    llvm::cl::init(true));
llvm::cl::opt<unsigned> maxReproducers(
    "max-reproducers",
    llvm::cl::desc("Maximum number of anonymized MLIR reproducers to emit"),
    llvm::cl::init(15));
llvm::cl::opt<bool> dumpSummary(
    "summary", llvm::cl::desc("Print whole-program analysis summary to stdout"),
    llvm::cl::init(true));
llvm::cl::opt<bool> verboseLog(
    "verbose", llvm::cl::desc("Print phase progress and timings to stderr"),
    llvm::cl::init(false));
llvm::cl::alias verboseLogAlias("v", llvm::cl::desc("Alias for --verbose"),
                                llvm::cl::aliasopt(verboseLog));
} // namespace

int main(int argc, char **argv) {
  ensureGenerousStackLimit();
  llvm::InitLLVM y(argc, argv);
  llvm::cl::ParseCommandLineOptions(
      argc, argv, "fortran-umesh-analyzer whole-program CLI\n");

  auto tStart = std::chrono::steady_clock::now();
  auto logPhase = [&](llvm::StringRef msg) {
    if (!verboseLog)
      return;
    double sec =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - tStart)
            .count();
    llvm::errs() << "[fua-analyze " << llvm::format("%.1fs", sec) << "] " << msg
                 << "\n";
    llvm::errs().flush();
  };

  mlir::DialectRegistry registry;
  fua::registerAllFUADialects(registry);
  mlir::MLIRContext context(registry);
  context.allowUnregisteredDialects();

  fua::DomainHints hints;
  if (!hintsFile.empty()) {
    auto hintsOrErr = fua::loadDomainHints(hintsFile);
    if (!hintsOrErr) {
      llvm::errs() << "error: " << llvm::toString(hintsOrErr.takeError())
                   << "\n";
      return 1;
    }
    hints = std::move(*hintsOrErr);
  }

  std::optional<fua::WholeProgram> wpHolder;
  if (!manifestFile.empty()) {
    llvm::PrettyStackTraceString traceLoad("Phase: Loading manifest and HLFIR units");
    logPhase("Loading manifest and HLFIR units...");
    auto mOrErr = fua::loadProjectManifest(manifestFile);
    if (!mOrErr) {
      llvm::errs() << "error: " << llvm::toString(mOrErr.takeError()) << "\n";
      return 1;
    }
    auto wpOrErr = fua::loadWholeProgram(*mOrErr, context);
    if (!wpOrErr) {
      llvm::errs() << "error: " << llvm::toString(wpOrErr.takeError()) << "\n";
      return 1;
    }
    wpHolder = std::move(*wpOrErr);
  } else if (!inputFile.empty()) {
    llvm::PrettyStackTraceString traceLoad("Phase: Loading single HLFIR/MLIR input");
    logPhase("Loading single HLFIR/MLIR input...");
    auto wpOrErr = fua::loadSingleFileProgram(inputFile, context);
    if (!wpOrErr) {
      llvm::errs() << "error: " << llvm::toString(wpOrErr.takeError()) << "\n";
      return 1;
    }
    wpHolder = std::move(*wpOrErr);
  } else {
    llvm::errs() << "error: specify --input or --manifest\n";
    return 1;
  }

  fua::WholeProgram &wp = *wpHolder;
  logPhase("Loaded " + std::to_string(wp.units.size()) + " unit(s), " +
           std::to_string(wp.funcBySymbol.size()) +
           " function(s); running whole-program loop analysis...");
  fua::WholeProgramAnalysisResult wpRes;
  {
    llvm::PrettyStackTraceString traceWP("Phase: Whole-program loop analysis");
    wpRes = fua::runWholeProgramLoopAnalysis(wp, hints, strictConsoleIO);
  }
  logPhase("Running mesh discovery...");
  fua::MeshModel model;
  {
    llvm::PrettyStackTraceString traceMesh("Phase: Mesh discovery");
    model = fua::runMeshDiscovery(wp, wpRes, hints);
  }
  logPhase("Running off-loop audit...");
  {
    llvm::PrettyStackTraceString traceOffLoop("Phase: Off-loop audit");
    fua::runOffLoopAudit(wp, wpRes, hints, model);
  }

  std::optional<fua::RuntimeFusionResult> rtFusion;
  if (!runtimeProfileFile.empty()) {
    llvm::PrettyStackTraceString traceRT("Phase: Runtime profile fusion");
    logPhase("Loading and fusing runtime profile...");
    auto profOrErr = fua::loadRuntimeProfile(runtimeProfileFile);
    if (!profOrErr) {
      llvm::errs() << "error: " << llvm::toString(profOrErr.takeError()) << "\n";
      return 1;
    }
    rtFusion = fua::fuseRuntimeProfile(wp, model, *profOrErr);
    fua::applyCsrProfile(model, *profOrErr);
  }
  const fua::RuntimeFusionResult *rtPtr = rtFusion ? &*rtFusion : nullptr;

  logPhase("Emitting requested outputs...");

  std::filesystem::path outPath(outDir.getValue());
  if (emitReports || emitOP2Map || emitUMesh || emitLLMDiagnostics)
    std::filesystem::create_directories(outPath);

  if (emitReports) {
    std::error_code ec;
    {
      std::string jsonFile = (outPath / "codebase_map.json").string();
      llvm::raw_fd_ostream os(jsonFile, ec, llvm::sys::fs::OF_Text);
      if (ec) {
        llvm::errs() << "error: cannot write " << jsonFile << ": "
                     << ec.message() << "\n";
        return 1;
      }
      fua::emitJSONReport(wp, wpRes, model, os, rtPtr);
      llvm::outs() << "Wrote JSON map -> " << jsonFile << "\n";
    }
    {
      std::string mdFile = (outPath / "codebase_map.md").string();
      llvm::raw_fd_ostream os(mdFile, ec, llvm::sys::fs::OF_Text);
      if (ec) {
        llvm::errs() << "error: cannot write " << mdFile << ": "
                     << ec.message() << "\n";
        return 1;
      }
      fua::emitMarkdownReport(wp, wpRes, model, os, rtPtr);
      llvm::outs() << "Wrote Markdown map -> " << mdFile << "\n";
    }
    {
      std::string dotFile = (outPath / "mesh_graph.dot").string();
      llvm::raw_fd_ostream os(dotFile, ec, llvm::sys::fs::OF_Text);
      if (ec) {
        llvm::errs() << "error: cannot write " << dotFile << ": "
                     << ec.message() << "\n";
        return 1;
      }
      fua::emitGraphvizDOT(model, os);
      llvm::outs() << "Wrote Graphviz DOT -> " << dotFile << "\n";
    }
    {
      fua::CodebaseAspects aspects = fua::computeAspects(wp, model, rtPtr);
      for (bool json : {true, false}) {
        std::string file =
            (outPath / (json ? "codebase_aspects.json" : "codebase_aspects.md"))
                .string();
        llvm::raw_fd_ostream os(file, ec, llvm::sys::fs::OF_Text);
        if (ec) {
          llvm::errs() << "error: cannot write " << file << ": " << ec.message()
                       << "\n";
          return 1;
        }
        if (json)
          fua::emitAspectsJSON(aspects, os);
        else
          fua::emitAspectsMarkdown(aspects, os);
        llvm::outs() << "Wrote names-free aspects -> " << file << "\n";
      }
    }
  }

  if (emitOP2Map) {
    llvm::PrettyStackTraceString traceOP2("Phase: Emitting op2map MLIR");
    auto op2Mod = fua::buildOP2MapModule(model, context);
    if (mlir::failed(mlir::verify(*op2Mod))) {
      llvm::errs() << "error: raised op2map MLIR module failed verification!\n";
      return 1;
    }
    std::error_code ec;
    std::string op2File = (outPath / "codebase.op2map.mlir").string();
    llvm::raw_fd_ostream os(op2File, ec, llvm::sys::fs::OF_Text);
    if (ec) {
      llvm::errs() << "error: cannot write " << op2File << ": " << ec.message()
                   << "\n";
      return 1;
    }
    op2Mod->print(os);
    llvm::outs() << "Wrote verified op2map MLIR -> " << op2File << "\n";
  }

  if (emitUMesh) {
    std::error_code ec;
    std::string umeshFile = (outPath / "raised_loops.umesh.mlir").string();
    llvm::raw_fd_ostream os(umeshFile, ec, llvm::sys::fs::OF_Text);
    if (ec) {
      llvm::errs() << "error: cannot write " << umeshFile << ": "
                   << ec.message() << "\n";
      return 1;
    }
    fua::UMeshEmitOptions uopts;
    uopts.relaxPermutationMaps = relaxPermutationMaps;
    if (exercisedOnly && rtPtr && rtPtr->loaded)
      uopts.exercisedMask = &rtPtr->exercisedMask;
    auto ustats = fua::emitUMeshMLIR(model, os, uopts);
    llvm::outs() << "Wrote UMesh MLIR (" << ustats.emittedLoops
                 << " raised loops, " << ustats.relaxedPermutationLoops
                 << " relaxed perm, " << ustats.skippedNonConformant
                 << " skipped) -> " << umeshFile << "\n";
  }

  if (emitLLMDiagnostics) {
    llvm::PrettyStackTraceString traceLLM("Phase: Exporting redacted LLM diagnostic bundle");
    fua::RedactedBundleOptions ropts;
    ropts.maxReproducers = maxReproducers;
    ropts.verifyRedaction = verifyRedaction;
    ropts.verifyReproducers = true;
    auto bundleOrErr = fua::exportRedactedDiagnosticBundle(
        wp, wpRes, model, (outPath / "redacted_diagnostics").string(), ropts);
    if (!bundleOrErr) {
      llvm::errs() << "error: " << llvm::toString(bundleOrErr.takeError())
                   << "\n";
      return 1;
    }
    const auto &bs = *bundleOrErr;
    llvm::outs() << "Wrote zero-leak redacted diagnostic bundle -> "
                 << bs.bundleMarkdownPath << " (" << bs.reproducersEmitted
                 << " reproducers, " << bs.reproducersVerified
                 << " MLIR-verified, audit="
                 << (bs.audit.passed ? "PASSED (0 leaks)" : "FAILED")
                 << ", scanned " << bs.audit.bytesScanned << " bytes across "
                 << bs.audit.filesScanned << " files)\n";
  }

  if (dumpSummary) {
    std::unordered_map<int, int> clsCounts;
    for (const auto &lp : model.loops)
      clsCounts[static_cast<int>(lp.classification)]++;
    llvm::outs() << "=== FUA Summary (" << model.projectName << ") ===\n"
                 << "Sets: " << model.sets.size()
                 << " | Maps: " << model.maps.size()
                 << " | Dats: " << model.dats.size()
                 << " | Off-loop: " << model.offLoopAccesses.size()
                 << " | Loops: " << model.loops.size()
                 << " (conformant="
                 << clsCounts[static_cast<int>(mlir::op2map::LoopClassification::op2_conformant)]
                 << ", near_miss="
                 << clsCounts[static_cast<int>(mlir::op2map::LoopClassification::op2_near_miss)]
                 << ", non_op2="
                 << clsCounts[static_cast<int>(mlir::op2map::LoopClassification::non_op2)]
                 << ", underdefined="
                 << clsCounts[static_cast<int>(mlir::op2map::LoopClassification::underdefined)]
                 << ", non_mesh="
                 << clsCounts[static_cast<int>(mlir::op2map::LoopClassification::non_mesh)]
                 << ")\n";
    if (rtPtr && rtPtr->loaded) {
      llvm::outs() << "Runtime fusion: " << rtPtr->exercisedLoops << "/"
                   << rtPtr->matchedLoops << " matched loops exercised | "
                   << rtPtr->aliasGroups.size() << " alias group(s) | "
                   << rtPtr->setEquivalences.size() << " set equivalence(s) | "
                   << rtPtr->mapObservations.size() << " map probe(s)\n";
    }
  }
  return 0;
}

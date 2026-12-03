//===- ProjectManifest.h - Whole-program extracted HLFIR loader -*- C++ -*-===//

#ifndef FUA_ANALYSIS_PROJECTMANIFEST_H
#define FUA_ANALYSIS_PROJECTMANIFEST_H

#include "FUA/Analysis/HLFIRInventory.h"
#include "llvm/Support/Error.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace fua {

struct ManifestUnit {
  std::string unitId;
  std::string sourcePath;
  std::string relPath;
  std::string hlfirPath;
  std::vector<std::string> modulesDefined;
  std::vector<std::string> modulesUsed;
  std::string status; // "ok" | "failed"
  std::vector<std::string> errorSummary;
  std::vector<std::string> sanitizedErrors;
  // Identifiers declared in units that failed Flang extraction (no HLFIR exists for
  // them); fed into the RedactionAuditor's forbidden lexicon.
  std::vector<std::string> declaredNames;
};

struct ExternalStubInfo {
  std::string moduleName;
  std::string category; // "mpi" | "omp" | "io" | "external_stub"
  std::string stubSource;
};

struct ProjectManifest {
  int schemaVersion = 1;
  std::string projectName;
  std::string flangVersion;
  std::string sourceRoot;
  std::vector<ManifestUnit> units;
  std::vector<ExternalStubInfo> externalStubs;
};

struct LoadedUnit {
  ManifestUnit meta;
  mlir::OwningOpRef<mlir::ModuleOp> module;
  std::vector<FunctionInventory> functions;
  std::vector<fir::GlobalOp> globals;
  bool parseFailed = false;
  std::string parseError;
};

struct WholeProgram {
  ProjectManifest manifest;
  std::vector<LoadedUnit> units;

  // Quick lookup tables across all loaded units
  std::unordered_map<std::string, FunctionInventory *> funcBySymbol;
  std::unordered_map<std::string, fir::GlobalOp> globalBySymbol;
  std::unordered_map<std::string, std::string> stubModuleCategory;
  // Map from MLIR Function sym -> LoadedUnit index
  std::unordered_map<std::string, size_t> funcToUnitIdx;

  // Resolve constant scalar integer fir.global parameters (e.g. _QMdataapi_id_modECelpressureid -> 3)
  std::unordered_map<std::string, int64_t> globalIntConstants;
};

llvm::Expected<ProjectManifest> loadProjectManifest(llvm::StringRef jsonPath);

llvm::Expected<WholeProgram>
loadWholeProgram(const ProjectManifest &manifest, mlir::MLIRContext &ctx);

// Convenience: load a single standalone HLFIR/MLIR file into a WholeProgram (for Lit/CLI).
llvm::Expected<WholeProgram>
loadSingleFileProgram(llvm::StringRef mlirPath, mlir::MLIRContext &ctx);

} // namespace fua

#endif // FUA_ANALYSIS_PROJECTMANIFEST_H

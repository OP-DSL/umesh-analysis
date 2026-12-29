//===- HLFIRInventory.h - Per-function HLFIR/FIR structural index -*- C++ -*-===//

#ifndef FUA_ANALYSIS_HLFIRINVENTORY_H
#define FUA_ANALYSIS_HLFIRINVENTORY_H

#include "FUA/Analysis/IRWalk.h"
#include "FUA/Analysis/SymbolicExpr.h"
#include "flang/Optimizer/Dialect/FIROps.h"
#include "flang/Optimizer/HLFIR/HLFIROps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Location.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace fua {

// Extract readable short name from Flang mangled symbol or uniq_name.
// Examples:
//   "_QMhydro_kn_getforce_modPhydro_kn_getforcep" -> "hydro_kn_getforce_mod::hydro_kn_getforcep"
//   "_QMdata_modEeldensity" -> "data_mod::eldensity"
//   "_QMfooFbarEcnfx" -> "cnfx"
std::string demangleFlangSymbol(llvm::StringRef mangled);
std::string extractShortVarName(llvm::StringRef uniqName);
std::string formatSourceLoc(mlir::Location loc);
std::string extractSourceFile(mlir::Location loc);
unsigned extractSourceLine(mlir::Location loc);

// Unwrap casts/converts/box_addr/copy_in/no_reassoc to find the underlying SSA value.
mlir::Value unwrapHLFIRValue(mlir::Value v);

// Check if an MLIR Type represents an array (fir.array, box<array>, ref<array>, etc.)
// and extract element type, rank, and static dimensions (-1 for dynamic '?').
struct ArrayTypeInfo {
  bool isArray = false;
  bool isPointer = false;
  bool isAllocatable = false;
  bool isDerivedType = false;
  mlir::Type elementType;
  std::string derivedTypeName;
  std::vector<int64_t> staticShape; // Fortran order (dim0, dim1, ...)
};
ArrayTypeInfo inspectFortranType(mlir::Type ty);

struct DeclaredVarInfo {
  std::string uniqName;
  std::string shortName;
  std::string canonicalKey; // unique within module/function
  mlir::Operation *declareOp = nullptr;
  mlir::Value memref;
  mlir::Value hlfirBase; // result #0 of hlfir.declare
  mlir::Value firBase;   // result #1 of hlfir.declare
  int dummyArgIdx = -1;  // 0-based func argument index, -1 if not dummy
  bool isGlobal = false;
  bool isParameter = false;
  bool isAllocatable = false;
  bool isPointer = false;
  bool isTarget = false;
  bool isIntentIn = false;
  bool isIntentOut = false;
  bool isIntentInOut = false;
  bool isOptional = false;
  bool isAssumedSize = false;
  std::string globalSymbol;
  ArrayTypeInfo typeInfo;
  std::vector<ExprPtr> declaredExtents; // symbolic shape from fir.shape / fir.shape_shift
};

struct CFGNaturalLoop {
  mlir::Block *header = nullptr;
  mlir::Block *latch = nullptr;
  std::vector<mlir::Block *> blocks;
  std::string sourceLoc;
  unsigned sourceLine = 0;
};

struct CallSiteInfo {
  mlir::Operation *callOp = nullptr;
  std::string calleeSymbol; // empty if indirect proc-pointer call
  bool isIndirect = false;
  bool isRuntimeCall = false;
  std::string runtimeCategory; // "alloc", "dealloc", "move_alloc", "io", "console_io", "mpi", "stop", ""
  std::vector<mlir::Value> operands;
  std::string sourceLoc;
};

struct FunctionInventory {
  mlir::func::FuncOp funcOp;
  std::string symName;
  std::string displayName;
  std::string sourceLoc;
  std::string sourceFile;
  unsigned sourceLine = 0;
  bool isDeclaration = false;
  bool hasUnregisteredOps = false;
  std::vector<std::string> unregisteredOpNames;

  std::vector<DeclaredVarInfo> vars;
  // Map from SSA value (hlfirBase, firBase, memref, or blockArg) -> index in `vars`
  std::unordered_map<const void *, size_t> valueToVarIdx;
  // Map from 0-based func arg index -> index in `vars`
  std::unordered_map<int, size_t> argIdxToVarIdx;
  // Map from local Fortran pointer SSA value (p => target) -> target SSA value
  std::unordered_map<const void *, mlir::Value> localPtrAliases;

  std::vector<fir::DoLoopOp> doLoops;
  std::vector<CFGNaturalLoop> cfgLoops;
  std::vector<mlir::Operation *> wholeArrayOps;
  std::vector<CallSiteInfo> calls;

  const DeclaredVarInfo *lookupVar(mlir::Value v) const;
  const DeclaredVarInfo *lookupDummyArg(int argIdx) const;
  mlir::Value resolveLocalPointer(mlir::Value v, int depth = 0) const;
};

// Build inventory for a single func.func.
FunctionInventory buildFunctionInventory(mlir::func::FuncOp funcOp);

// Helper: classify Fortran runtime calls (_FortranA*, MPI_*, etc.)
std::string classifyRuntimeCallee(llvm::StringRef callee);

// Context-aware runtime call classification that distinguishes console/internal
// write/print ("console_io") from external file/input I/O ("io") by inspecting
// Flang _FortranAio* unit operands and SSA I/O cookies.
std::string classifyRuntimeCall(
    mlir::Operation *callOp, llvm::StringRef callee,
    const std::unordered_map<std::string, int64_t> *globalIntConstants = nullptr);

// Helper: safely extract a signed 64-bit integer from an IntegerAttr (returns
// nullopt for >64-bit integers such as Fortran INTEGER(16) / i128).
std::optional<int64_t> tryGetInt64(mlir::IntegerAttr attr);

// Helper: try evaluating an SSA integer value as a compile-time constant.
std::optional<int64_t> tryEvalConstInt(mlir::Value v, int depth = 0);

// Helper: trace a value (through fir.load of parameter/dummy scalar, converts,
// max(0, x) select idioms emitted by Flang for shapes) to a SymbolicExpr.
ExprPtr evalExtentExpr(mlir::Value v, const FunctionInventory &inv,
                       int depth = 0);

} // namespace fua

#endif // FUA_ANALYSIS_HLFIRINVENTORY_H

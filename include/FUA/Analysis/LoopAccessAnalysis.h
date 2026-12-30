//===- LoopAccessAnalysis.h - Intraprocedural HLFIR loop & array analysis -*- C++ -*-===//

#ifndef FUA_ANALYSIS_LOOPACCESSANALYSIS_H
#define FUA_ANALYSIS_LOOPACCESSANALYSIS_H

#include "FUA/Analysis/DiagnosticCodes.h"
#include "FUA/Analysis/HLFIRInventory.h"
#include "FUA/Analysis/SymbolicExpr.h"
#include "FUA/Dialect/OP2Map/OP2MapDialect.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace fua {

struct DiagnosticItem {
  std::string code;
  DiagnosticSeverity severity = DiagnosticSeverity::Warning;
  std::string detail;
  std::string opKind;
};

struct AnalyzedAccess {
  std::string targetKey;       // canonical storage or variable key
  std::string targetName;      // human-readable short name
  std::string localExpr;       // in-scope Fortran expression in enclosing procedure
  std::string targetKind;      // "dat" | "global" | "index" | "local_array"
  mlir::Type elementType;
  int elemBytes = 0;
  int rank = 0;
  bool isInteger = false;
  bool isAllocatable = false;
  bool isPointer = false;
  bool isOptional = false;
  bool isAssumedSize = false;
  bool isGlobal = false;
  std::vector<int64_t> perEntityShape;
  int dummyArgIdx = -1;
  mlir::op2map::AccessMode mode = mlir::op2map::AccessMode::unknown;
  int indirectionDepth = 0;
  std::vector<std::string> mapChainKeys;
  std::vector<std::string> mapChainNames;
  std::vector<int64_t> mapCols;        // 0-based columns accessed (or empty if scalar/all/dynamic)
  bool mapColsAll = false;             // true if fixed inner loop covers 1..arity
  bool mapColsDynamic = false;
  std::string componentSelector = "static"; // "static" | "runtime:<name>"
  std::vector<std::string> calleePath;
  ExprPtr entityIndexExpr;
  std::vector<ExprPtr> allSubscripts;
  std::vector<ExprPtr> targetDeclaredExtents;
};

struct AnalyzedLoop {
  std::string loopId;
  std::string enclosingFuncSym;
  std::string enclosingFuncDisplay;
  std::string callContext = "default";
  std::string loopKind; // "do_loop" | "do_unordered" | "cfg_loop" | "whole_array" | "array_reduction"
  std::string sourceLoc;
  unsigned sourceLine = 0;
  std::string sourceFile; // as given by Flang; differs from the unit for #include
  mlir::Operation *anchorOp = nullptr;

  ExprPtr lowerBound;
  ExprPtr upperBound;
  ExprPtr step;
  std::string boundExprStr;
  std::string inferredExtentKey; // canonical extent expression key (e.g. "nel", "sizes%nel")
  std::string inferredExtentName;

  bool hasFixedSmallTripCount = false;
  int64_t constTripCount = -1;
  bool isMeshCandidate = false;
  bool hasInvertedArityOuter = false;

  // Role in its loop nest:
  //   "primary"         candidate parallel loop, not nested in a container
  //   "container"       driver loop (time step, RK stage, component, region,
  //                     multigrid level) around the candidate parallel loops
  //   "nested_primary"  candidate parallel loop inside a container
  //   "ambiguous_inner" inner loop of a dense 2-D nest; also covered by its
  //                     parent record, trip counts decide which one is the mesh
  std::string nestRole = "primary";
  std::string parentLoopId;

  // How array subscripts use the loop's own IV (evidence for nestRole).
  struct NestEvidence {
    int writesViaIV = 0;         // shared arrays written at an IV-derived entity
    int writesNotViaIV = 0;      // ... written at entities unrelated to the IV
    int readsViaIV = 0;
    int denseInnerWrites = 0;    // a(k_inner, iv) with neither extent small
    bool innerBoundUsesIV = false;
    bool callsLargeLoops = false; // some callee contains non-small loops
  } nest;

  // Inner loops behind E_VARIABLE_ARITY_CSR.
  struct VariableArityLoop {
    mlir::Operation *op = nullptr;
    ExprPtr lower, upper;
    int outerLoopId = -1; // this loop's id within `lower` and `upper`
  };
  std::vector<VariableArityLoop> variableArityLoops;

  std::vector<AnalyzedAccess> accesses;
  std::vector<DiagnosticItem> issues;
  mlir::op2map::LoopClassification classification =
      mlir::op2map::LoopClassification::underdefined;
};

// Optional interprocedural callback hooks populated in Milestone 3.
struct CalleeParamEffect {
  int paramIdx = -1;
  mlir::op2map::AccessMode mode = mlir::op2map::AccessMode::read;
  bool isIndirectViaParam = false;
  int indexParamIdx = -1; // if paramIdx is indexed by formal param indexParamIdx
  std::string globalKey;
  std::string globalName;
};

struct CalleeEffectHook {
  bool known = false;
  bool isPure = false;
  bool hasAlloc = false;
  bool hasIO = false;
  bool hasConsoleIO = false;
  bool hasMPI = false;
  bool hasIndirectCall = false;
  bool hasEarlyReturn = false;
  bool hasGlobalWrite = false;
  bool hasLoops = false;
  bool hasLargeLoops = false; // a loop whose extent is not a small constant
  std::vector<CalleeParamEffect> paramEffects;
};

using CalleeLookupFn = std::function<CalleeEffectHook(llvm::StringRef)>;
using PermutationCheckFn = std::function<bool(llvm::StringRef arrayKey, llvm::StringRef arrayName)>;

struct LoopAnalysisOptions {
  CalleeLookupFn calleeLookup;
  // Body of a callee, to find arrays it reaches other than through its array
  // arguments: components of derived-type arguments and module arrays.
  std::function<const FunctionInventory *(llvm::StringRef)> inventoryLookup;
  int inlineDepth = 0;
  PermutationCheckFn isPermutationMap;
  // Optional override for resolving formal/var canonical keys to global storage IDs.
  std::unordered_map<std::string, std::string> varKeyRemap;
  std::unordered_map<std::string, std::string> varNameRemap;
  std::unordered_map<std::string, ExprPtr> scalarBindings;
  const std::unordered_map<std::string, int64_t> *globalIntConstants = nullptr;
  bool strictConsoleIO = false;
  std::string callContext = "default";
};

// Analyze all top-level loops and whole-array operations inside `inv`.
std::vector<AnalyzedLoop>
analyzeFunctionLoops(const FunctionInventory &inv,
                     const LoopAnalysisOptions &opts = {});

// Classify a single AnalyzedLoop into op2_conformant / op2_near_miss / non_op2 / underdefined / non_mesh.
mlir::op2map::LoopClassification
classifyAnalyzedLoop(const AnalyzedLoop &loop);

// Register `--fua-loop-analysis` MLIR pass for fua-opt Lit tests.
void registerFUALoopAnalysisPass();

} // namespace fua

#endif // FUA_ANALYSIS_LOOPACCESSANALYSIS_H

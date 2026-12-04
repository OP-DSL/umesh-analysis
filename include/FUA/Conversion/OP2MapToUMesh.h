//===- OP2MapToUMesh.h - Project OP2-conformant loops to op2-mlir UMesh -*- C++ -*-===//

#ifndef FUA_CONVERSION_OP2MAPTOUMESH_H
#define FUA_CONVERSION_OP2MAPTOUMESH_H

#include "FUA/Analysis/MeshDiscovery.h"
#include "llvm/Support/raw_ostream.h"

namespace fua {

struct UMeshEmitOptions {
  // If true, also emit permutation near-miss loops (stripping outer permutation map like ielsort)
  // with a comment noting relaxed FP reduction ordering.
  bool relaxPermutationMaps = false;
  // Exclude whole-array initializations (only emit explicit DO loops) if false.
  bool includeWholeArrayLoops = true;
  // Optional 1-to-1 mask with model.loops: when non-null, emit only exercised loops.
  const std::vector<bool> *exercisedMask = nullptr;
};

struct UMeshEmitStats {
  size_t emittedLoops = 0;
  size_t skippedNonConformant = 0;
  size_t relaxedPermutationLoops = 0;
};

// Emit valid `op2-mlir` UMesh dialect MLIR (matching op2-mlir/include/Dialects/UMesh/UMeshOps.td)
// for all OP2-conformant loops discovered in `model`.
UMeshEmitStats emitUMeshMLIR(const MeshModel &model, llvm::raw_ostream &os,
                             const UMeshEmitOptions &opts = {});

} // namespace fua

#endif // FUA_CONVERSION_OP2MAPTOUMESH_H

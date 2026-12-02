//===- OP2MapRaising.h - Materialize MeshModel into op2map MLIR -*- C++ -*-===//

#ifndef FUA_CONVERSION_OP2MAPRAISING_H
#define FUA_CONVERSION_OP2MAPRAISING_H

#include "FUA/Analysis/MeshDiscovery.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"

namespace fua {

// Build a verified MLIR ModuleOp containing an `op2map.catalog` capturing the
// entire discovered MeshModel (sets, maps, dats, loops, off-loop accesses).
mlir::OwningOpRef<mlir::ModuleOp>
buildOP2MapModule(const MeshModel &model, mlir::MLIRContext &ctx);

} // namespace fua

#endif // FUA_CONVERSION_OP2MAPRAISING_H

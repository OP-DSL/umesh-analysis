//===- Dialects.h - Shared MLIR/HLFIR/FIR/OP2Map registration ---*- C++ -*-===//

#ifndef FUA_DIALECT_DIALECTS_H
#define FUA_DIALECT_DIALECTS_H

#include "FUA/Dialect/OP2Map/OP2MapDialect.h"
#include "flang/Optimizer/Dialect/FIRDialect.h"
#include "flang/Optimizer/HLFIR/HLFIRDialect.h"
#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/Complex/IR/Complex.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/DLTI/DLTI.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/Math/IR/Math.h"
#include "mlir/Dialect/MemRef/IR/MemRef.h"
#include "mlir/Dialect/OpenMP/OpenMPDialect.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/Dialect/UB/IR/UBOps.h"
#include "mlir/IR/DialectRegistry.h"

namespace fua {

inline void registerAllFUADialects(mlir::DialectRegistry &registry) {
  registry.insert<
      mlir::op2map::OP2MapDialect,
      fir::FIROpsDialect,
      hlfir::hlfirDialect,
      mlir::arith::ArithDialect,
      mlir::cf::ControlFlowDialect,
      mlir::complex::ComplexDialect,
      mlir::DLTIDialect,
      mlir::func::FuncDialect,
      mlir::LLVM::LLVMDialect,
      mlir::math::MathDialect,
      mlir::memref::MemRefDialect,
      mlir::omp::OpenMPDialect,
      mlir::scf::SCFDialect,
      mlir::ub::UBDialect>();
}

} // namespace fua

#endif // FUA_DIALECT_DIALECTS_H

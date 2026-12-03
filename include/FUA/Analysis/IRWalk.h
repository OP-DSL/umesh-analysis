//===- IRWalk.h - Stack-safe iterative MLIR operation walker ----*- C++ -*-===//
//
// Flang lowers long Fortran `IF / ELSE IF / ... / END IF` chains into deeply
// nested `fir.if` regions. Standard `mlir::Operation::walk()` recurses once per
// nested region on the C++ call stack and can overflow the default 8 MB stack
// on large legacy CFD files. These helpers walk arbitrary nesting depths in
// O(1) C++ stack space using an explicit heap worklist.
//
//===----------------------------------------------------------------------===//

#ifndef FUA_ANALYSIS_IRWALK_H
#define FUA_ANALYSIS_IRWALK_H

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "mlir/IR/Block.h"
#include "mlir/IR/Operation.h"
#include "mlir/IR/Region.h"

namespace fua {

// Iteratively visit `root` and all nested operations in forward pre-order.
inline void
walkOpsIterative(mlir::Operation *root,
                 llvm::function_ref<void(mlir::Operation *)> callback) {
  if (!root)
    return;
  llvm::SmallVector<mlir::Operation *, 128> stack;
  stack.push_back(root);
  while (!stack.empty()) {
    mlir::Operation *op = stack.pop_back_val();
    callback(op);
    for (mlir::Region &reg : llvm::reverse(op->getRegions())) {
      for (mlir::Block &blk : llvm::reverse(reg)) {
        for (mlir::Operation &child : llvm::reverse(blk))
          stack.push_back(&child);
      }
    }
  }
}

// Iteratively visit all operations inside `region` in forward pre-order.
inline void
walkOpsIterative(mlir::Region &region,
                 llvm::function_ref<void(mlir::Operation *)> callback) {
  llvm::SmallVector<mlir::Operation *, 128> stack;
  for (mlir::Block &blk : llvm::reverse(region)) {
    for (mlir::Operation &child : llvm::reverse(blk))
      stack.push_back(&child);
  }
  while (!stack.empty()) {
    mlir::Operation *op = stack.pop_back_val();
    callback(op);
    for (mlir::Region &reg : llvm::reverse(op->getRegions())) {
      for (mlir::Block &blk : llvm::reverse(reg)) {
        for (mlir::Operation &child : llvm::reverse(blk))
          stack.push_back(&child);
      }
    }
  }
}

// Typed convenience overload matching `op.walk([&](OpTy typedOp) { ... })`.
template <typename OpTy, typename FnTy>
inline void walkOpsIterative(mlir::Operation *root, FnTy &&callback) {
  walkOpsIterative(root, [&](mlir::Operation *op) {
    if (auto typed = llvm::dyn_cast<OpTy>(op))
      callback(typed);
  });
}

template <typename OpTy, typename FnTy>
inline void walkOpsIterative(mlir::Region &region, FnTy &&callback) {
  walkOpsIterative(region, [&](mlir::Operation *op) {
    if (auto typed = llvm::dyn_cast<OpTy>(op))
      callback(typed);
  });
}

} // namespace fua

#endif // FUA_ANALYSIS_IRWALK_H

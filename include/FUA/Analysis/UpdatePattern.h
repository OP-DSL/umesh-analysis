//===- UpdatePattern.h - Self-update (INC/MIN/MAX) recognition --*- C++ -*-===//
//
// Recognises `x = x + a - b + ...`, `x = b + x - (c - d)`, `x = min(x, a, b)`
// and their array-section forms (`res(:,c) = res(:,c) + ...`, which Flang
// lowers to chains of hlfir.elemental / hlfir.apply) on SSA structure alone.
//
// The matcher also returns the loads of `x` that only feed the update. Callers
// must treat every OTHER load of the same location as a genuine read:
// `x(c1) = x(c1) + a*x(c2)` is a read/increment conflict, not an OP_INC.
//
//===----------------------------------------------------------------------===//

#ifndef FUA_ANALYSIS_UPDATEPATTERN_H
#define FUA_ANALYSIS_UPDATEPATTERN_H

#include "FUA/Dialect/OP2Map/OP2MapDialect.h"
#include "mlir/IR/Operation.h"
#include "mlir/IR/Value.h"
#include "llvm/ADT/SmallVector.h"

namespace fua {

struct UpdateMatch {
  // inc / min / max when recognised, write otherwise.
  mlir::op2map::AccessMode mode = mlir::op2map::AccessMode::write;
  // fir.load ops of the updated location consumed by the update itself.
  llvm::SmallVector<mlir::Operation *, 2> selfLoads;

  bool isUpdate() const {
    return mode != mlir::op2map::AccessMode::write;
  }
};

// True if `a` and `b` compute the same value or address when evaluated within
// one Fortran statement (loads of the same variable compare equal).
bool sameValueInStatement(mlir::Value a, mlir::Value b, int depth = 0);

// Match `lhsMem = rhs` against the INC / MIN / MAX update forms.
UpdateMatch matchSelfUpdate(mlir::Value lhsMem, mlir::Value rhs);

// If `load` feeds an hlfir.assign / fir.store (through arithmetic, elementals
// and applies) for which it is a consumed self load, return that operation.
mlir::Operation *findConsumingUpdate(mlir::Operation *load);

// True for the load of `a(i)` in `if (x > a(i)) a(i) = x` (or `<`): the compare
// is part of a MAX/MIN update, not a separate read.
bool isGuardedExtremumLoad(mlir::Operation *load);

} // namespace fua

#endif // FUA_ANALYSIS_UPDATEPATTERN_H

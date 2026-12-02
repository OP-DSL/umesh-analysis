//===- OP2MapDialect.cpp - OP2Map MLIR dialect implementation -------------===//

#include "FUA/Dialect/OP2Map/OP2MapDialect.h"

#include "llvm/ADT/TypeSwitch.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/DialectImplementation.h"

using namespace mlir;
using namespace mlir::op2map;

#include "FUA/Dialect/OP2Map/OP2MapDialect.cpp.inc"
#include "FUA/Dialect/OP2Map/OP2MapEnums.cpp.inc"

#define GET_ATTRDEF_CLASSES
#include "FUA/Dialect/OP2Map/OP2MapAttrDefs.cpp.inc"

#define GET_OP_CLASSES
#include "FUA/Dialect/OP2Map/OP2MapOps.cpp.inc"

void OP2MapDialect::initialize() {
  addAttributes<
#define GET_ATTRDEF_LIST
#include "FUA/Dialect/OP2Map/OP2MapAttrDefs.cpp.inc"
      >();
  addOperations<
#define GET_OP_LIST
#include "FUA/Dialect/OP2Map/OP2MapOps.cpp.inc"
      >();
}

LogicalResult MapOp::verify() {
  if (getKind() == MapKind::fixed_arity && getArity() <= 0)
    return emitOpError("fixed_arity map must have positive arity");
  if (getIndexBase() != 0 && getIndexBase() != 1)
    return emitOpError("index_base must be 0 or 1");
  return success();
}

LogicalResult LoopOp::verify() {
  for (Attribute attr : getAccesses()) {
    if (!isa<AccessAttr>(attr))
      return emitOpError("all elements of 'accesses' must be #op2map.access");
  }
  for (Attribute attr : getIssues()) {
    if (!isa<IssueAttr>(attr))
      return emitOpError("all elements of 'issues' must be #op2map.issue");
  }
  if (getClassification() == LoopClassification::op2_conformant &&
      !getIterationSet().has_value()) {
    return emitOpError(
        "op2_conformant loop must specify a resolved 'iteration_set'");
  }
  return success();
}

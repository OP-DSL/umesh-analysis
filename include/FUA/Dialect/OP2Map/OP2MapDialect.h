//===- OP2MapDialect.h - OP2Map MLIR dialect header -------------*- C++ -*-===//

#ifndef FUA_DIALECT_OP2MAP_OP2MAPDIALECT_H
#define FUA_DIALECT_OP2MAP_OP2MAPDIALECT_H

#include "mlir/Bytecode/BytecodeOpInterface.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/Dialect.h"
#include "mlir/IR/OpDefinition.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"

#include "FUA/Dialect/OP2Map/OP2MapEnums.h.inc"

#define GET_ATTRDEF_CLASSES
#include "FUA/Dialect/OP2Map/OP2MapAttrDefs.h.inc"

#include "FUA/Dialect/OP2Map/OP2MapDialect.h.inc"

#define GET_OP_CLASSES
#include "FUA/Dialect/OP2Map/OP2MapOps.h.inc"

#endif // FUA_DIALECT_OP2MAP_OP2MAPDIALECT_H

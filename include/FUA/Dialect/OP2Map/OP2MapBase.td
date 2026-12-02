//===- OP2MapBase.td - OP2Map dialect base definition ------*- tablegen -*-===//
//
// Complementary MLIR dialect for discovering, auditing, and raising Fortran
// unstructured-mesh abstractions toward OP2 / UMesh.
//
//===----------------------------------------------------------------------===//

#ifndef FUA_OP2MAP_BASE
#define FUA_OP2MAP_BASE

include "mlir/IR/OpBase.td"

def OP2Map_Dialect : Dialect {
  let name = "op2map";
  let summary = "Unstructured-mesh codebase discovery and OP2 conformance dialect";
  let description = [{
    The `op2map` dialect represents discovered unstructured-mesh sets,
    connectivity mappings, per-set fields (dats), classified loops/whole-array
    operations, and off-loop accesses extracted from plain Fortran HLFIR.
    It complements `op2-mlir`'s `umesh` dialect by capturing both OP2-conformant
    loops (which can be lowered directly to `umesh`) and non-conformant,
    near-miss, or underdefined constructs with structured diagnostic codes.
  }];
  let cppNamespace = "::mlir::op2map";
  let useDefaultAttributePrinterParser = 1;
}

class OP2Map_Op<string mnemonic, list<Trait> traits = []>
    : Op<OP2Map_Dialect, mnemonic, traits>;

#endif // FUA_OP2MAP_BASE

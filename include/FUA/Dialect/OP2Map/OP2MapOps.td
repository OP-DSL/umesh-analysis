//===- OP2MapOps.td - OP2Map dialect operations ------------*- tablegen -*-===//

#ifndef FUA_OP2MAP_OPS
#define FUA_OP2MAP_OPS

include "FUA/Dialect/OP2Map/OP2MapBase.td"
include "FUA/Dialect/OP2Map/OP2MapAttributes.td"
include "mlir/IR/SymbolInterfaces.td"
include "mlir/Interfaces/SideEffectInterfaces.td"

def OP2Map_CatalogOp : OP2Map_Op<"catalog", [
    IsolatedFromAbove,
    NoRegionArguments,
    NoTerminator,
    SingleBlock,
    SymbolTable
  ]> {
  let summary = "Whole-program discovered unstructured-mesh catalog";
  let description = [{
    Container operation holding all discovered sets, mappings, fields (dats),
    classified loops/whole-array operations, and off-loop accesses for a
    Fortran codebase.
  }];
  let arguments = (ins OptionalAttr<StrAttr>:$project_name);
  let regions = (region SizedRegion<1>:$body);
  let assemblyFormat = "($project_name^)? attr-dict-with-keyword $body";
}

def OP2Map_SetOp : OP2Map_Op<"set", [Pure, Symbol]> {
  let summary = "Discovered mesh entity set (or halo/subset)";
  let arguments = (ins
    SymbolNameAttr:$sym_name,
    StrAttr:$extent_expr,
    OptionalAttr<FlatSymbolRefAttr>:$parent_set,
    OptionalAttr<StrAttr>:$subset_kind,
    BoolAttr:$is_dynamic,
    StrAttr:$confidence,
    OptionalAttr<StrAttr>:$inferred_from
  );
  let assemblyFormat = "$sym_name attr-dict";
}

def OP2Map_MapOp : OP2Map_Op<"map", [Pure, Symbol]> {
  let summary = "Discovered connectivity mapping between sets";
  let arguments = (ins
    SymbolNameAttr:$sym_name,
    FlatSymbolRefAttr:$from_set,
    FlatSymbolRefAttr:$to_set,
    I64Attr:$arity,
    OP2Map_MapKindAttr:$kind,
    StrAttr:$storage,
    I32Attr:$index_base,
    StrAttr:$layout,
    OptionalAttr<ArrayAttr>:$issues
  );
  let assemblyFormat = "$sym_name attr-dict";
  let hasVerifier = 1;
}

def OP2Map_DatOp : OP2Map_Op<"dat", [Pure, Symbol]> {
  let summary = "Discovered data array (field) defined on a set";
  let arguments = (ins
    SymbolNameAttr:$sym_name,
    FlatSymbolRefAttr:$set,
    TypeAttr:$element_type,
    DenseI64ArrayAttr:$per_entity_shape,
    StrAttr:$storage_kind,
    StrAttr:$alias_group,
    BoolAttr:$scratch_conflict,
    OptionalAttr<ArrayAttr>:$scratch_sets
  );
  let assemblyFormat = "$sym_name attr-dict";
}

def OP2Map_LoopOp : OP2Map_Op<"loop", [Pure, Symbol]> {
  let summary = "Audited loop or whole-array operation";
  let arguments = (ins
    SymbolNameAttr:$sym_name,
    StrAttr:$enclosing_func,
    StrAttr:$call_context,
    StrAttr:$loop_kind,
    OP2Map_LoopClassificationAttr:$classification,
    OptionalAttr<FlatSymbolRefAttr>:$iteration_set,
    StrAttr:$bound_expr,
    ArrayAttr:$accesses,
    ArrayAttr:$issues,
    StrAttr:$source_loc
  );
  let assemblyFormat = "$sym_name attr-dict";
  let hasVerifier = 1;
}

def OP2Map_OffLoopAccessOp : OP2Map_Op<"off_loop_access", [Pure]> {
  let summary = "Access to a set-defined dat or map outside an OP2-conformant loop";
  let arguments = (ins
    FlatSymbolRefAttr:$target,
    StrAttr:$enclosing_func,
    StrAttr:$kind,
    OP2Map_AccessModeAttr:$mode,
    StrAttr:$detail,
    StrAttr:$source_loc,
    OptionalAttr<ArrayAttr>:$issues
  );
  let assemblyFormat = "attr-dict";
}

#endif // FUA_OP2MAP_OPS

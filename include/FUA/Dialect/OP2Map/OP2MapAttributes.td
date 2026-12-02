//===- OP2MapAttributes.td - OP2Map dialect attributes -----*- tablegen -*-===//

#ifndef FUA_OP2MAP_ATTRIBUTES
#define FUA_OP2MAP_ATTRIBUTES

include "FUA/Dialect/OP2Map/OP2MapBase.td"
include "mlir/IR/AttrTypeBase.td"
include "mlir/IR/EnumAttr.td"

def OP2Map_Cls_Conformant   : I32EnumAttrCase<"op2_conformant", 0>;
def OP2Map_Cls_NearMiss     : I32EnumAttrCase<"op2_near_miss",  1>;
def OP2Map_Cls_NonOP2       : I32EnumAttrCase<"non_op2",        2>;
def OP2Map_Cls_Underdefined : I32EnumAttrCase<"underdefined",   3>;
def OP2Map_Cls_NonMesh      : I32EnumAttrCase<"non_mesh",       4>;

def OP2Map_LoopClassificationEnum : I32EnumAttr<
    "LoopClassification", "OP2 conformance classification", [
      OP2Map_Cls_Conformant,
      OP2Map_Cls_NearMiss,
      OP2Map_Cls_NonOP2,
      OP2Map_Cls_Underdefined,
      OP2Map_Cls_NonMesh
    ]> {
  let cppNamespace = "::mlir::op2map";
  let genSpecializedAttr = 0;
}

def OP2Map_LoopClassificationAttr
    : EnumAttr<OP2Map_Dialect, OP2Map_LoopClassificationEnum, "cls"> {
  let assemblyFormat = "`<` $value `>`";
}

def OP2Map_Mode_Read    : I32EnumAttrCase<"read",    0>;
def OP2Map_Mode_Write   : I32EnumAttrCase<"write",   1>;
def OP2Map_Mode_RW      : I32EnumAttrCase<"rw",      2>;
def OP2Map_Mode_Inc     : I32EnumAttrCase<"inc",     3>;
def OP2Map_Mode_Min     : I32EnumAttrCase<"min",     4>;
def OP2Map_Mode_Max     : I32EnumAttrCase<"max",     5>;
def OP2Map_Mode_ArgMin  : I32EnumAttrCase<"argmin",  6>;
def OP2Map_Mode_ArgMax  : I32EnumAttrCase<"argmax",  7>;
def OP2Map_Mode_Unknown : I32EnumAttrCase<"unknown", 8>;

def OP2Map_AccessModeEnum : I32EnumAttr<
    "AccessMode", "Mesh array access mode", [
      OP2Map_Mode_Read,
      OP2Map_Mode_Write,
      OP2Map_Mode_RW,
      OP2Map_Mode_Inc,
      OP2Map_Mode_Min,
      OP2Map_Mode_Max,
      OP2Map_Mode_ArgMin,
      OP2Map_Mode_ArgMax,
      OP2Map_Mode_Unknown
    ]> {
  let cppNamespace = "::mlir::op2map";
  let genSpecializedAttr = 0;
}

def OP2Map_AccessModeAttr
    : EnumAttr<OP2Map_Dialect, OP2Map_AccessModeEnum, "mode"> {
  let assemblyFormat = "`<` $value `>`";
}

def OP2Map_MapKind_Fixed       : I32EnumAttrCase<"fixed_arity",        0>;
def OP2Map_MapKind_CSR         : I32EnumAttrCase<"csr_variable_arity", 1>;
def OP2Map_MapKind_LinkedList  : I32EnumAttrCase<"linked_list",        2>;
def OP2Map_MapKind_Permutation : I32EnumAttrCase<"permutation",        3>;
def OP2Map_MapKind_Subset      : I32EnumAttrCase<"subset_filter",      4>;
def OP2Map_MapKind_Unknown     : I32EnumAttrCase<"unknown",            5>;

def OP2Map_MapKindEnum : I32EnumAttr<
    "MapKind", "Connectivity mapping structure", [
      OP2Map_MapKind_Fixed,
      OP2Map_MapKind_CSR,
      OP2Map_MapKind_LinkedList,
      OP2Map_MapKind_Permutation,
      OP2Map_MapKind_Subset,
      OP2Map_MapKind_Unknown
    ]> {
  let cppNamespace = "::mlir::op2map";
  let genSpecializedAttr = 0;
}

def OP2Map_MapKindAttr
    : EnumAttr<OP2Map_Dialect, OP2Map_MapKindEnum, "map_kind"> {
  let assemblyFormat = "`<` $value `>`";
}

def OP2Map_AccessAttr : AttrDef<OP2Map_Dialect, "Access"> {
  let mnemonic = "access";
  let summary = "Structured description of a single array/global access inside a loop";
  let parameters = (ins
    "mlir::StringAttr":$target,
    "mlir::StringAttr":$targetKind,
    "AccessMode":$mode,
    "int32_t":$indirectionDepth,
    "mlir::ArrayAttr":$mapChain,
    "mlir::ArrayAttr":$mapCols,
    "mlir::StringAttr":$componentSelector,
    "mlir::ArrayAttr":$calleePath
  );
  let assemblyFormat = [{
    `<` `target` `=` $target `,` `kind` `=` $targetKind `,` `mode` `=` $mode `,`
    `depth` `=` $indirectionDepth `,` `maps` `=` $mapChain `,`
    `cols` `=` $mapCols `,` `comp` `=` $componentSelector `,`
    `callees` `=` $calleePath `>`
  }];
}

def OP2Map_IssueAttr : AttrDef<OP2Map_Dialect, "Issue"> {
  let mnemonic = "issue";
  let summary = "Structured OP2 conformance or analysis diagnostic";
  let parameters = (ins
    "mlir::StringAttr":$code,
    "mlir::StringAttr":$severity,
    "mlir::StringAttr":$detail,
    "mlir::StringAttr":$opKind
  );
  let assemblyFormat = [{
    `<` `code` `=` $code `,` `severity` `=` $severity `,`
    `detail` `=` $detail `,` `op` `=` $opKind `>`
  }];
}

#endif // FUA_OP2MAP_ATTRIBUTES

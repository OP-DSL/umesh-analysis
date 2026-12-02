set(LLVM_TARGET_DEFINITIONS OP2MapOps.td)

mlir_tablegen(OP2MapDialect.h.inc -gen-dialect-decls -dialect=op2map)
mlir_tablegen(OP2MapDialect.cpp.inc -gen-dialect-defs -dialect=op2map)
mlir_tablegen(OP2MapEnums.h.inc -gen-enum-decls)
mlir_tablegen(OP2MapEnums.cpp.inc -gen-enum-defs)
mlir_tablegen(OP2MapAttrDefs.h.inc -gen-attrdef-decls -attrdefs-dialect=op2map)
mlir_tablegen(OP2MapAttrDefs.cpp.inc -gen-attrdef-defs -attrdefs-dialect=op2map)
mlir_tablegen(OP2MapOps.h.inc -gen-op-decls)
mlir_tablegen(OP2MapOps.cpp.inc -gen-op-defs)

add_public_tablegen_target(FUAOP2MapIncGen)

add_llvm_executable(fua-opt
  fua-opt.cpp
)

set_target_properties(fua-opt PROPERTIES ENABLE_EXPORTS ON)

target_link_libraries(fua-opt PRIVATE
  FUARedaction
  FUAAnalysis
  FUAOP2MapDialect
  FIRDialect
  FIRSupport
  HLFIRDialect
  MLIRArithDialect
  MLIRBytecodeReader
  MLIRBytecodeWriter
  MLIRComplexDialect
  MLIRControlFlowDialect
  MLIRDLTIDialect
  MLIRFuncDialect
  MLIRIR
  MLIRLLVMDialect
  MLIRMathDialect
  MLIRMemRefDialect
  MLIROpenMPDialect
  MLIROptLib
  MLIRParser
  MLIRPass
  MLIRSCFDialect
  MLIRSupport
  MLIRUBDialect
)

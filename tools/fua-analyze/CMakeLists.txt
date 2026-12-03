add_llvm_executable(fua-analyze
  fua-analyze.cpp
)

set_target_properties(fua-analyze PROPERTIES ENABLE_EXPORTS ON)

target_link_libraries(fua-analyze PRIVATE
  FUARedaction
  FUAReport
  FUAConversion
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
  MLIRParser
  MLIRPass
  MLIRSCFDialect
  MLIRSupport
  MLIRUBDialect
)

add_mlir_library(FUARedaction
  PARTIAL_SOURCES_INTENDED
  Anonymizer.cpp
  RedactionAuditor.cpp

  LINK_LIBS PUBLIC
  FUAAnalysis
  FUAOP2MapDialect
  FIRDialect
  FIRSupport
  HLFIRDialect
  MLIRArithDialect
  MLIRBytecodeWriter
  MLIRFuncDialect
  MLIRIR
  MLIRParser
  MLIRPass
  MLIRSupport
)

add_mlir_library(FUAConversion
  PARTIAL_SOURCES_INTENDED
  OP2MapRaising.cpp
  OP2MapToUMesh.cpp

  LINK_LIBS PUBLIC
  FUAAnalysis
  FUAOP2MapDialect
  MLIRIR
  MLIRSupport
)

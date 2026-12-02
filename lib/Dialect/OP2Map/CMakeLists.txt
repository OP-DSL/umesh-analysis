add_mlir_library(FUAOP2MapDialect
  PARTIAL_SOURCES_INTENDED
  OP2MapDialect.cpp

  DEPENDS
  FUAOP2MapIncGen

  LINK_LIBS PUBLIC
  MLIRIR
  MLIRParser
  MLIRSupport
  MLIRSideEffectInterfaces
)

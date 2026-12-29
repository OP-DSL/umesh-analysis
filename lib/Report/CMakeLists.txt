add_mlir_library(FUAReport
  PARTIAL_SOURCES_INTENDED
  ReportEmitters.cpp
  AspectsReport.cpp

  LINK_LIBS PUBLIC
  FUAAnalysis
  FUAOP2MapDialect
  MLIRSupport
)

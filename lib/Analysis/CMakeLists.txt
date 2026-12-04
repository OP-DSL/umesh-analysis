add_mlir_library(FUAAnalysis
  PARTIAL_SOURCES_INTENDED
  SymbolicExpr.cpp
  HLFIRInventory.cpp
  LoopAccessAnalysis.cpp
  ProjectManifest.cpp
  DomainHints.cpp
  StorageIdentity.cpp
  CalleeSummary.cpp
  InterproceduralBinding.cpp
  MeshDiscovery.cpp
  RuntimeProfile.cpp

  LINK_LIBS PUBLIC
  FUAOP2MapDialect
  FIRDialect
  FIRSupport
  HLFIRDialect
  MLIRArithDialect
  MLIRControlFlowDialect
  MLIRFuncDialect
  MLIRIR
  MLIRMathDialect
  MLIRParser
  MLIRPass
  MLIRSupport
)

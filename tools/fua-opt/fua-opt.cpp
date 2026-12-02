//===- fua-opt.cpp - MLIR pass & dialect driver for fortran-umesh-analyzer -===//

#include "FUA/Analysis/LoopAccessAnalysis.h"
#include "FUA/Dialect/Dialects.h"
#include "FUA/Redaction/Redaction.h"
#include "mlir/Tools/mlir-opt/MlirOptMain.h"

int main(int argc, char **argv) {
  fua::registerFUALoopAnalysisPass();
  fua::registerFUAAnonymizePass();

  mlir::DialectRegistry registry;
  fua::registerAllFUADialects(registry);

  return mlir::asMainReturnCode(
      mlir::MlirOptMain(argc, argv, "fortran-umesh-analyzer pass driver\n",
                        registry));
}

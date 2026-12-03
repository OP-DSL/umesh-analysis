//===- fua-opt.cpp - MLIR pass & dialect driver for fortran-umesh-analyzer -===//

#include "FUA/Analysis/LoopAccessAnalysis.h"
#include "FUA/Dialect/Dialects.h"
#include "FUA/Redaction/Redaction.h"
#include "mlir/Tools/mlir-opt/MlirOptMain.h"

#ifdef __linux__
#include <sys/resource.h>
#endif

int main(int argc, char **argv) {
#ifdef __linux__
  constexpr rlim_t kDesiredStack = 64ULL * 1024ULL * 1024ULL;
  struct rlimit rl {};
  if (getrlimit(RLIMIT_STACK, &rl) == 0) {
    rlim_t target = kDesiredStack;
    if (rl.rlim_max != RLIM_INFINITY && target > rl.rlim_max)
      target = rl.rlim_max;
    if (rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < target) {
      rl.rlim_cur = target;
      (void)setrlimit(RLIMIT_STACK, &rl);
    }
  }
#endif
  fua::registerFUALoopAnalysisPass();
  fua::registerFUAAnonymizePass();

  mlir::DialectRegistry registry;
  fua::registerAllFUADialects(registry);

  return mlir::asMainReturnCode(
      mlir::MlirOptMain(argc, argv, "fortran-umesh-analyzer pass driver\n",
                        registry));
}

cmake_minimum_required(VERSION 3.20)
project(fortran-umesh-analyzer LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(FUAToolchain)
fua_configure_toolchain()

option(FUA_BUILD_TESTS "Build C++ unit tests and MLIR Lit tests" ON)
set(FUA_OP2_MLIR_DIR "" CACHE PATH "Optional path to op2-mlir for cross-verifying emitted UMesh IR")

add_subdirectory(include)
add_subdirectory(lib)
add_subdirectory(tools)

if(FUA_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

include(GNUInstallDirs)
install(TARGETS fua-analyze fua-opt
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
install(PROGRAMS
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/fua-extract/fua-extract"
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/fua-instrument/fua-instrument"
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/fua-ownership/fua_ownership.py"
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/fua-trace/fua_trace_diff.py"
  DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/fua-extract/fua_extract.py"
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/fua-extract/dep_graph.py"
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/fua-extract/stub_generator.py"
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/fua-extract/fc_wrapper.py"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/fua/fua-extract"
)
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/fua-instrument/fua_instrument.py"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/fua/fua-instrument"
)
install(DIRECTORY
  "${CMAKE_CURRENT_SOURCE_DIR}/runtime/fua_rt"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/fua/runtime"
  USE_SOURCE_PERMISSIONS
)
install(DIRECTORY
  "${CMAKE_CURRENT_SOURCE_DIR}/hints/"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/fua/hints"
)

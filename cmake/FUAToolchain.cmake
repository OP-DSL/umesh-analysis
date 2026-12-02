# Toolchain discovery for LLVM, MLIR, Clang, and Flang (23.x).

macro(fua_configure_toolchain)
  set(FUA_LLVM_PREFIX "" CACHE PATH
      "Install prefix containing LLVM, MLIR, Clang, and Flang (e.g. /usr/lib/llvm-23 or third_party/llvm-install)")

  set(_fua_default_roots
    "${FUA_LLVM_PREFIX}"
    "$ENV{FUA_LLVM_PREFIX}"
    "$ENV{FLANG_INSTALL_PATH}"
    "$ENV{LLVM_INSTALL_PATH}"
    "${PROJECT_SOURCE_DIR}/third_party/llvm-install"
    "/usr/lib/llvm-23"
    "/opt/llvm-23"
    "$ENV{HOME}/MLIR/lib_install/llvm-project-23.1.0-flang"
  )

  # Helper pattern: search lib/cmake/<pkg> and lib64/cmake/<pkg> across candidate prefixes.
  if(NOT DEFINED LLVM_DIR OR "${LLVM_DIR}" STREQUAL "")
    foreach(_root IN LISTS _fua_default_roots)
      foreach(_libdir IN ITEMS "lib" "lib64")
        if(_root AND EXISTS "${_root}/${_libdir}/cmake/llvm/LLVMConfig.cmake")
          set(LLVM_DIR "${_root}/${_libdir}/cmake/llvm" CACHE PATH "Path to LLVMConfig.cmake" FORCE)
          break()
        endif()
      endforeach()
      if(DEFINED LLVM_DIR AND NOT "${LLVM_DIR}" STREQUAL "")
        break()
      endif()
    endforeach()
  endif()

  if(NOT DEFINED MLIR_DIR OR "${MLIR_DIR}" STREQUAL "")
    foreach(_root IN LISTS _fua_default_roots)
      foreach(_libdir IN ITEMS "lib" "lib64")
        if(_root AND EXISTS "${_root}/${_libdir}/cmake/mlir/MLIRConfig.cmake")
          set(MLIR_DIR "${_root}/${_libdir}/cmake/mlir" CACHE PATH "Path to MLIRConfig.cmake" FORCE)
          break()
        endif()
      endforeach()
      if(DEFINED MLIR_DIR AND NOT "${MLIR_DIR}" STREQUAL "")
        break()
      endif()
    endforeach()
  endif()

  if(NOT DEFINED Clang_DIR OR "${Clang_DIR}" STREQUAL "")
    if(DEFINED LLVM_DIR AND EXISTS "${LLVM_DIR}/../clang/ClangConfig.cmake")
      set(Clang_DIR "${LLVM_DIR}/../clang" CACHE PATH "Path to ClangConfig.cmake" FORCE)
    else()
      foreach(_root IN LISTS _fua_default_roots)
        foreach(_libdir IN ITEMS "lib" "lib64")
          if(_root AND EXISTS "${_root}/${_libdir}/cmake/clang/ClangConfig.cmake")
            set(Clang_DIR "${_root}/${_libdir}/cmake/clang" CACHE PATH "Path to ClangConfig.cmake" FORCE)
            break()
          endif()
        endforeach()
        if(DEFINED Clang_DIR AND NOT "${Clang_DIR}" STREQUAL "")
          break()
        endif()
      endforeach()
    endif()
  endif()

  if(NOT DEFINED Flang_DIR OR "${Flang_DIR}" STREQUAL "")
    if(DEFINED FLANG_DIR AND NOT "${FLANG_DIR}" STREQUAL "")
      set(Flang_DIR "${FLANG_DIR}" CACHE PATH "Path to FlangConfig.cmake" FORCE)
    else()
      foreach(_root IN LISTS _fua_default_roots)
        foreach(_libdir IN ITEMS "lib" "lib64")
          if(_root AND EXISTS "${_root}/${_libdir}/cmake/flang/FlangConfig.cmake")
            set(Flang_DIR "${_root}/${_libdir}/cmake/flang" CACHE PATH "Path to FlangConfig.cmake" FORCE)
            break()
          endif()
        endforeach()
        if(DEFINED Flang_DIR AND NOT "${Flang_DIR}" STREQUAL "")
          break()
        endif()
      endforeach()
    endif()
  endif()

  find_package(LLVM CONFIG QUIET)
  find_package(MLIR CONFIG QUIET)
  find_package(Clang CONFIG QUIET)
  find_package(Flang CONFIG QUIET)

  if(NOT LLVM_FOUND OR NOT MLIR_FOUND OR NOT Clang_FOUND OR NOT Flang_FOUND)
    message(FATAL_ERROR
      "Could not find a complete LLVM + MLIR + Clang + Flang installation:\n"
      "  LLVM_FOUND=${LLVM_FOUND} (LLVM_DIR=${LLVM_DIR})\n"
      "  MLIR_FOUND=${MLIR_FOUND} (MLIR_DIR=${MLIR_DIR})\n"
      "  Clang_FOUND=${Clang_FOUND} (Clang_DIR=${Clang_DIR})\n"
      "  Flang_FOUND=${Flang_FOUND} (Flang_DIR=${Flang_DIR})\n\n"
      "To install dependencies on a system without LLVM/Flang:\n"
      "  * Ubuntu 22.04/24.04 or Debian 12/13 (fast binary install):\n"
      "      ./scripts/install-deps-ubuntu.sh\n"
      "  * RHEL/Rocky/macOS/HPC/offline (minimal source bootstrap):\n"
      "      ./scripts/install-llvm-flang.sh\n"
      "  * Pre-installed LLVM/Flang:\n"
      "      cmake -S . -B build -DFUA_LLVM_PREFIX=/path/to/llvm-flang\n"
      "See docs/INSTALL.md for full workflows (including Docker/Apptainer & Conda).")
  endif()

  message(STATUS "Found LLVM ${LLVM_PACKAGE_VERSION} (${LLVM_DIR})")
  message(STATUS "Found MLIR (${MLIR_DIR})")
  message(STATUS "Found Flang (${FLANG_INSTALL_PREFIX})")

  list(APPEND CMAKE_MODULE_PATH "${MLIR_CMAKE_DIR}")
  list(APPEND CMAKE_MODULE_PATH "${LLVM_CMAKE_DIR}")
  include(TableGen)
  include(AddLLVM)
  include(AddMLIR)
  include(HandleLLVMOptions)

  include_directories(SYSTEM
    ${LLVM_INCLUDE_DIRS}
    ${MLIR_INCLUDE_DIRS}
    ${FLANG_INCLUDE_DIRS}
  )
  include_directories(
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_BINARY_DIR}/include"
  )
  link_directories(${LLVM_LIBRARY_DIRS})
  add_definitions(${LLVM_DEFINITIONS})

  if(NOT LLVM_ENABLE_RTTI)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>)
  endif()

  find_program(FUA_FLANG_EXECUTABLE NAMES flang flang-23
    HINTS "${FLANG_INSTALL_PREFIX}/bin" "${LLVM_TOOLS_BINARY_DIR}" "${FUA_LLVM_PREFIX}/bin")
  find_program(FUA_FILECHECK_EXECUTABLE NAMES FileCheck FileCheck-23
    HINTS "${LLVM_TOOLS_BINARY_DIR}" "${FLANG_INSTALL_PREFIX}/bin" "${FUA_LLVM_PREFIX}/bin")
  find_program(FUA_NOT_EXECUTABLE NAMES not not-23
    HINTS "${LLVM_TOOLS_BINARY_DIR}" "${FLANG_INSTALL_PREFIX}/bin" "${FUA_LLVM_PREFIX}/bin")
  find_program(FUA_PYTHON_EXECUTABLE NAMES python3 REQUIRED)

  message(STATUS "Flang executable: ${FUA_FLANG_EXECUTABLE}")
  message(STATUS "FileCheck executable: ${FUA_FILECHECK_EXECUTABLE}")
endmacro()

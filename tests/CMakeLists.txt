# Test configuration for C++ unit tests and MLIR FileCheck tests.

if(FUA_FILECHECK_EXECUTABLE)
  add_test(
    NAME lit_op2map_roundtrip
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/run_filecheck.py"
      --tool "$<TARGET_FILE:fua-opt>"
      --filecheck "${FUA_FILECHECK_EXECUTABLE}"
      --input "${CMAKE_CURRENT_SOURCE_DIR}/lit/op2map_roundtrip.mlir"
  )

  add_test(
    NAME lit_direct_and_indirect_op2
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/run_filecheck.py"
      --tool "$<TARGET_FILE:fua-opt>"
      --tool-arg=--fua-loop-analysis
      --filecheck "${FUA_FILECHECK_EXECUTABLE}"
      --input "${CMAKE_CURRENT_SOURCE_DIR}/lit/direct_and_indirect_op2.mlir"
  )

  add_test(
    NAME lit_non_op2_and_near_miss
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/run_filecheck.py"
      --tool "$<TARGET_FILE:fua-opt>"
      --tool-arg=--fua-loop-analysis
      --filecheck "${FUA_FILECHECK_EXECUTABLE}"
      --input "${CMAKE_CURRENT_SOURCE_DIR}/lit/non_op2_and_near_miss.mlir"
  )

  add_test(
    NAME lit_argmin_and_whole_array
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/run_filecheck.py"
      --tool "$<TARGET_FILE:fua-opt>"
      --tool-arg=--fua-loop-analysis
      --filecheck "${FUA_FILECHECK_EXECUTABLE}"
      --input "${CMAKE_CURRENT_SOURCE_DIR}/lit/argmin_and_whole_array.mlir"
  )

  add_test(
    NAME lit_redaction_zero_leak
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/run_filecheck.py"
      --tool "$<TARGET_FILE:fua-opt>"
      --tool-arg=--fua-anonymize
      --filecheck "${FUA_FILECHECK_EXECUTABLE}"
      --input "${CMAKE_CURRENT_SOURCE_DIR}/lit/redaction_zero_leak.mlir"
  )

  add_test(
    NAME lit_redaction_preserves_diagnostic
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/run_filecheck.py"
      --tool "$<TARGET_FILE:fua-opt>"
      --tool-arg=--fua-anonymize
      --tool-arg=--fua-loop-analysis
      --filecheck "${FUA_FILECHECK_EXECUTABLE}"
      --input "${CMAKE_CURRENT_SOURCE_DIR}/lit/redaction_preserves_diag.mlir"
  )

  add_test(
    NAME lit_perm_write_and_oop_ptr
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/run_filecheck.py"
      --tool "$<TARGET_FILE:fua-opt>"
      --tool-arg=--fua-loop-analysis
      --filecheck "${FUA_FILECHECK_EXECUTABLE}"
      --input "${CMAKE_CURRENT_SOURCE_DIR}/lit/perm_write_and_oop_ptr.mlir"
  )

  add_test(
    NAME lit_redaction_oop_dispatch
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/run_filecheck.py"
      --tool "$<TARGET_FILE:fua-opt>"
      --tool-arg=--fua-anonymize
      --filecheck "${FUA_FILECHECK_EXECUTABLE}"
      --input "${CMAKE_CURRENT_SOURCE_DIR}/lit/redaction_oop_dispatch.mlir"
  )

  add_test(
    NAME lit_console_vs_file_io
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/run_filecheck.py"
      --tool "$<TARGET_FILE:fua-opt>"
      --tool-arg=--fua-loop-analysis
      --filecheck "${FUA_FILECHECK_EXECUTABLE}"
      --input "${CMAKE_CURRENT_SOURCE_DIR}/lit/console_vs_file_io.mlir"
  )
endif()

add_test(
  NAME e2e_interproc_and_redaction
  COMMAND ${FUA_PYTHON_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/run_interproc_e2e.py"
    --fua-analyze "$<TARGET_FILE:fua-analyze>"
    --fua-opt "$<TARGET_FILE:fua-opt>"
    --input "${CMAKE_CURRENT_SOURCE_DIR}/integration/interproc_end2end.mlir"
)

add_test(
  NAME unit_extract_security
  COMMAND ${FUA_PYTHON_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/unit/test_extract_security.py"
    --tools-dir "${CMAKE_SOURCE_DIR}/tools/fua-extract"
)

if(FUA_FLANG_EXECUTABLE)
  get_filename_component(_fua_flang_bin_dir "${FUA_FLANG_EXECUTABLE}" DIRECTORY)
  get_filename_component(_fua_flang_root "${_fua_flang_bin_dir}" DIRECTORY)
  add_test(
    NAME e2e_fortran_smoke
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/run_fortran_smoke.py"
      --fua-extract "${CMAKE_SOURCE_DIR}/tools/fua-extract/fua_extract.py"
      --fua-analyze "$<TARGET_FILE:fua-analyze>"
      --fua-opt "$<TARGET_FILE:fua-opt>"
      --fixture-dir "${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
      --flang-root "${_fua_flang_root}"
  )

  add_test(
    NAME e2e_extract_resilience
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/run_extract_resilience.py"
      --fua-extract "${CMAKE_SOURCE_DIR}/tools/fua-extract/fua_extract.py"
      --fua-analyze "$<TARGET_FILE:fua-analyze>"
      --fua-opt "$<TARGET_FILE:fua-opt>"
      --flang-root "${_fua_flang_root}"
  )

  add_test(
    NAME e2e_instrument_runtime
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/run_instrument_runtime.py"
      --fua-extract "${CMAKE_SOURCE_DIR}/tools/fua-extract/fua_extract.py"
      --fua-analyze "$<TARGET_FILE:fua-analyze>"
      --fua-instrument "${CMAKE_SOURCE_DIR}/tools/fua-instrument/fua_instrument.py"
      --fua-opt "$<TARGET_FILE:fua-opt>"
      --flang-root "${_fua_flang_root}"
  )

  add_test(
    NAME e2e_loop_patterns
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/run_loop_patterns.py"
      --fua-analyze "$<TARGET_FILE:fua-analyze>"
      --fixture-dir "${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
      --flang-root "${_fua_flang_root}"
  )

  add_test(
    NAME e2e_runtime_csr
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/run_runtime_csr.py"
      --fua-extract "${CMAKE_SOURCE_DIR}/tools/fua-extract/fua_extract.py"
      --fua-analyze "$<TARGET_FILE:fua-analyze>"
      --fua-instrument "${CMAKE_SOURCE_DIR}/tools/fua-instrument/fua_instrument.py"
      --fua-opt "$<TARGET_FILE:fua-opt>"
      --fixture-dir "${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
      --flang-root "${_fua_flang_root}"
  )

  add_test(
    NAME e2e_ownership
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/run_ownership.py"
      --fua-extract "${CMAKE_SOURCE_DIR}/tools/fua-extract/fua_extract.py"
      --fua-analyze "$<TARGET_FILE:fua-analyze>"
      --fua-instrument "${CMAKE_SOURCE_DIR}/tools/fua-instrument/fua_instrument.py"
      --fua-ownership "${CMAKE_SOURCE_DIR}/tools/fua-ownership/fua_ownership.py"
      --fua-trace-diff "${CMAKE_SOURCE_DIR}/tools/fua-trace/fua_trace_diff.py"
      --fua-opt "$<TARGET_FILE:fua-opt>"
      --fixture-dir "${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
      --flang-root "${_fua_flang_root}"
  )
  add_test(
    NAME e2e_redaction_main
    COMMAND ${FUA_PYTHON_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/run_redaction_main.py"
      --fua-extract "${CMAKE_SOURCE_DIR}/tools/fua-extract/fua_extract.py"
      --fua-analyze "$<TARGET_FILE:fua-analyze>"
      --fua-opt "$<TARGET_FILE:fua-opt>"
      --fixture-dir "${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
      --flang-root "${_fua_flang_root}"
  )
  set_tests_properties(e2e_runtime_csr e2e_ownership
    PROPERTIES SKIP_RETURN_CODE 77)
endif()

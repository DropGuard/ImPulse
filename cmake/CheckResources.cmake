# The Python calculator is shared by direct lint, CMake, and check entry points.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/check_resources.py" --jobs
    RESULT_VARIABLE _budget_status OUTPUT_VARIABLE QIMGV_CHECK_JOBS
    ERROR_VARIABLE _budget_error OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _budget_status EQUAL 0)
    message(FATAL_ERROR "Cannot determine check budget: ${_budget_error}")
endif()
message(STATUS "Check process budget: ${QIMGV_CHECK_JOBS} (scripts/check_resources.py)")
set(QIMGV_RESOURCE_ENV "CARGO_BUILD_JOBS=1;RUST_TEST_THREADS=1;OMP_NUM_THREADS=1;OPENBLAS_NUM_THREADS=1")
# Every native incremental analysis runs inside its compile edge. Even a direct
# build with a larger -j cannot launch more than this many such edges.
set_property(GLOBAL APPEND PROPERTY JOB_POOLS qimgv_compile=${QIMGV_CHECK_JOBS})
set(CMAKE_JOB_POOL_COMPILE qimgv_compile)
set(CMAKE_AUTOGEN_PARALLEL 1)

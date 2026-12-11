# Wall-clock limits belong to the work a CTest process performs. A Qt process
# runs one case; lint, compiler probes and Cargo checks run a whole batch.
# Normal Qt cases measured below four seconds on Linux and Windows. Thirty
# seconds leaves room for their 10/15-second assertions to diagnose a failure
# and release workers before CTest terminates the process tree.
set(QIMGV_TEST_TIMEOUT_MULTIPLIER 1)
if(QIMGV_SANITIZERS)
    set(QIMGV_TEST_TIMEOUT_MULTIPLIER 3)
endif()
math(EXPR QIMGV_TEST_CASE_TIMEOUT "30 * ${QIMGV_TEST_TIMEOUT_MULTIPLIER}")
math(EXPR QIMGV_TEST_DISCOVERY_TIMEOUT "15 * ${QIMGV_TEST_TIMEOUT_MULTIPLIER}")

set(QIMGV_TEST_RULE_TIMEOUT 30)
set(QIMGV_TEST_TOOL_TIMEOUT 60)
# The driver launches multiple real Clazy/tidy/cppcheck passes; on the Windows
# CI runner it can take 56s without suite-level contention.
set(QIMGV_TEST_LINT_DRIVER_TIMEOUT 120)
set(QIMGV_TEST_COMPILE_TIMEOUT 120)
# Three real Qt analysis passes compare split, automatic and explicit modes.
set(QIMGV_TEST_BUNDLE_TIMEOUT 180)
set(QIMGV_TEST_CARGO_TIMEOUT 180)
# Complete uncached scans also run on memory-limited machines with two workers.
set(QIMGV_TEST_LINT_TIMEOUT 3600)
set(QIMGV_TEST_MIRI_TIMEOUT 900)

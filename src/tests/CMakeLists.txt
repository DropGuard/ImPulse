find_package(Qt6 REQUIRED COMPONENTS Test Widgets)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
# GoogleTest is a build dependency like Qt Test and Python3 above: the suites
# on it get discovery and per-case processes from the framework instead of from
# a hand-written harness. CONFIG mode, because Debian/Ubuntu ship
# GTestConfig.cmake and no FindGTest module paths this CMake resolves.
find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

# The one gtest entry point (qt_gtest_main.cpp): offscreen platform, the
# application object, InitGoogleTest. Test-wide setup is added there once, not
# in fifteen copies of main; a binary's own pre-run step is a
# ::testing::Environment in its sources (engine_stack_main.cpp).
#
# OBJECT, not STATIC: every gtest binary links this object whether or not it
# needs a main, so a second `int main` anywhere in a suite is a duplicate
# symbol at link time ("multiple definition of `main'", measured). The linker
# owns the one-main rule; a static archive would only pull main in when the
# binary lacked one, silently letting a second main win.
add_library(qimgv_gtest_main OBJECT qt_gtest_main.cpp)
# qimgv_sanitizers: main was compiled inside each suite's own TU before, and so
# instrumented with the rest of it in a sanitizer tree; it stays instrumented.
target_link_libraries(qimgv_gtest_main PUBLIC GTest::gtest Qt6::Widgets PRIVATE qimgv_sanitizers)

# gtest and gmock ship as separate packages (libgtest-dev / libgmock-dev) and
# separate CMake targets. Every suite links both through this one name so a
# new suite cannot silently end up without the mock library, or without the
# shared main.
set(QIMGV_GTEST_TARGETS qimgv_gtest_main GTest::gtest GTest::gmock)

include_directories(${CMAKE_SOURCE_DIR})

# Rust engine contract smoke test (pure C ABI, no Qt needed)
add_executable(engine_contract_tests test_engine_contract.cpp)
target_link_libraries(engine_contract_tests PRIVATE qimgv_engine_ffi qimgv_sanitizers)
target_include_directories(engine_contract_tests PRIVATE ${CMAKE_SOURCE_DIR}/engine/qimgv-engine-ffi/include)
# Match the suite's sanitizer policy; keep time for diagnostics and teardown.
math(EXPR ENGINE_CONTRACT_WAIT_MS "5000 * ${QIMGV_TEST_TIMEOUT_MULTIPLIER}")
target_compile_definitions(engine_contract_tests PRIVATE QIMGV_CONTRACT_WAIT_MS=${ENGINE_CONTRACT_WAIT_MS})
# The TSan tree's named noise baseline, wired where the tests are registered so
# it is machine-absorbed rather than read by a human each run: the mixed binary
# reports only the uninstrumented side (qimgv_engine / Rust std — see
# tsan-noise.supp for why that is undecidable rather than informative), and the
# "thread leak" reports are joins TSan never recorded (pthread_clockjoin_np —
# the same upstream gap behind the QThreadPool CHECK). A no-op in every other
# tree: TSAN_OPTIONS is only read by the TSan runtime.
# Defined BEFORE the first set_tests_properties that uses it: it once sat below
# ENGINE_CONTRACT's, so that suite's property expanded to an empty string and
# the whole baseline silently never applied there — 32 engine-boundary reports
# a run, looking exactly like the residue the baseline exists to absorb.
set(TSAN_ENV "TSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tsan-noise.supp:report_thread_leaks=0")
# Every test's shared environment, the property each registration passes as
# ENVIRONMENT. On Windows it also carries the toolchain's bin dir on PATH:
# msys2 keeps those DLLs OUT of the machine's global PATH (they would shadow
# other software's zlib1.dll and friends), so a test binary launched by ctest
# dies with STATUS_DLL_NOT_FOUND unless the invoking shell happened to be the
# toolchain's own — an implicit context, the exact thing the hook already
# refuses for cmake/ctest/python ("the configure-time cache records the exact
# binaries the tree was configured with"). The DLL directory is recorded here
# at configure time, next to the compiler; the caller's PATH is snapshotted at
# configure too, which is the same policy: a test runs against what the tree
# was configured with, not with whatever the invoking shell has. List
# separation survives as \; inside the element; ctest unescapes on delivery.
if(WIN32)
    get_filename_component(_toolchain_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    string(REPLACE ";" "\\;" _configure_path "$ENV{PATH}")
    set(TEST_ENV "${TSAN_ENV};PATH=${_toolchain_bin}\\;${_configure_path}")
else()
    set(TEST_ENV "${TSAN_ENV}")
endif()
# Tests capture Qt messages through stderr, including on headless Windows.
list(APPEND TEST_ENV "QT_FORCE_STDERR_LOGGING=1")
# The last element is a sentinel. It makes TEST_ENV a list of at least two on
# every platform, so TEST_ENV_REACHES_EVERY_CASE always has an element after
# the first to lose -- the position CMake 4.2's gtest_discover_tests drops.
list(APPEND TEST_ENV "QIMGV_TEST_ENV=1")

# Every gtest binary registers through here, because gtest_discover_tests
# hands PROPERTIES to the discovery script in two different ways, measured on
# the two dev boxes:
#   - CMake 4.2 (Linux) splices them into set_tests_properties unquoted, so an
#     ENVIRONMENT value of several elements became ENVIRONMENT <first> plus
#     stray "properties" named after the rest; the discovered cases got
#     TSAN_OPTIONS and nothing else. Escaping each `;` keeps the value one
#     element, and ctest unescapes it on delivery.
#   - CMake 4.5 (Windows) wraps each property in [[...]] (list(JOIN ...)), and
#     set_tests_properties splits the bracketed value itself. There an escaped
#     `;` survives literally and fuses the whole list into ONE element (the
#     first version of this function did exactly that: 459 cases with a
#     single "TSAN_OPTIONS=...;PATH=...;QIMGV_TEST_ENV=1" variable).
# So the module installed with this CMake is asked which shape it has, rather
# than a version number guessed. TEST_ENV_REACHES_EVERY_CASE checks the result
# on whichever box runs it.
file(READ "${CMAKE_ROOT}/Modules/GoogleTestAddTests.cmake" _gtest_add_tests_src)
string(FIND "${_gtest_add_tests_src}" "list(JOIN arg_TEST_PROPERTIES" _gtest_brackets_properties)
if(_gtest_brackets_properties EQUAL -1)
    set(QIMGV_GTEST_ESCAPE_ENV ON)
else()
    set(QIMGV_GTEST_ESCAPE_ENV OFF)
endif()
message(STATUS "gtest discovery: escape TEST_ENV separators = ${QIMGV_GTEST_ESCAPE_ENV}")
function(qimgv_gtest_discover target)
    set(env "${TEST_ENV}")
    if(QIMGV_GTEST_ESCAPE_ENV)
        string(REPLACE ";" "\;" env "${TEST_ENV}")
    endif()
    # Use the suite's own parameter names; raw aggregate pretty values contain
    # process addresses and differ between CMake versions.
    gtest_discover_tests(${target} DISCOVERY_TIMEOUT ${QIMGV_TEST_DISCOVERY_TIMEOUT} NO_PRETTY_VALUES ${ARGN}
        PROPERTIES ENVIRONMENT "${env}" TIMEOUT ${QIMGV_TEST_CASE_TIMEOUT}
                   LABELS "suite_${target}")
endfunction()

add_test(NAME ENGINE_CONTRACT COMMAND engine_contract_tests)
set_tests_properties(ENGINE_CONTRACT PROPERTIES LABELS suite_engine_contract_tests ENVIRONMENT "${TEST_ENV}" TIMEOUT ${QIMGV_TEST_CASE_TIMEOUT})

# Engine stack integration: EngineBridge pump + DirectoryManager async wiring.
# Links qimgv_model (and the layers below it) — the same objects the executable
# is built from — so a test
# that touches another component costs nothing to add.
# One class per domain, one binary. 49 slots in a single 1371-line TU meant every
# edit recompiled the whole suite, and the fifteen "layer" comments in it were
# file boundaries that never became files.
add_executable(engine_stack_tests
    engine_stack_main.cpp
    listing_tests.cpp
    wire_format_tests.cpp
    folder_boundary_tests.cpp
    decode_tests.cpp
    pixel_handoff_tests.cpp
    document_input_tests.cpp
    settings_tests.cpp
    filelog_tests.cpp
    machinery_tests.cpp
    components_tests.cpp
    thumbnail_store_tests.cpp
    thumbnailer_tests.cpp
    workerpool_tests.cpp
    fileops_tests.cpp
    image_ops_tests.cpp
    edit_draft_store_tests.cpp
    infra_tests.cpp)
# USE_EXIV2 arrives with qimgv_base's PUBLIC compile definitions: one answer
# to "is Exiv2 available" for every target, instead of each restating it.
# qimgv_engine_access by name: the model links it PRIVATE (src/CMakeLists.txt),
# and these suites drive EngineBridge and DirectoryManager directly
target_link_libraries(engine_stack_tests PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_model qimgv_engine_access)
# engine_stack_fixture.h audits the C ABI directly, so these suites name the
# FFI include directory themselves: no layer hands it out any more.
target_include_directories(engine_stack_tests PRIVATE ${CMAKE_SOURCE_DIR}/engine/qimgv-engine-ffi/include)
qimgv_gtest_discover(engine_stack_tests)

# Core-level navigation: links the widget tree too, so a real Core can be built
# and driven under the offscreen platform. OBJECT libraries do not re-export each
# other's objects, so both are listed — the same pair the executable links.
add_executable(core_nav_tests core_nav_tests.cpp core_test_helpers.h)
target_link_libraries(core_nav_tests PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_app qimgv_resources)
qimgv_gtest_discover(core_nav_tests)

# The scheduling trail (utils/schedlog.h) is armed by the shared main
# (qt_gtest_main.cpp), and it must actually reach a test's output: a rule that
# silently stopped applying would leave every future failure as unreadable as
# before. One real case, its output searched for the nav layer's line; its own
# [ FAILED ] still fails it, since a pass regex alone ignores the exit code.
#
# Not armed through TEST_ENV: gtest_discover_tests flattens PROPERTIES into
# key/value pairs, so a multi-element ENVIRONMENT list loses every element
# after the first. Measured on Linux with this block's first version: the
# discovered cases received TSAN_OPTIONS alone and a property literally named
# "QT_LOGGING_RULES=...", while this add_test case got all three - a green
# self-check over a trail no gtest case had.
add_test(NAME SCHED_LOG_REACHES_OUTPUT
         COMMAND core_nav_tests --gtest_filter=TestCoreNav.theFullResUpgradeWaitsForTheDwell)
set_tests_properties(SCHED_LOG_REACHES_OUTPUT PROPERTIES LABELS suite_core_nav_tests ENVIRONMENT "${TEST_ENV}" TIMEOUT ${QIMGV_TEST_CASE_TIMEOUT}
    PASS_REGULAR_EXPRESSION "qimgv\\.sched\\.nav: dwell scheduled"
    FAIL_REGULAR_EXPRESSION "\\[  FAILED  \\]")

# Link-level layering, in the default build. Each layer is linked alone,
# whole-archive, into a program that does nothing: every object file of the
# layer is pulled in, so a call into a layer it does not link (a higher one)
# is an undefined symbol and the build fails. A normal static link would only
# pull the objects something references and could not see it.
foreach(layer base engine_access animation_decode model widgets controllers app)
    add_executable(layer_link_${layer} layer_link_main.cpp)
    target_link_libraries(layer_link_${layer} PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,qimgv_${layer}>")
endforeach()

# ---- the LLVM idiom: the tests are build targets, and the check targets fuse
# the build in front of the run. A green suite on a stale binary is not
# evidence — three encounters in one session were the prompt — so "run the
# tests" is a build-system target whose dependencies the build system itself
# guarantees. No wrapper script can say that from outside the graph.
#   cmake --build build --target check              # everything ctest knows
#   cmake --build build --target check-crop_tests   # one suite, incremental
# The cp/mv mtime trap keeps its documented ritual: no target can see a lie
# the file system tells the build system.

set(CPP_TEST_TARGETS
    engine_contract_tests engine_stack_tests animation_decode_tests animation_tests animationsession_tests animation_viewer_tests
    core_nav_tests core_fileops_tests fileops_service_tests core_delivery_tests cold_open_tests gui_widget_tests
    crop_tests grid_tests shortcut_resolver_tests shortcut_delivery_tests overlay_keys_tests
    presenter_tests edit_save_tests slideshow_tests clipboard_tests print_tests
    shortcut_persistence_tests shortcut_registry_tests shortcut_dialog_tests
    harness_sanity_tests)

set(QIMGV_TEST_JOBS 4 CACHE STRING "Parallel CTest processes used by the check target")
add_custom_target(check
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure --no-tests=error
            -C "$<CONFIG>" -j${QIMGV_TEST_JOBS}
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    DEPENDS ${CPP_TEST_TARGETS}
    USES_TERMINAL)
# Not only the test binaries: two checks are about the rest of the build. The
# layer_link_* programs fail at link time, and an upward include fails at
# compile time, so both are only a check if check builds every layer and the
# executable. Measured: with the test binaries alone, the Windows check never
# compiled main.cpp or one layer_link program.
add_dependencies(check qimgv)
foreach(layer base engine_access animation_decode model widgets controllers app)
    add_dependencies(check layer_link_${layer})
endforeach()

# Single-suite checks use the same CTest registrations as the complete check.
foreach(t IN LISTS CPP_TEST_TARGETS)
    add_custom_target(check-${t}
        COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure --no-tests=error
                -C "$<CONFIG>" -j${QIMGV_TEST_JOBS} -L "^suite_${t}$"
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        DEPENDS ${t}
        USES_TERMINAL
        VERBATIM)
endforeach()

# The shortcut suites are one concern each: the resolver's tables, the
# window-delivery legs, the config's round trip, the registry and its law,
# and the settings dialog's own page.
foreach(suite grid_tests slideshow_tests clipboard_tests print_tests overlay_keys_tests crop_tests presenter_tests edit_save_tests
              shortcut_resolver_tests shortcut_delivery_tests shortcut_persistence_tests shortcut_registry_tests shortcut_dialog_tests)
    add_executable(${suite} ${suite}.cpp core_test_helpers.h)
    target_link_libraries(${suite} PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_app qimgv_resources)
    if(suite STREQUAL "clipboard_tests")
        # QSimpleDrag's nested event loop needs the minimal platform; keep this
        # case in the normal suite without having a test launch its own binary.
        set(nested_drag_case "TestClipboard.destroyingTheDragSourceCancelsItsNestedEventLoop")
        qimgv_gtest_discover(${suite} TEST_FILTER "-${nested_drag_case}")
        qimgv_gtest_discover(${suite} TEST_FILTER "${nested_drag_case}" EXTRA_ARGS -platform minimal)
    else()
        qimgv_gtest_discover(${suite})
    endif()
endforeach()

# Playback's codec contract is checked independently of the model/widget
# archives. The API include root remains private to its direct consumers.
add_executable(animation_decode_tests animation_decode_tests.cpp)
target_link_libraries(animation_decode_tests PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_animation_decode qimgv_base)
qimgv_gtest_discover(animation_decode_tests)

add_executable(animation_tests animation_tests.cpp)
target_link_libraries(animation_tests PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_model)
qimgv_gtest_discover(animation_tests)

add_executable(animationsession_tests animationsession_tests.cpp)
target_link_libraries(animationsession_tests PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_model)
qimgv_gtest_discover(animationsession_tests)

add_executable(animation_viewer_tests animation_viewer_tests.cpp)
target_link_libraries(animation_viewer_tests PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_widgets qimgv_resources)
qimgv_gtest_discover(animation_viewer_tests)

# Core's file operations: copy, move, rename, delete and trash driven through
# scripted dialogs. Same object libraries as CORE_NAV, and after the delivery
# split the boundary its header claims holds: no engine listing is read, so it
# runs as its own binary with its own fixture domain.
add_executable(core_fileops_tests core_fileops_tests.cpp core_test_helpers.h)
target_link_libraries(core_fileops_tests PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_app qimgv_resources)
target_include_directories(core_fileops_tests PRIVATE ${CMAKE_SOURCE_DIR}/engine/qimgv-engine-ffi/include)
qimgv_gtest_discover(core_fileops_tests)

# The asynchronous file-operation plan/executor: model-layer tests keep pool,
# scan, conflict parking and cancellation independent of the widget tree.
add_executable(fileops_service_tests fileops_service_tests.cpp)
target_link_libraries(fileops_service_tests PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_model)
qimgv_gtest_discover(fileops_service_tests)

# What Core delivers, when, and what it retires: the display pipeline, the
# commands' UI-thread decode guard, the listing's convergence with the disk,
# the reload/redelivery and settled barrier, and the scaling hand-off. The
# same object libraries and a fixture domain of its own.
add_executable(core_delivery_tests core_delivery_tests.cpp core_test_helpers.h)
target_link_libraries(core_delivery_tests PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_app qimgv_resources)
target_include_directories(core_delivery_tests PRIVATE ${CMAKE_SOURCE_DIR}/engine/qimgv-engine-ffi/include)
qimgv_gtest_discover(core_delivery_tests)

# The cold open and the named open's lifecycle: the provisional frame, the
# landing that adopts or refuses it, and the reveal. The same object libraries
# as CORE_NAV and a fixture domain of its own - the cluster reads straight-line
# after the open, where what already happened is provable without waiting.
add_executable(cold_open_tests cold_open_tests.cpp core_test_helpers.h)
target_link_libraries(cold_open_tests PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_app qimgv_resources)
qimgv_gtest_discover(cold_open_tests)

# The widget surfaces: overlays, panels, the grid's keyboard and drag, the
# settings dialog. Same object libraries, but nothing here builds a Core — this
# suite exists so the checks that only need a widget do not pay for an engine,
# a watcher and an async listing, and so a failure names the surface.
add_executable(gui_widget_tests gui_widget_tests.cpp core_test_helpers.h)
target_link_libraries(gui_widget_tests PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_app qimgv_resources)
qimgv_gtest_discover(gui_widget_tests)

# Every Python test runs under PEP 597: an I/O call that falls back to the
# locale's encoding (cp936 on the Windows box, UTF-8 here) raises instead of
# reading fine on one platform and dying on the other. The variables are
# inherited, so the lint.py children of LINT_CACHE run under them too.
# ENCODING_RULES below is the static half, for branches that never run here.
set(PY_TEST_ENV "PYTHONPATH=;PYTHONWARNDEFAULTENCODING=1;PYTHONWARNINGS=error::EncodingWarning;${TEST_ENV}")

# Run the actual application: Qt's help/version/error exits bypass stack
# destructors, so in-process parser tests cannot catch startup cleanup warnings.
add_test(NAME CLI_STARTUP
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/cli_startup_tests.py $<TARGET_FILE:qimgv>)
set_tests_properties(CLI_STARTUP PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" TIMEOUT ${QIMGV_TEST_TOOL_TIMEOUT})

# executable architecture rules (ArchUnit-style) that are about text: the FFI
# vocabulary, settings derefs off the UI thread, key doors, owners
add_test(NAME ARCH_RULES
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/architecture_rules.py)
set_tests_properties(ARCH_RULES PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" TIMEOUT ${QIMGV_TEST_RULE_TIMEOUT})

# Include direction between the layers: each layer is a directory and an
# include root, so what a layer can include is its set of include directories
# (src/CMakeLists.txt). CMake knows that set at generate time, transitive
# usage requirements included; this writes it out per layer, and
# layer_roots.py compares it with the table a reviewer reads. The compiler
# enforces the set on every include line; the spellings that get around it
# ("../", absolute, macro) are R20 in architecture_rules.py.
set(_layer_roots "")
foreach(layer base engine_access animation_decode model widgets controllers app)
    string(APPEND _layer_roots
        "${layer}\t$<JOIN:$<TARGET_PROPERTY:qimgv_${layer},INCLUDE_DIRECTORIES>,\t>\n")
endforeach()
string(APPEND _layer_roots "exe\t$<JOIN:$<TARGET_PROPERTY:qimgv,INCLUDE_DIRECTORIES>,\t>\n")
file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/layer_roots-$<CONFIG>.txt CONTENT "${_layer_roots}")
add_test(NAME LAYER_ROOTS
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/layer_roots.py
                 ${CMAKE_BINARY_DIR}/layer_roots-$<CONFIG>.txt ${CMAKE_BINARY_DIR})
set_tests_properties(LAYER_ROOTS PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" TIMEOUT ${QIMGV_TEST_RULE_TIMEOUT})
# Also compile temporary translation units using each production target's real
# command. This catches implicit/compiler-added search roots the manifest does
# not contain, with both successful includes and forbidden-header probes.
add_test(NAME LAYER_COMPILE
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/layer_compile.py
                 ${CMAKE_BINARY_DIR} $<CONFIG>)
set_tests_properties(LAYER_COMPILE PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" TIMEOUT ${QIMGV_TEST_COMPILE_TIMEOUT})

# The harness proving itself: that a timed-out wait is a real failure and that
# QTest's assertion macros are unusable in a gtest translation unit. Without
# this, a migration that turned every asynchronous assertion into a silent
# no-op would look exactly like a green suite.
add_executable(harness_sanity_tests harness_sanity_tests.cpp)
target_link_libraries(harness_sanity_tests PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test Qt6::Widgets)
qimgv_gtest_discover(harness_sanity_tests)

# the tree's style, as a test rather than only as a pre-commit stage: a
# skipped hook leaves no trace in the history (that is how the Windows port's
# fifteen hand-formatted files arrived), while a skip here is recorded in the
# run and a pass here covers the whole tree, not the staged subset.
add_test(NAME FORMAT_RULES
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/format_rules.py)
set_tests_properties(FORMAT_RULES PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" SKIP_RETURN_CODE 77 TIMEOUT ${QIMGV_TEST_RULE_TIMEOUT})

# lint cache contract: cold==warm, header fan-out, include shadowing. Skips
# (77) where the lint tools are not installed — the gate itself needs them,
# but a bare configure-and-test should not fail on their absence.
add_test(NAME LINT_CACHE
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/lint_cache_test.py)
set_tests_properties(LINT_CACHE PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" SKIP_RETURN_CODE 77 TIMEOUT ${QIMGV_TEST_TOOL_TIMEOUT})

# lint worker count: LINT_JOBS and free memory reach every pass, and every
# pool in lint.py is sized by lint_workers(). Pure arithmetic plus a source
# scan, no tools — it never skips.
add_test(NAME LINT_JOBS
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/lint_jobs_test.py)
set_tests_properties(LINT_JOBS PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" TIMEOUT ${QIMGV_TEST_RULE_TIMEOUT})

# every text-mode I/O call in the tree's Python names its encoding, checked on
# the AST so a Windows-only or /proc-only branch is seen from Linux too. No
# tools: it never skips.
add_test(NAME ENCODING_RULES
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/encoding_rules.py)
set_tests_properties(ENCODING_RULES PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" TIMEOUT ${QIMGV_TEST_RULE_TIMEOUT})

# every registered case received TEST_ENV whole: read from ctest's own record
# of each case, not from either registration path (test_env_rules.py says why)
add_test(NAME TEST_ENV_REACHES_EVERY_CASE
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/test_env_rules.py ${CMAKE_CTEST_COMMAND}
                 ${QIMGV_TEST_CASE_TIMEOUT} ${CPP_TEST_TARGETS} --config=$<CONFIG>
         WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
set_tests_properties(TEST_ENV_REACHES_EVERY_CASE PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" TIMEOUT ${QIMGV_TEST_RULE_TIMEOUT})

# The flip-flight instrument: manual measurement, never a gate. Drives real
# navigation over a large-image directory at keyboard rate and prints
# stop-point latency plus delivery classification for preload tuning.
# Not a test: it asserts nothing, and its runtime is fixture-generation bound.
add_executable(flipbench EXCLUDE_FROM_ALL flipbench.cpp)
target_link_libraries(flipbench PRIVATE Qt6::Test qimgv_app qimgv_resources)

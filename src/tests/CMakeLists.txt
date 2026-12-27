# Module interfaces are scanned automatically. Only their implementation units
# and direct importers need additional scans, including across static libraries.
set_source_files_properties(
    boundary_tests.cpp
    clipboard_tests.cpp
    cold_open_tests.cpp
    components_tests.cpp
    core_delivery_tests.cpp
    core_fileops_tests.cpp
    core_nav_tests.cpp
    crop_tests.cpp
    decode_tests.cpp
    document_input_tests.cpp
    edit_save_tests.cpp
    filelog_probe.cpp
    filelog_tests.cpp
    fileops_service_tests.cpp
    fileops_tests.cpp
    flipbench.cpp
    folder_boundary_tests.cpp
    fuzz_seed_tests.cpp
    gui_widget_tests.cpp
    image_ops_tests.cpp
    machinery_tests.cpp
    overlay_keys_tests.cpp
    pixel_handoff_tests.cpp
    print_tests.cpp
    settings_tests.cpp
    shortcut_delivery_tests.cpp
    shortcut_dialog_tests.cpp
    shortcut_persistence_tests.cpp
    shortcut_registry_tests.cpp
    shortcut_resolver_tests.cpp
    slideshow_tests.cpp
    startup_contract_probe.cpp
    thumbnail_store_tests.cpp
    thumbnailer_tests.cpp
    trashprobe.cpp
    PROPERTIES CXX_SCAN_FOR_MODULES ON)

find_package(Qt6 REQUIRED COMPONENTS Test Widgets)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
# GoogleTest is a build dependency like Qt Test and Python3 above: the suites
# on it get discovery and per-case processes from the framework instead of from
# a hand-written harness. CONFIG mode, because Debian/Ubuntu ship
# GTestConfig.cmake and no FindGTest module paths this CMake resolves.
find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

# The shared gtest entry point sets up the offscreen application and GoogleTest.
#
# OBJECT, not STATIC: every gtest binary links this object whether or not it
# needs a main, so a second `int main` anywhere in a suite is a duplicate
# symbol at link time ("multiple definition of `main'", measured). The linker
# owns the one-main rule; a static archive would only pull main in when the
# binary lacked one, silently letting a second main win.
add_library(qimgv_gtest_main OBJECT qt_gtest_main.cpp)
# Propagate instrumentation to every suite, including tests that only link
# this entry point and Qt rather than a production library.
target_link_libraries(qimgv_gtest_main PUBLIC GTest::gtest Qt6::Widgets qimgv_sanitizers)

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
# Every test's shared environment. Explicit registrations use ENVIRONMENT;
# GoogleTest's launcher supplies it before discovery and case execution.
# On Windows it also carries the toolchain's bin dir on PATH:
# msys2 keeps those DLLs OUT of the machine's global PATH (they would shadow
# other software's zlib1.dll and friends), so a test binary launched by ctest
# dies with STATUS_DLL_NOT_FOUND unless the invoking shell happened to be the
# toolchain's own — an implicit context, the exact thing the hook already
# refuses for cmake/ctest/python ("the configure-time cache records the exact
# binaries the tree was configured with"). The DLL directory is recorded here
# at configure time, next to the compiler.
set(TEST_ENV ${QIMGV_RESOURCE_ENV})
if(WIN32)
    get_filename_component(_toolchain_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    # Keep discovery and explicit CTest registrations byte-for-byte identical.
    # The configured CLANG64 bin contains the Qt/Clang DLLs and analyzers; adding
    # the shell's inherited PATH here makes CMake launcher escaping differ from
    # CTest's ENVIRONMENT expansion on Windows.
    list(APPEND TEST_ENV "PATH=${_toolchain_bin}")
endif()
# Use a deterministic built-in style, including cases that need minimal QPA.
# Desktop style plugins can start unrelated services during QApplication init.
list(APPEND TEST_ENV "QT_STYLE_OVERRIDE=Fusion")
# Tests capture Qt messages through stderr, including on headless Windows.
list(APPEND TEST_ENV "QT_FORCE_STDERR_LOGGING=1")
list(APPEND TEST_ENV ${SANITIZER_TEST_ENV})
# The standalone C ABI executable uses the same runtime environment.
set(ENGINE_CONTRACT_ENV ${TEST_ENV} "QIMGV_TEST_ENV=1")
if(WIN32 AND DEFINED ENV{QIMGV_EXIT_DIAGNOSTICS})
    list(APPEND TEST_ENV "QIMGV_EXIT_DIAGNOSTICS=$ENV{QIMGV_EXIT_DIAGNOSTICS}")
endif()
# The last element lets the inventory detect a truncated environment list.
list(APPEND TEST_ENV "QIMGV_TEST_ENV=1")

function(qimgv_gtest_discover target)
    # Discovery constructs QApplication too. TEST_LAUNCHER supplies the complete
    # environment before both discovery and case execution. Wrap once because
    # clipboard discovery registers two filters on one executable.
    get_property(wrapped TARGET ${target} PROPERTY QIMGV_TEST_ENV_LAUNCHER)
    if(NOT wrapped)
        get_property(launcher TARGET ${target} PROPERTY TEST_LAUNCHER)
        set(prefix "${CMAKE_COMMAND}" -E env)
        foreach(entry IN LISTS TEST_ENV)
            string(REPLACE ";" "\\;" escaped "${entry}")
            list(APPEND prefix "${escaped}")
        endforeach()
        if(WIN32 AND DEFINED ENV{QIMGV_EXIT_DIAGNOSTICS})
            list(APPEND prefix -- "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/windows_exit_diagnostic.py")
        else()
            list(APPEND prefix --)
        endif()
        if(NOT "${launcher}" STREQUAL "")
            list(APPEND prefix "${launcher}")
        endif()
        set_property(TARGET ${target} PROPERTY TEST_LAUNCHER "${prefix}")
        set_property(TARGET ${target} PROPERTY QIMGV_TEST_ENV_LAUNCHER TRUE)
    endif()
    # Use the suite's own parameter names; pretty aggregate values contain
    # process addresses and differ between CMake versions.
    gtest_discover_tests(${target} DISCOVERY_TIMEOUT ${QIMGV_TEST_DISCOVERY_TIMEOUT} NO_PRETTY_VALUES ${ARGN}
        PROPERTIES TIMEOUT ${QIMGV_TEST_CASE_TIMEOUT} LABELS "suite_${target}")
endfunction()

add_test(NAME ENGINE_CONTRACT COMMAND engine_contract_tests)
set_tests_properties(ENGINE_CONTRACT PROPERTIES LABELS suite_engine_contract_tests
    ENVIRONMENT "${ENGINE_CONTRACT_ENV}" TIMEOUT ${QIMGV_TEST_CASE_TIMEOUT}
    RESOURCE_LOCK engine_contract_fixture)

# Engine stack integration: EngineBridge pump + DirectoryManager async wiring.
# Links qimgv_model (and the layers below it) — the same objects the executable
# is built from — so a test
# that touches another component costs nothing to add.
# Compile the shared trash capability probe once. Only its four consumers need it.
add_library(trashprobe OBJECT trashprobe.cpp)
target_link_libraries(trashprobe PRIVATE qimgv_model)

# One class per domain, one binary. 49 slots in a single 1371-line TU meant every
# edit recompiled the whole suite, and the fifteen "layer" comments in it were
# file boundaries that never became files.
add_executable(engine_stack_tests
    listing_tests.cpp
    wire_format_tests.cpp
    folder_boundary_tests.cpp
    decode_tests.cpp
    fuzz_seed_tests.cpp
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
    edit_draft_persistence_tests.cpp
    png_output_tests.cpp
    infra_tests.cpp)
# USE_EXIV2 arrives with qimgv_base's PUBLIC compile definitions: one answer
# to "is Exiv2 available" for every target, instead of each restating it.
# qimgv_engine_access by name: the model links it PRIVATE (src/CMakeLists.txt),
# and these suites drive EngineBridge and DirectoryManager directly
target_link_libraries(engine_stack_tests PRIVATE trashprobe ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_model qimgv_engine_access qimgv_engine_adapters)
# engine_stack_fixture.h audits the C ABI directly, so these suites name the
# FFI include directory themselves: no layer hands it out any more.
target_include_directories(engine_stack_tests PRIVATE ${CMAKE_SOURCE_DIR}/engine/qimgv-engine-ffi/include)
add_executable(filelog_probe filelog_probe.cpp)
target_link_libraries(filelog_probe PRIVATE qimgv_model qimgv_engine_access)
add_dependencies(engine_stack_tests filelog_probe)
target_compile_definitions(engine_stack_tests PRIVATE
    FILELOG_PROBE_PATH="$<TARGET_FILE:filelog_probe>"
    FUZZ_SEED_DIR="${CMAKE_SOURCE_DIR}/fuzz/seeds")
qimgv_gtest_discover(engine_stack_tests)

# Core-level navigation: links the widget tree too, so a real Core can be built
# and driven under the offscreen platform. OBJECT libraries do not re-export each
# other's objects, so both are listed — the same pair the executable links.
add_executable(core_nav_tests core_nav_tests.cpp core_test_helpers.h)
target_link_libraries(core_nav_tests PRIVATE trashprobe ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_app qimgv_resources)
qimgv_gtest_discover(core_nav_tests TEST_FILTER "-TestCoreNav.theFullResUpgradeWaitsForTheDwell")

# Verify that the shared main enables scheduling logs in a real navigation case.
# A pass regex ignores the exit code, so explicitly reject test and sanitizer failures.
qimgv_gtest_discover(core_nav_tests TEST_FILTER "TestCoreNav.theFullResUpgradeWaitsForTheDwell"
    PROPERTIES
    PASS_REGULAR_EXPRESSION "qimgv\\.sched\\.nav: dwell scheduled"
    FAIL_REGULAR_EXPRESSION "\\[  FAILED  \\]|SUMMARY: .*Sanitizer:|ERROR: .*Sanitizer:|runtime error:")

# Link-level layering, in the default build. Each layer is linked alone,
# whole-archive, into a program that does nothing: every object file of the
# layer is pulled in, so a call into a layer it does not link (a higher one)
# is an undefined symbol and the build fails. A normal static link would only
# pull the objects something references and could not see it.
foreach(layer base engine_access engine_adapters engine_seam animation_decode image_backend codec_adapter model widgets controllers app)
    add_executable(layer_link_${layer} layer_link_main.cpp)
    target_link_libraries(layer_link_${layer} PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,qimgv_${layer}>")
endforeach()

# ---- the LLVM idiom: the tests are build targets, and the check targets fuse
# the build in front of the run. A green suite on a stale binary is not
# evidence — three encounters in one session were the prompt — so "run the
# tests" is a build-system target whose dependencies the build system itself
# guarantees. No wrapper script can say that from outside the graph.
#   cmake --build --preset check-linux                     # everything ctest knows
#   cmake --build build/linux --target check-crop_tests    # one suite, incremental
# The cp/mv mtime trap keeps its documented ritual: no target can see a lie
# the file system tells the build system.

set(CPP_TEST_TARGETS
    engine_contract_tests engine_stack_tests animation_decode_tests animation_tests animationsession_tests animation_viewer_tests
    core_nav_tests core_fileops_tests fileops_service_tests core_delivery_tests cold_open_tests gui_widget_tests
    crop_tests grid_tests shortcut_resolver_tests shortcut_delivery_tests overlay_keys_tests
    presenter_tests edit_save_tests slideshow_tests clipboard_tests print_tests
    shortcut_persistence_tests shortcut_registry_tests shortcut_dialog_tests
    harness_sanity_tests boundary_tests)

if(QIMGV_INCREMENTAL_ANALYSIS)
    add_custom_target(feedback-suites DEPENDS ${CPP_TEST_TARGETS})
endif()

set(QIMGV_TEST_JOBS ${QIMGV_CHECK_JOBS})
add_custom_target(check
    COMMAND ${QIMGV_ANALYSIS_ENV} ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/run_ctest.py
            ${CMAKE_BINARY_DIR} "$<CONFIG>"
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    DEPENDS ${CPP_TEST_TARGETS} qimgv
    USES_TERMINAL VERBATIM)
foreach(layer base engine_access engine_adapters engine_seam animation_decode image_backend codec_adapter model widgets controllers app)
    add_dependencies(check layer_link_${layer})
endforeach()

# Single-suite checks use the same CTest registrations as the complete check.
foreach(t IN LISTS CPP_TEST_TARGETS)
    list(APPEND _suite_objects "$<TARGET_OBJECTS:${t}>")
    add_custom_target(check-${t}
        COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure --no-tests=error
                -C "$<CONFIG>" -j${QIMGV_TEST_JOBS} -L "^suite_${t}$"
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        DEPENDS ${t}
        USES_TERMINAL
        VERBATIM)
endforeach()
# Build importer objects and their generated inputs without linking or running
# GoogleTest discovery. The shared trash probe imports a module itself.
add_custom_target(analysis-suite-objects DEPENDS ${_suite_objects} trashprobe)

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
target_link_libraries(core_fileops_tests PRIVATE trashprobe ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_app qimgv_resources)
target_include_directories(core_fileops_tests PRIVATE ${CMAKE_SOURCE_DIR}/engine/qimgv-engine-ffi/include)
qimgv_gtest_discover(core_fileops_tests)

# The asynchronous file-operation plan/executor: model-layer tests keep pool,
# scan, conflict parking and cancellation independent of the widget tree.
add_executable(fileops_service_tests fileops_service_tests.cpp)
target_link_libraries(fileops_service_tests PRIVATE trashprobe ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_model)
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
# inherited, so the lint.py children of ANALYSIS_DRIVER run under them too.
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

add_test(NAME WINDOWS_EXIT_DIAGNOSTIC
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/windows_exit_diagnostic_test.py)
set_tests_properties(WINDOWS_EXIT_DIAGNOSTIC PROPERTIES ENVIRONMENT "${PY_TEST_ENV}"
    TIMEOUT 45 SKIP_RETURN_CODE 77)

# Include direction between the layers: each layer is a directory and an
# include root, so what a layer can include is its set of include directories
# (src/CMakeLists.txt). CMake knows that set at generate time, transitive
# usage requirements included; this writes it out per layer, and
# layer_roots.py compares it with the table a reviewer reads. The compiler
# enforces the set on every include line; the spellings that get around it
# ("../", absolute, macro) are R20 in architecture_rules.py.
set(_layer_roots "")
foreach(layer base engine_access engine_adapters engine_seam animation_decode image_backend codec_adapter model widgets controllers app)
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

# Complete analysis policy and native feedback are shared by local builds and CI.
add_test(NAME ANALYSIS_POLICY
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/analysis_policy_rules.py)
set_tests_properties(ANALYSIS_POLICY PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" TIMEOUT ${QIMGV_TEST_RULE_TIMEOUT})

# Lint driver contract: real analysis, analyzer failures and warning baselines.
# Skips (77) without the tools required by the lint gate.
add_test(NAME ANALYSIS_DRIVER
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/lint_driver_test.py)
# The driver and its lint.py children also need Git from the developer shell.
set(driver_env "${PY_TEST_ENV}")
if(WIN32)
    list(FILTER driver_env EXCLUDE REGEX "^PATH=")
    set_property(TEST ANALYSIS_DRIVER PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_toolchain_bin}")
endif()
set_tests_properties(ANALYSIS_DRIVER PROPERTIES
    ENVIRONMENT "${driver_env}"
    SKIP_RETURN_CODE 77
    TIMEOUT ${QIMGV_TEST_LINT_DRIVER_TIMEOUT})

# Real Clazy/tidy module coverage, shared owned headers and frontend failures.
add_test(NAME ANALYSIS_CLANG_BUNDLE
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/clang_bundle_test.py)
set_tests_properties(ANALYSIS_CLANG_BUNDLE PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" SKIP_RETURN_CODE 77 TIMEOUT ${QIMGV_TEST_BUNDLE_TIMEOUT})

# Cppcheck's native cache must replay findings and recheck changed inputs.
add_test(NAME ANALYSIS_CPPCHECK_CACHE
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/lint_cache_test.py)
set_tests_properties(ANALYSIS_CPPCHECK_CACHE PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" SKIP_RETURN_CODE 77 TIMEOUT ${QIMGV_TEST_TOOL_TIMEOUT})

# Worker limits from LINT_JOBS and free memory; no external tools required.
add_test(NAME ANALYSIS_JOBS
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/lint_jobs_test.py)
set_tests_properties(ANALYSIS_JOBS PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" TIMEOUT ${QIMGV_TEST_RULE_TIMEOUT})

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

# Core view delivery, first-frame and listing measurements. The runner retains
# raw samples; check compiles the instrument without timing-sensitive thresholds.
add_executable(flipbench EXCLUDE_FROM_ALL flipbench.cpp)
target_link_libraries(flipbench PRIVATE Qt6::Test qimgv_app qimgv_resources)
add_dependencies(check flipbench)
add_test(NAME BENCHMARK_REPORT COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_SOURCE_DIR}/src/tests/benchmark_report_test.py $<TARGET_FILE:flipbench>)
set_tests_properties(BENCHMARK_REPORT PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" TIMEOUT 45)

# Compiler/analyzer contract tests take the same exclusive boundary as Cargo/LINT.
set_tests_properties(LAYER_COMPILE ANALYSIS_DRIVER ANALYSIS_CLANG_BUNDLE ANALYSIS_CPPCHECK_CACHE
    PROPERTIES RUN_SERIAL TRUE RESOURCE_LOCK qimgv_heavy)

add_test(NAME CHECK_INFRASTRUCTURE
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/tests/check_infrastructure_test.py ${CMAKE_BINARY_DIR})
set_tests_properties(CHECK_INFRASTRUCTURE PROPERTIES
    ENVIRONMENT "${PY_TEST_ENV}" TIMEOUT 240 SKIP_RETURN_CODE 77
    RUN_SERIAL TRUE RESOURCE_LOCK qimgv_heavy)

if(EXIV2)
    target_link_libraries(engine_stack_tests PRIVATE PkgConfig::Exiv2)
    target_link_libraries(core_nav_tests PRIVATE PkgConfig::Exiv2)
    target_link_libraries(edit_save_tests PRIVATE PkgConfig::Exiv2)
endif()

add_executable(boundary_tests boundary_tests.cpp)
target_link_libraries(boundary_tests PRIVATE ${QIMGV_GTEST_TARGETS} Qt6::Test qimgv_model qimgv_engine_adapters qimgv_engine_seam)
qimgv_gtest_discover(boundary_tests)
add_test(NAME BOUNDARY_COMPILE COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_SOURCE_DIR}/src/tests/boundary_compile.py ${CMAKE_BINARY_DIR})
set_tests_properties(BOUNDARY_COMPILE PROPERTIES ENVIRONMENT "${PY_TEST_ENV}"
    TIMEOUT ${QIMGV_TEST_LINT_TIMEOUT} RUN_SERIAL TRUE RESOURCE_LOCK qimgv_heavy)
add_executable(startup_contract_probe startup_contract_probe.cpp)
target_link_libraries(startup_contract_probe PRIVATE Qt6::Core qimgv_base)
add_dependencies(check startup_contract_probe)
add_test(NAME STARTUP_THREAD_CONTRACT COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_SOURCE_DIR}/src/tests/startup_contract_test.py $<TARGET_FILE:startup_contract_probe>)
set_tests_properties(STARTUP_THREAD_CONTRACT PROPERTIES ENVIRONMENT "${PY_TEST_ENV}" TIMEOUT 30)

if(QIMGV_BUILD_FUZZERS)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        message(FATAL_ERROR "QIMGV_BUILD_FUZZERS requires the Clang C++ frontend")
    endif()
    if(NOT QIMGV_SANITIZERS MATCHES "address")
        message(FATAL_ERROR "QIMGV_BUILD_FUZZERS requires QIMGV_SANITIZERS=address,undefined")
    endif()
    foreach(fuzzer IN ITEMS fuzz_parse_listing fuzz_png_differential)
        add_executable(${fuzzer} ${CMAKE_SOURCE_DIR}/fuzz/cpp/${fuzzer}.cpp)
        target_compile_options(${fuzzer} PRIVATE -fsanitize=fuzzer)
        target_link_options(${fuzzer} PRIVATE -fsanitize=fuzzer)
        target_link_libraries(${fuzzer} PRIVATE qimgv_sanitizers)
    endforeach()
    target_link_libraries(fuzz_parse_listing PRIVATE qimgv_engine_access Qt6::Widgets)
    target_link_libraries(fuzz_png_differential PRIVATE qimgv_engine_adapters Qt6::Gui)
endif()

# qimgv root
cmake_minimum_required(VERSION 4.2)
project(impulse
    VERSION 0.1.0
    HOMEPAGE_URL "https://github.com/DropGuard/ImPulse"
    LANGUAGES CXX)

message(STATUS "Build configuration: " ${CMAKE_BUILD_TYPE})
include(cmake/CheckResources.cmake)

# All project targets use ISO C++20, including plugins and compile probes.
# Reject a toolchain that cannot select it instead of silently falling back to
# an older language standard; no compiler-specific default or GNU extensions.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# All sources use headers; do not require a C++ module dependency scanner.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# AUTOMOC
set(CMAKE_AUTOMOC ON)
# Resolve moc includes through each target's include roots, including when the
# build directory is a symlink to a separate cache volume.
set(CMAKE_AUTOMOC_PATH_PREFIX ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)
# Layers share this CMake directory, but not its include root. Autogen supplies
# each target's generated-header directory independently.
set(CMAKE_INCLUDE_CURRENT_DIR OFF)

# USER OPTIONS
# Usage: cmake -DVIDEO_SUPPORT=ON [...]
option(EXIV2 "For reading/writing exif tags" ON)
option(VIDEO_SUPPORT "Enable video support" ON)
option(KDE_SUPPORT "Support blur when using KDE" OFF)

if(UNIX)
    set(QT_EXTERN_PATH "" CACHE STRING "Tell compile external QT path, example: (/opt/Qt/6.2.0/gcc_64)")
    string(COMPARE EQUAL "${QT_EXTERN_PATH}" "" result)
    if (NOT result)
        set(CMAKE_INSTALL_RPATH "${QT_EXTERN_PATH}/lib")
    endif()
endif()

set(QIMGV_SANITIZERS "" CACHE STRING "sanitizers: address,undefined (empty = normal build)")
option(QIMGV_BUILD_FUZZERS "Build libFuzzer C++ harnesses (Clang + sanitizer configure)" OFF)
if(QIMGV_SANITIZERS AND NOT QIMGV_SANITIZERS STREQUAL "address,undefined")
    message(FATAL_ERROR "Unsupported QIMGV_SANITIZERS='${QIMGV_SANITIZERS}'; supported value: address,undefined")
endif()
find_package(Qt6 6.9 REQUIRED COMPONENTS Core Widgets Svg PrintSupport OpenGLWidgets DBus)
message(STATUS "Qt Version: " ${Qt6_VERSION})

# Supplement cppcheck's Qt model. Read the selected Qt's moc revision,
# so real header/moc version mismatches still fail.
find_file(_impulse_qtmetamacros NAMES qtmetamacros.h
    HINTS ${Qt6Core_INCLUDE_DIRS} PATH_SUFFIXES QtCore
    NO_DEFAULT_PATH NO_CACHE REQUIRED)
file(STRINGS "${_impulse_qtmetamacros}" _impulse_moc_definitions
    REGEX "^[ \t]*#[ \t]*define[ \t]+Q_MOC_OUTPUT_REVISION[ \t]+[0-9]+[ \t]*$")
list(LENGTH _impulse_moc_definitions _impulse_moc_definition_count)
if(NOT _impulse_moc_definition_count EQUAL 1)
    message(FATAL_ERROR "Cannot read Q_MOC_OUTPUT_REVISION from ${_impulse_qtmetamacros}")
endif()
string(REGEX REPLACE ".*Q_MOC_OUTPUT_REVISION[ \t]+([0-9]+)[ \t]*$" "\\1"
    _impulse_moc_revision "${_impulse_moc_definitions}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_impulse_qtmetamacros}")
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/cppcheck-qt.cfg" CONTENT [=[
<?xml version="1.0"?>
<def format="2">
  <define name="Q_MOC_OUTPUT_REVISION" value="@_impulse_moc_revision@"/>
</def>
]=] @ONLY)
if(EXIV2)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(Exiv2 REQUIRED IMPORTED_TARGET exiv2)
endif()

if(KDE_SUPPORT)
    find_package(KF6WindowSystem REQUIRED)
endif()

# --- Rust engine (corrosion: cargo integrated into this CMake build) --------
include(FetchContent)
FetchContent_Declare(
    Corrosion
    GIT_REPOSITORY https://github.com/corrosion-rs/corrosion.git
    GIT_TAG v0.6.1
)
FetchContent_MakeAvailable(Corrosion)
include(GNUInstallDirs)
# Header-only, with bundled fmt: one pinned implementation across native builds,
# no extra DLL or distribution-specific spdlog/fmt ABI combination.
FetchContent_Declare(spdlog
    URL https://codeload.github.com/gabime/spdlog/tar.gz/refs/tags/v1.17.0
    URL_HASH SHA256=d8862955c6d74e5846b3f580b1605d2428b11d97a410d86e2fb13e857cd3a744
    EXCLUDE_FROM_ALL)
set(SPDLOG_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(spdlog)
install(FILES "${spdlog_SOURCE_DIR}/LICENSE"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/impulse/spdlog")
install(FILES "${CMAKE_SOURCE_DIR}/packaging/notices/fmt-LICENSE"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/impulse/spdlog")

# Compiler diagnostics are enforced during normal incremental compilation.
add_compile_options(-Wall -Wextra -Wpedantic)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-Werror;-Wold-style-cast;-Wsuggest-override>")
# Qt's qCDebug(category) legitimately leaves a variadic slot empty.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-Wno-variadic-macro-arguments-omitted>")
endif()

# clang-tidy / clazy / cppcheck all read the command line rather than guess it,
# so the compilation database is part of the toolchain, not a convenience.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
include(cmake/StaticAnalysis.cmake)

# Enforce these diagnostics independently of -Wall/-Wextra. Compiler warnings
# cannot be entered as analysis debt.
add_compile_options(-Werror=sign-compare)
add_compile_options(-Werror=unused-parameter)
add_compile_options(-Wshadow -Werror=shadow)
# -Wuse-after-free is a GCC check; the clang driver that clazy wraps accepts the
# flag only by warning that it does not know it, so asking for it there would
# print two lines per TU and enforce nothing.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    add_compile_options(-Wuse-after-free -Werror=use-after-free)
endif()

# Diagnostic configurations live in CMakePresets.json.
if(QIMGV_SANITIZERS)
    # the diagnostics trees want RelWithDebInfo, not Debug: the sanitizer passes
    # rewrite every access, so -O0 doubles what -O1/-O2 fold away through
    # inlining, while -g is what keeps the report stacks readable. Debug is
    # correct and useless here — the suites go from seconds to minutes for no
    # extra detection.
    if(NOT CMAKE_BUILD_TYPE MATCHES "RelWithDebInfo|Release")
        message(WARNING "QIMGV_SANITIZERS with CMAKE_BUILD_TYPE='${CMAKE_BUILD_TYPE}': RelWithDebInfo is the supported shape (-O1/-O2 for size and speed, -g for stacks)")
    endif()
endif()
# The flags ride an INTERFACE target instead of global add_compile_options: the
# injection becomes a visible dependency of exactly the targets that are
# instrumented, and nothing else in the directory inherits it by accident.
# PUBLIC on the two object libraries propagates the link options up to the
# executable and the test binaries that link them.
add_library(qimgv_sanitizers INTERFACE)
if(QIMGV_SANITIZERS)
    target_compile_options(qimgv_sanitizers INTERFACE -fno-omit-frame-pointer -fsanitize=${QIMGV_SANITIZERS} -fno-sanitize-recover=all)
    target_link_options(qimgv_sanitizers INTERFACE -fsanitize=${QIMGV_SANITIZERS})
endif()
if(QIMGV_BUILD_FUZZERS)
    # Fuzzer executables supply the runtime; the production archives they link
    # need coverage counters so libFuzzer can guide mutations through them.
    target_compile_options(qimgv_sanitizers INTERFACE -fsanitize=fuzzer-no-link)
endif()

if(QIMGV_SANITIZERS MATCHES "address")
    if(WIN32)
        message(STATUS "Windows sanitizer build instruments C++ only: Rust ASan is unsupported for the GNU target")
    else()
        set(RUST_SANITIZER address)
    endif()
endif()
if(RUST_SANITIZER)
    if(NOT Rust_IS_NIGHTLY)
        message(FATAL_ERROR "Sanitizers require nightly Rust with rust-src; use the asan preset or configure a manual diagnostic with a pinned toolchain.")
    endif()
    # Instrument dependencies and std; Clang supplies the single shared runtime.
    set(RUST_SANITIZER_FLAGS -Zsanitizer=${RUST_SANITIZER} -Zexternal-clangrt
        -Cforce-frame-pointers=yes -Cdebuginfo=1)
endif()

corrosion_import_crate(MANIFEST_PATH ${CMAKE_CURRENT_SOURCE_DIR}/engine/qimgv-engine-ffi/Cargo.toml)
# Cargo can overlap C++ build edges; give this nested build only one worker.
corrosion_set_env_vars(qimgv_engine_ffi CARGO_BUILD_JOBS=1)
if(RUST_SANITIZER)
    # Explicit --target keeps sanitizer flags out of host build scripts.
    corrosion_add_target_rustflags(qimgv_engine_ffi ${RUST_SANITIZER_FLAGS})
    corrosion_set_cargo_flags(qimgv_engine_ffi -Zbuild-std)
endif()

##############################################################

# Must be at the top level: enable_testing() only generates a CTestTestfile for
# the directory it is called in and below, so calling it from src/tests left
# `ctest` in the build root discovering zero tests.
include(cmake/TestTimeouts.cmake)
enable_testing()

set(SANITIZER_TEST_ENV)
if(QIMGV_SANITIZERS)
    # Shared by the Qt suites and Rust/C ABI tests.
    # Symbolize locally: synchronous debuginfod downloads can stall reports.
    get_filename_component(_compiler_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    # Always use the selected compiler's tools, including after a compiler change.
    unset(QIMGV_SANITIZER_SYMBOLIZER CACHE)
    find_program(QIMGV_SANITIZER_SYMBOLIZER NAMES llvm-symbolizer
        PATHS "${_compiler_bin}" NO_DEFAULT_PATH REQUIRED)
    list(APPEND SANITIZER_TEST_ENV "DEBUGINFOD_URLS="
        "ASAN_SYMBOLIZER_PATH=${QIMGV_SANITIZER_SYMBOLIZER}")
endif()

add_subdirectory(src)

# Build the installable application (including Qt translations) without the test suites.
add_custom_target(impulse-runtime DEPENDS qimgv)
if(VIDEO_SUPPORT)
    add_subdirectory(plugins/player_mpv)
    add_dependencies(impulse-runtime player_mpv)
    add_dependencies(check player_mpv)
endif()
if(WIN32)
    include(cmake/WindowsPackage.cmake)
endif()

# Run Rust's workspace checks on the same toolchain selected by Corrosion.
# RUSTC pins the compiler. Cargo inserts its home/bin ahead of PATH unless that
# directory is already present, so include it after the selected toolchain to
# keep rustup's fmt/clippy proxies from overriding native tools (MSYS2 CLANG64).
string(REPLACE ";" "\\;" _rust_configure_path "$ENV{PATH}")
get_filename_component(_rust_toolchain_bin "${Rust_COMPILER_CACHED}" DIRECTORY)
set(_rust_cargo_home "$ENV{CARGO_HOME}")
if(_rust_cargo_home STREQUAL "")
    if(WIN32)
        set(_rust_cargo_home "$ENV{USERPROFILE}/.cargo")
    else()
        set(_rust_cargo_home "$ENV{HOME}/.cargo")
    endif()
elseif(NOT IS_ABSOLUTE "${_rust_cargo_home}")
    set(_rust_cargo_home "${CMAKE_CURRENT_SOURCE_DIR}/${_rust_cargo_home}")
endif()
string(REPLACE ";" "\\;" _rust_cargo_home_bin "${_rust_cargo_home}/bin")
if(WIN32)
    set(_rust_path_sep "\\;")
else()
    set(_rust_path_sep ":")
endif()
set(RUST_TEST_ENV
    "${QIMGV_RESOURCE_ENV};RUSTC=${Rust_COMPILER_CACHED};PATH=${_rust_toolchain_bin}${_rust_path_sep}${_rust_configure_path}${_rust_path_sep}${_rust_cargo_home_bin}")
set(RUST_TEST_ARGS)
set(RUST_ENGINE_TEST_ENV "${RUST_TEST_ENV}" ${SANITIZER_TEST_ENV})
if(RUST_SANITIZER)
    set(RUST_TEST_ARGS --target ${Rust_CARGO_TARGET_CACHED} -Zbuild-std)
    string(JOIN " " _rust_test_flags ${RUST_SANITIZER_FLAGS}
        "-Clinker=${CMAKE_C_COMPILER}" "-Clink-arg=-fsanitize=${QIMGV_SANITIZERS}")
    list(APPEND RUST_ENGINE_TEST_ENV "RUSTFLAGS=${_rust_test_flags}"
        "RUSTDOCFLAGS=${_rust_test_flags}"
        "CARGO_TARGET_DIR=${CMAKE_BINARY_DIR}/cargo-tests")
endif()
add_test(NAME ENGINE_RUST
         COMMAND ${Rust_CARGO_CACHED} test --workspace ${RUST_TEST_ARGS}
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(ENGINE_RUST PROPERTIES TIMEOUT ${QIMGV_TEST_CARGO_TIMEOUT} ENVIRONMENT "${RUST_ENGINE_TEST_ENV}")

add_test(NAME RUST_FORMAT
         COMMAND ${Rust_CARGO_CACHED} fmt --all -- --check
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(RUST_FORMAT PROPERTIES TIMEOUT ${QIMGV_TEST_RULE_TIMEOUT} ENVIRONMENT "${RUST_TEST_ENV}")

# Check native Rust code with the configured toolchain.
add_test(NAME RUST_CLIPPY
         COMMAND ${Rust_CARGO_CACHED} clippy --workspace --all-targets -- -D warnings
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(RUST_CLIPPY PROPERTIES
                     ENVIRONMENT "${RUST_TEST_ENV}"
                     TIMEOUT ${QIMGV_TEST_CARGO_TIMEOUT})
set_tests_properties(ENGINE_RUST RUST_CLIPPY PROPERTIES RESOURCE_LOCK cargo_target_dir)

# Local checks build and test without a whole-tree analysis pass. Every CI gate
# explicitly adds the full profile, including bugprone checks before merging.
option(LINT_TESTS "Add the selected static-analysis profile to ctest" OFF)
set(LINT_PROFILE "full" CACHE STRING "Static analysis: review or full")
set_property(CACHE LINT_PROFILE PROPERTY STRINGS review full)
if(NOT LINT_PROFILE MATCHES "^(review|full)$")
    message(FATAL_ERROR "LINT_PROFILE must be review or full")
endif()
if(LINT_TESTS AND NOT LINT_PROFILE STREQUAL "full")
    message(FATAL_ERROR "LINT_TESTS is a formal full gate; review is feedback only")
endif()
if(QIMGV_INCREMENTAL_ANALYSIS)
    add_custom_target(feedback
        COMMAND ${CMAKE_COMMAND} -E echo "LOCAL INCREMENTAL FEEDBACK: native dependency graph; no full gate verdict"
        DEPENDS qimgv USES_TERMINAL VERBATIM)
    # coverage_suites builds the C++ test binaries in every preset without running them.
    add_dependencies(feedback coverage_suites)
    if(TARGET player_mpv)
        add_dependencies(feedback player_mpv)
    endif()
endif()
add_custom_target(analysis-full
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/analysis_full.py ${CMAKE_BINARY_DIR}
    DEPENDS ${CPP_TEST_TARGETS} qimgv USES_TERMINAL VERBATIM)
if(LINT_TESTS)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    # --show-sites: a red LINT in CI has to name the file:line it is about.
    # Without it the log says "9 strict-iterators" and the only way to learn
    # more is to reproduce locally — which, on a different compiler, may not
    # reproduce at all.
    add_test(NAME LINT
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/analysis_full.py
                     ${CMAKE_CURRENT_BINARY_DIR})
    set_tests_properties(LINT PROPERTIES LABELS lint TIMEOUT ${QIMGV_TEST_LINT_TIMEOUT})
else()
    message(STATUS "LINT_TESTS=OFF: whole-tree LINT is disabled in local builds; CI enables it, "
                   "or run scripts/lint.py build/<preset> --changed before pushing")
endif()

# Miri over the Rust pure layer, opt-in for the same reason LINT is: ~8 minutes
# of interpreter time does not belong in every commit. scripts/miri.sh runs the
# semantics layer clean AND requires the armed race test to fail with its
# expected report — a passing armed run is an instrument declared dead, and any
# other failure is an instrument broken; both are red here.
option(MIRI_TESTS "Add the Rust pure-layer Miri run to ctest (nightly + miri component required)" OFF)
if(MIRI_TESTS)
    add_test(NAME MIRI COMMAND sh ${CMAKE_SOURCE_DIR}/scripts/miri.sh)
    set_tests_properties(MIRI PROPERTIES TIMEOUT ${QIMGV_TEST_MIRI_TIMEOUT})
endif()

# These checks spawn compilers/analyzers or Cargo. Exclusive execution also
# protects direct ctest invocations whose -j differs from the shared budget.
set(_heavy_checks ENGINE_RUST RUST_CLIPPY)
if(LINT_TESTS)
    list(APPEND _heavy_checks LINT)
endif()
if(MIRI_TESTS)
    list(APPEND _heavy_checks MIRI)
endif()
set_tests_properties(${_heavy_checks} PROPERTIES RUN_SERIAL TRUE RESOURCE_LOCK qimgv_heavy)

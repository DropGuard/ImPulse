# qimgv root
cmake_minimum_required(VERSION 3.24)  # $<LINK_LIBRARY:WHOLE_ARCHIVE> (the layer link checks) needs 3.24;
                                      # Corrosion 0.6 requires 3.22, Qt 6.6 3.16
project(impulse
    VERSION 0.1.0
    HOMEPAGE_URL "https://github.com/DropGuard/ImPulse"
    LANGUAGES CXX)

message(STATUS "Build configuration: " ${CMAKE_BUILD_TYPE})

# All project targets use ISO C++20, including plugins and compile probes.
# Reject a toolchain that cannot select it instead of silently falling back to
# an older language standard; no compiler-specific default or GNU extensions.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# AUTOMOC
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)
# Layers share this CMake directory, but not its include root. Autogen supplies
# each target's generated-header directory independently.
set(CMAKE_INCLUDE_CURRENT_DIR OFF)

# USER OPTIONS
# Usage: cmake -DVIDEO_SUPPORT=ON [...]
option(EXIV2 "For reading/writing exif tags" ON)
option(VIDEO_SUPPORT "Enable video support" ON)
option(OPENCV_SUPPORT "Enable HQ scaling via OpenCV" ON)
option(KDE_SUPPORT "Support blur when using KDE" OFF)

if(UNIX)
    set(QT_EXTERN_PATH "" CACHE STRING "Tell compile external QT path, example: (/opt/Qt/6.2.0/gcc_64)")
    string(COMPARE EQUAL "${QT_EXTERN_PATH}" "" result)
    if (NOT result)
        set(CMAKE_INSTALL_RPATH "${QT_EXTERN_PATH}/lib")
    endif()
endif()

# FIND PACKAGES
# Qt6 only, and 6.9 is the floor: the fork has long stopped being buildable
# against Qt5 (the test suites hard-required Qt6, and OpenGLWidgets is linked
# unconditionally), so the selection dance only made both builds half-broken.
find_package(Qt6 6.9 REQUIRED COMPONENTS Core Widgets Svg PrintSupport OpenGLWidgets DBus)
message(STATUS "Qt Version: " ${Qt6_VERSION})
# The shared thumbnail store reads PNG text chunks directly (zTXt/iTXt payloads
# are bare zlib streams, which qUncompress cannot take), so zlib is a direct
# dependency rather than one inherited through libpng.
find_package(ZLIB REQUIRED)

if(EXIV2)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(Exiv2 REQUIRED IMPORTED_TARGET exiv2)
endif()

if(KDE_SUPPORT)
    find_package(KF6WindowSystem REQUIRED)
endif()

if(OPENCV_SUPPORT)
    find_package(PkgConfig REQUIRED)
    find_package(OpenCV REQUIRED core imgproc)
endif()

# --- Rust engine (corrosion: cargo integrated into this CMake build) --------
include(FetchContent)
FetchContent_Declare(
    Corrosion
    GIT_REPOSITORY https://github.com/corrosion-rs/corrosion.git
    GIT_TAG v0.6.1
)
FetchContent_MakeAvailable(Corrosion)
# Tier-0 static analysis: the warnings are part of the contract. The build is
# expected to be warning-free; the audit tests and the settings/mirror tables
# rely on new code failing loudly here.
add_compile_options(-Wall -Wextra -Wpedantic)

# clang-tidy / clazy / cppcheck all read the command line rather than guess it,
# so the compilation database is part of the toolchain, not a convenience.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Families at zero findings in this tree are errors. They are the classes this
# project has actually been bitten by: a descriptor closed twice
# (use-after-free), an int compared against a size() (sign-compare), and a
# parameter rename that left six call sites reading members instead of their
# arguments (unused-parameter — the only diagnostic that pointed at f8e8b216's
# behavior breakage). The rest are deliberately NOT compiled in, because a
# build that shouts is a build nobody reads: the style/coordinate-math families
# are retired from the gate scan entirely (scripts/lint.py FROZEN and REPORT),
# and the remainder runs on demand against a baseline that may only shrink.
add_compile_options(-Werror=sign-compare)
add_compile_options(-Werror=unused-parameter)
# -Wshadow, re-armed once the member sweep made it satisfiable. The family sat
# in lint.py's REPORT list (report-only) because the tree had one live site: a
# local named `base` shadowing a fixture member (#612). With members uniformly
# m_-prefixed a shadow is now almost always a mistake rather than a style
# choice — and the one idiom that legitimately shadows, a constructor parameter
# named after its member, is what the prefix removes. Zero findings at the
# 2026-11-21 census, so it enters as an error rather than a baseline.
add_compile_options(-Wshadow -Werror=shadow)
# -Wuse-after-free is a GCC check; the clang driver that clazy wraps accepts the
# flag only by warning that it does not know it, so asking for it there would
# print two lines per TU and enforce nothing.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    add_compile_options(-Wuse-after-free -Werror=use-after-free)
endif()

# Diagnostic configurations are declared in CMakePresets.json. Only the C++
# targets are instrumented; Rust semantics have a separate Miri check.
set(QIMGV_SANITIZERS "" CACHE STRING "sanitizer set for a diagnostics tree: address,undefined | thread (empty = the default build)")
if(QIMGV_SANITIZERS)
    # the two diagnostics trees are mutually exclusive: TSan cannot combine with
    # ASan, and a configure asking for both would produce a binary that is neither
    if(QIMGV_SANITIZERS MATCHES "address" AND QIMGV_SANITIZERS MATCHES "thread")
        message(FATAL_ERROR "QIMGV_SANITIZERS='${QIMGV_SANITIZERS}': 'thread' cannot combine with 'address' — use two build directories")
    endif()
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
    target_compile_options(qimgv_sanitizers INTERFACE -fno-omit-frame-pointer -fsanitize=${QIMGV_SANITIZERS})
    target_link_options(qimgv_sanitizers INTERFACE -fsanitize=${QIMGV_SANITIZERS})
endif()

corrosion_import_crate(MANIFEST_PATH ${CMAKE_CURRENT_SOURCE_DIR}/engine/qimgv-engine-ffi/Cargo.toml)

##############################################################

# Must be at the top level: enable_testing() only generates a CTestTestfile for
# the directory it is called in and below, so calling it from src/tests left
# `ctest` in the build root discovering zero tests.
include(cmake/TestTimeouts.cmake)
enable_testing()

add_subdirectory(src)

if(VIDEO_SUPPORT)
    add_subdirectory(plugins/player_mpv)
    add_dependencies(check player_mpv)
endif()
if(WIN32)
    include(cmake/WindowsPackage.cmake)
endif()

# Run Rust's workspace checks on the same toolchain selected by Corrosion.
# RUSTC pins the compiler. Cargo inserts its home/bin ahead of PATH unless that
# directory is already present, so include it after the selected toolchain to
# keep rustup's fmt/clippy proxies from overriding native tools (MSYS2 CLANG64).
# Reuse the workspace target directory and serialize compilations with
# cargo_target_dir.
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
    "RUSTC=${Rust_COMPILER_CACHED};PATH=${_rust_toolchain_bin}${_rust_path_sep}${_rust_configure_path}${_rust_path_sep}${_rust_cargo_home_bin}")
add_test(NAME ENGINE_RUST
         COMMAND ${Rust_CARGO_CACHED} test --workspace
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(ENGINE_RUST PROPERTIES TIMEOUT ${QIMGV_TEST_CARGO_TIMEOUT} ENVIRONMENT "${RUST_TEST_ENV}")

add_test(NAME RUST_FORMAT
         COMMAND ${Rust_CARGO_CACHED} fmt --all -- --check
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(RUST_FORMAT PROPERTIES TIMEOUT ${QIMGV_TEST_RULE_TIMEOUT} ENVIRONMENT "${RUST_TEST_ENV}")

# clippy over the Rust tree, with warnings as errors. A ctest and not only a hook
# stage, for the reason FORMAT_RULES is one: a hook that skips for a missing tool
# leaves no trace. scripts/clippy.sh exits 77 (SKIP) and names the missing
# component rather than pretending to have checked, and it also checks the
# windows-gnu target when that target is installed. It shares the workspace
# target dir with ENGINE_RUST, so the two must not run at the same time: cargo
# serializes them on its build-directory lock, and the RESOURCE_LOCK says so.
find_program(SH_EXECUTABLE sh)
if(SH_EXECUTABLE)
    add_test(NAME RUST_CLIPPY
             COMMAND ${SH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/clippy.sh
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(RUST_CLIPPY PROPERTIES
                         ENVIRONMENT "${RUST_TEST_ENV}"
                         TIMEOUT ${QIMGV_TEST_CARGO_TIMEOUT}
                         SKIP_RETURN_CODE 77
                         RESOURCE_LOCK cargo_target_dir)
    set_tests_properties(ENGINE_RUST PROPERTIES RESOURCE_LOCK cargo_target_dir)
endif()

# The static-analysis sweep is minutes, not seconds, so it is not in the default
# ctest run: -DLINT_TESTS=ON adds it for whoever wants the whole gate in one
# command. Otherwise scripts/lint.py stays the on-demand path, which is what the
# baseline rule assumes — the numbers move when a human says they may.
option(LINT_TESTS "Add the static-analysis sweep to ctest" OFF)
if(LINT_TESTS)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    # --show-sites: a red LINT in CI has to name the file:line it is about.
    # Without it the log says "9 strict-iterators" and the only way to learn
    # more is to reproduce locally — which, on a different compiler, may not
    # reproduce at all.
    add_test(NAME LINT
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/lint.py
                     --gate --show-sites ${CMAKE_CURRENT_BINARY_DIR})
    set_tests_properties(LINT PROPERTIES LABELS lint TIMEOUT ${QIMGV_TEST_LINT_TIMEOUT})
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

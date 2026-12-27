# Native build dependencies decide which translation units need local feedback.
# The independent CI gate still analyzes the complete database with full rules.
option(QIMGV_INCREMENTAL_ANALYSIS "Run full Clazy/clang-tidy during incremental builds" OFF)
find_program(QIMGV_CLAZY_STANDALONE NAMES clazy-standalone)
if(QIMGV_CLAZY_STANDALONE)
    get_filename_component(_clazy_bin "${QIMGV_CLAZY_STANDALONE}" DIRECTORY)
    find_file(QIMGV_CLAZY_TIDY_PLUGIN
        NAMES ClazyClangTidy.so ClazyClangTidy.dll ClazyClangTidy.dylib
        HINTS "${_clazy_bin}" "${_clazy_bin}/../lib"
              "${_clazy_bin}/../lib/${CMAKE_LIBRARY_ARCHITECTURE}")
endif()
mark_as_advanced(QIMGV_CLAZY_STANDALONE QIMGV_CLAZY_TIDY_PLUGIN)

# Only commands downstream of analysis-inputs may skip native preparation.
# Pass the tree as well, since CTest also analyzes isolated fixture builds.
set(QIMGV_ANALYSIS_ENV "${CMAKE_COMMAND}" -E env "QIMGV_ANALYSIS_READY=${CMAKE_BINARY_DIR}")

# A sibling cleanup can be skipped when a producer fails first (e.g. -j1).
# Order it before the build edges, including autogen and custom producers.
function(_qimgv_order_analysis_reset directory)
    get_property(_targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_target IN LISTS _targets)
        if(NOT _target STREQUAL "analysis-reset")
            add_dependencies("${_target}" analysis-reset)
        endif()
    endforeach()
    get_property(_dirs DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach(_dir IN LISTS _dirs)
        cmake_path(IS_PREFIX CMAKE_SOURCE_DIR "${_dir}" NORMALIZE _owned)
        if(_owned AND NOT _dir MATCHES "/_deps/")
            _qimgv_order_analysis_reset("${_dir}")
        endif()
    endforeach()
endfunction()

function(qimgv_add_analysis_targets)
    set(QIMGV_ANALYSIS_TARGET analysis-inputs CACHE INTERNAL "Build target for standalone analyzers")
    add_custom_target(analysis-reset
        COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/InvalidateAnalysis.cmake"
        VERBATIM)
    _qimgv_order_analysis_reset("${CMAKE_SOURCE_DIR}")
    add_custom_target(analysis-inputs DEPENDS ${ARGN})
    add_custom_target(analysis-full
        COMMAND ${QIMGV_ANALYSIS_ENV} "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/analysis_full.py" "${CMAKE_BINARY_DIR}"
        DEPENDS analysis-inputs
        USES_TERMINAL VERBATIM)
endfunction()

if(QIMGV_INCREMENTAL_ANALYSIS)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    find_program(QIMGV_CLANG_TIDY NAMES clang-tidy REQUIRED)
    if(NOT QIMGV_CLAZY_STANDALONE)
        message(FATAL_ERROR "Incremental analysis requires clazy-standalone")
    endif()
    set(_bundle "${CMAKE_SOURCE_DIR}/scripts/clang_bundle.py")
    set(_bundle_status 1)
    set(_bundle_error "ClazyClangTidy is not installed")
    set(_analysis_inputs "${CMAKE_SOURCE_DIR}/.clang-tidy" "${_bundle}"
                         "${QIMGV_CLANG_TIDY}" "${QIMGV_CLAZY_STANDALONE}"
                         "${CMAKE_CXX_COMPILER}" "${CMAKE_SOURCE_DIR}/scripts/native_analysis.py")
    if(QIMGV_CLAZY_TIDY_PLUGIN)
        execute_process(
            COMMAND "${Python3_EXECUTABLE}" "${_bundle}"
                    --clazy "${QIMGV_CLAZY_STANDALONE}"
                    --tidy "${QIMGV_CLANG_TIDY}" --plugin "${QIMGV_CLAZY_TIDY_PLUGIN}"
            RESULT_VARIABLE _bundle_status OUTPUT_VARIABLE _clazy_checks
            ERROR_VARIABLE _bundle_error OUTPUT_STRIP_TRAILING_WHITESPACE)
        list(APPEND _analysis_inputs "${QIMGV_CLAZY_TIDY_PLUGIN}")
    endif()
    if(_bundle_status EQUAL 0)
        set(CMAKE_CXX_CLANG_TIDY
            "${QIMGV_CLANG_TIDY};--load=${QIMGV_CLAZY_TIDY_PLUGIN};--config-file=${CMAKE_SOURCE_DIR}/.clang-tidy;--checks=${_clazy_checks};--extra-arg=-Wno-error;--quiet")
        set(_identity "combined:${_clazy_checks}")
        message(STATUS "Incremental analysis: combined full clang-tidy + Clazy level0/1")
    elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND
           NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        # Some Windows packages statically link a private tidy module registry.
        # Use Clazy's official compiler plugin without adding a standalone pass.
        find_file(QIMGV_CLAZY_COMPILER_PLUGIN
            NAMES ClazyPlugin.dll ClazyPlugin.so ClazyPlugin.dylib
            HINTS "${_clazy_bin}" "${_clazy_bin}/../lib"
                  "${_clazy_bin}/../lib/${CMAKE_LIBRARY_ARCHITECTURE}" REQUIRED)
        mark_as_advanced(QIMGV_CLAZY_COMPILER_PLUGIN)
        set(_plugin_args -Xclang -load -Xclang "${QIMGV_CLAZY_COMPILER_PLUGIN}"
                         -Xclang -add-plugin -Xclang clazy
                         -Xclang -plugin-arg-clazy -Xclang level0,level1)
        set(_probe "${CMAKE_BINARY_DIR}/CMakeFiles/clazy-probe.cpp")
        file(WRITE "${_probe}" [=[
#include <QObject>
class Sender : public QObject { Q_OBJECT signals: void changed(); };
class Derived : public Sender { Q_OBJECT signals: void changed(); };
]=])
        set(_qt_includes)
        foreach(_include IN LISTS Qt6Core_INCLUDE_DIRS)
            list(APPEND _qt_includes -isystem "${_include}")
        endforeach()
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env CLAZY_NO_WERROR=1
                    "${CMAKE_CXX_COMPILER}" -std=c++20 -fPIC -fsyntax-only -Werror
                    ${_plugin_args} ${_qt_includes} ${Qt6Core_DEFINITIONS} "${_probe}"
            RESULT_VARIABLE _plugin_status OUTPUT_VARIABLE _plugin_output
            ERROR_VARIABLE _plugin_error)
        if(NOT _plugin_status EQUAL 0 OR NOT _plugin_error MATCHES "clazy-overridden-signal")
            message(FATAL_ERROR "Cannot enable Clazy level0/1: ${_bundle_error}\n"
                                "Compiler plugin probe failed: ${_plugin_output}${_plugin_error}")
        endif()
        # Clazy feedback must not weaken the compiler's own -Werror policy.
        # Preserve an existing launcher (for example ccache) after the environment.
        set(CMAKE_CXX_COMPILER_LAUNCHER "${CMAKE_COMMAND}" -E env CLAZY_NO_WERROR=1
            ${CMAKE_CXX_COMPILER_LAUNCHER})
        # Apply source options after all exclusions have been declared. Source
        # options preserve repeated -Xclang tokens without target deduplication.
        function(_qimgv_enable_clazy_sources directory)
            get_property(_targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
            foreach(_target IN LISTS _targets)
                get_property(_sources TARGET "${_target}" PROPERTY SOURCES)
                list(FILTER _sources INCLUDE REGEX "\\.(cc|cpp|cxx)$")
                # PUBLIC and PRIVATE module file sets are separate from SOURCES.
                get_property(_module_sets TARGET "${_target}" PROPERTY CXX_MODULE_SETS)
                foreach(_set IN LISTS _module_sets)
                    get_target_property(_modules "${_target}" "CXX_MODULE_SET_${_set}")
                    list(APPEND _sources ${_modules})
                endforeach()
                get_target_property(_source_dir "${_target}" SOURCE_DIR)
                foreach(_source IN LISTS _sources)
                    if(_source MATCHES "\\$<")
                        continue()
                    endif()
                    cmake_path(ABSOLUTE_PATH _source BASE_DIRECTORY "${_source_dir}" NORMALIZE)
                    cmake_path(IS_PREFIX CMAKE_SOURCE_DIR "${_source}" NORMALIZE _owned)
                    get_source_file_property(_skip "${_source}" TARGET_DIRECTORY "${_target}" SKIP_LINTING)
                    get_source_file_property(_generated "${_source}" TARGET_DIRECTORY "${_target}" GENERATED)
                    get_source_file_property(_enabled "${_source}" TARGET_DIRECTORY "${_target}" _QIMGV_CLAZY_ENABLED)
                    if(_owned AND NOT _skip AND NOT _generated AND NOT _enabled)
                        set_property(SOURCE "${_source}" TARGET_DIRECTORY "${_target}"
                            APPEND PROPERTY COMPILE_OPTIONS ${_plugin_args})
                        set_property(SOURCE "${_source}" TARGET_DIRECTORY "${_target}"
                            PROPERTY _QIMGV_CLAZY_ENABLED TRUE)
                    endif()
                endforeach()
            endforeach()
            get_property(_subdirectories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
            foreach(_subdirectory IN LISTS _subdirectories)
                _qimgv_enable_clazy_sources("${_subdirectory}")
            endforeach()
        endfunction()
        cmake_language(DEFER CALL _qimgv_enable_clazy_sources "${CMAKE_SOURCE_DIR}")
        set(CMAKE_CXX_CLANG_TIDY
            "${QIMGV_CLANG_TIDY};--config-file=${CMAKE_SOURCE_DIR}/.clang-tidy;--extra-arg=-Wno-error;--quiet")
        set(_identity "compiler-plugin:level0,level1:CLAZY_NO_WERROR=1")
        list(APPEND _analysis_inputs "${CMAKE_CXX_COMPILER}" "${QIMGV_CLAZY_COMPILER_PLUGIN}")
        string(STRIP "${_bundle_error}" _bundle_error)
        message(STATUS "Clazy clang-tidy module unavailable: ${_bundle_error}")
        message(STATUS "Incremental analysis: full clang-tidy + Clazy level0/1 compiler plugin")
    else()
        message(FATAL_ERROR "Cannot enable complete Clazy level0/1 module: ${_bundle_error}")
    endif()

    # Changing policy, selected executables or module must change Ninja's command,
    # even if no source changed. CMake owns the per-object export-fixes paths.
    foreach(_input IN LISTS _analysis_inputs)
        get_filename_component(_real_input "${_input}" REALPATH)
        file(SHA256 "${_real_input}" _hash)
        string(APPEND _identity "\n${_real_input}:${_hash}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_real_input}" "${_input}")
    endforeach()
    # Builtin headers can differ between the build compiler and tidy's LLVM.
    # Track both resource trees, including additions, on the next configure.
    get_filename_component(_tidy_real "${QIMGV_CLANG_TIDY}" REALPATH)
    get_filename_component(_tidy_bin "${_tidy_real}" DIRECTORY)
    find_program(_tidy_resource_compiler NAMES clang clang.exe
        PATHS "${_tidy_bin}" NO_DEFAULT_PATH NO_CACHE)
    foreach(_resource_compiler "${CMAKE_CXX_COMPILER}" "${_tidy_resource_compiler}")
        if(NOT EXISTS "${_resource_compiler}")
            continue()
        endif()
        execute_process(COMMAND "${_resource_compiler}" -print-resource-dir
            RESULT_VARIABLE _resource_status OUTPUT_VARIABLE _resource_dir
            ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(_resource_status EQUAL 0 AND IS_DIRECTORY "${_resource_dir}/include")
            file(GLOB_RECURSE _resource_headers CONFIGURE_DEPENDS "${_resource_dir}/include/*")
            foreach(_header IN LISTS _resource_headers)
                if(NOT IS_DIRECTORY "${_header}")
                    file(SHA256 "${_header}" _hash)
                    string(APPEND _identity "\n${_header}:${_hash}")
                    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_header}")
                endif()
            endforeach()
        endif()
    endforeach()
    # New/deleted headers may change include lookup without appearing in an
    # old depfile (for example __has_include or a newly shadowing project header).
    file(GLOB_RECURSE _owned_headers CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/src/*.h" "${CMAKE_SOURCE_DIR}/src/*.hpp"
        "${CMAKE_SOURCE_DIR}/plugins/*.h" "${CMAKE_SOURCE_DIR}/plugins/*.hpp"
        "${CMAKE_SOURCE_DIR}/engine/qimgv-engine-ffi/include/*")
    string(APPEND _identity "\nowned-header-inventory:${_owned_headers}")
    # Fingerprint configured compile environment as part of the native command.
    foreach(_env CPATH CPLUS_INCLUDE_PATH C_INCLUDE_PATH SDKROOT INCLUDE
                 CLAZY_CHECKS CLAZY_IGNORE_DIRS CLAZY_NO_WERROR)
        string(APPEND _identity "\n${_env}=$ENV{${_env}}")
    endforeach()
    string(SHA256 _policy_hash "${_identity}")
    set(CMAKE_CXX_CLANG_TIDY_EXPORT_FIXES_DIR "${CMAKE_BINARY_DIR}/analysis/${_policy_hash}")
    list(PREPEND CMAKE_CXX_CLANG_TIDY "${Python3_EXECUTABLE}"
        "${CMAKE_SOURCE_DIR}/scripts/native_analysis.py" "${CMAKE_BINARY_DIR}")
endif()

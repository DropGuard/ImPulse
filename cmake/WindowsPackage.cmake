# Keep packaging in a target so local and CI distributions use the same install
# tree, dependency resolver and relocated-runtime verification.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
option(QIMGV_PACKAGE_NATIVE_TEST "Also verify visible native Windows startup (requires a desktop)" OFF)
add_executable(windows_package_probe EXCLUDE_FROM_ALL
    ${PROJECT_SOURCE_DIR}/src/tests/windows_package_probe.cpp)
target_link_libraries(windows_package_probe PRIVATE Qt6::Widgets)

set(_windows_package_dependencies qimgv windows_package_probe)
set(_windows_package_video)
if(VIDEO_SUPPORT)
    list(APPEND _windows_package_dependencies player_mpv)
    list(APPEND _windows_package_video --video)
endif()
if(QIMGV_PACKAGE_NATIVE_TEST)
    list(APPEND _windows_package_video --native-window)
endif()
add_custom_target(windows-package
    COMMAND ${CMAKE_COMMAND} -E env
        "RUSTC=${Rust_COMPILER_CACHED}"
        "CARGO=${Rust_CARGO_CACHED}"
        ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/package_windows.py
        --build-dir ${PROJECT_BINARY_DIR}
        --output-dir ${PROJECT_BINARY_DIR}/dist
        --probe $<TARGET_FILE:windows_package_probe>
        --config $<CONFIG>
        ${_windows_package_video}
    DEPENDS ${_windows_package_dependencies}
    USES_TERMINAL
    VERBATIM)

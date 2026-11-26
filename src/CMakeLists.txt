include(GNUInstallDirs)

set(CMAKE_VERBOSE_MAKEFILE ON)

# TRANSLATIONS
find_package(Qt6 COMPONENTS LinguistTools)
# Example of creating a new translation file.
# 1. cd into qimgv directory and run:
#   lupdate -recursive . -ts res/translations/qimgv_en_US.ts    [replace "en_US" with your locale]
# 2. Add your .ts filename into TS_FILES list below
# 3. Translate it with Qt Linguist
set(TS_FILES
    "zh_CN.ts"
    "uk_UA.ts"
    "es_ES.ts"
    "de_DE.ts"
    "fr_FR.ts"
    "tr_TR.ts"
    "ja_JP.ts"
)
list(TRANSFORM TS_FILES PREPEND ${CMAKE_CURRENT_SOURCE_DIR}/res/translations/)
set_source_files_properties(${TS_FILES} PROPERTIES OUTPUT_LOCATION ${PROJECT_BINARY_DIR}/src/translations)

# ADD EXECUTABLE
# main.cpp alone: everything else is the layer libraries below, which the test
# binaries link too, instead of a hand-copied list of source files.
add_executable(qimgv
    main.cpp
    qimgv.rc
    ${QM_FILES}
)

# 1. 'qimgv_lupdate' updates the .ts files (run it manually)
# 2. .ts are compiled to .qm by qt_add_lrelease
qt_add_lupdate(qimgv TS_FILES ${TS_FILES})
qt_add_lrelease(qimgv TS_FILES ${TS_FILES})

# ADD SOURCES
# The application is a stack of STATIC libraries, one per layer, and each links
# only the layers below it:
#   qimgv_base           settings, themes, shared resources, shortcuts, input
#                        map, scripts, the version: what every layer stands on
#   qimgv_engine_access  EngineBridge, the one translation unit that sees the
#                        engine's C ABI. The FFI include directory is PRIVATE
#                        here, so any other file that includes qimgv_engine.h
#                        does not compile.
#   qimgv_model          components/, sourcecontainers/, utils/: listing,
#                        decode, caches, the pool, file operations
#   qimgv_widgets        gui/: the widget tree
#   qimgv_app            Core and its controllers, the composition root
# A lower layer that calls into a higher one has no library to resolve it from.
# src/tests links every layer alone, whole-archive, into a do-nothing program
# (layer_link_*), so such a call fails the default build at link time rather
# than waiting for a script to notice. These were two OBJECT libraries before
# (nongui, gui): an object library's objects are not transitive, and nothing in
# the build stopped any file from depending on any other.
#
# A header belongs to the layer of the file that defines it. Three moved with
# their definitions rather than their directory: utils/inputmap and
# utils/script are base (settings and the shortcut builder use them), and
# gui/idirectoryview is model (DirectoryPresenter drives views through it).
#
# qimgv_resources stays OBJECT on purpose: the compiled .qrc registers itself
# from a static initializer that nothing references by name, and a static
# archive would let the linker drop it. An object library is linked whole.

add_library(qimgv_base STATIC
    base/appversion.cpp
    base/settings.cpp
    base/settings_theme.cpp
    base/sharedresources.cpp
    base/shortcutbuilder.cpp
    base/themestore.cpp
    base/utils/inputmap.cpp
    base/utils/script.cpp
)
# One include root per layer directory. This commit only moves files: every
# root is still public from the bottom layer, so every file resolves the same
# includes it resolved from src/ before. Narrowing each layer to the roots below
# it is the next change.
target_include_directories(qimgv_base PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/base
    ${CMAKE_CURRENT_SOURCE_DIR}/engine_access
    ${CMAKE_CURRENT_SOURCE_DIR}/model
    ${CMAKE_CURRENT_SOURCE_DIR}/widgets_api
    ${CMAKE_CURRENT_SOURCE_DIR}/widgets
    ${CMAKE_CURRENT_SOURCE_DIR}/controllers
    ${CMAKE_CURRENT_SOURCE_DIR}/app)
# The external dependencies ride on the bottom layer, PUBLIC, exactly as they
# rode on qimgv_nongui: narrowing them per layer is a separate change.
target_link_libraries(qimgv_base PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Svg
    Qt6::PrintSupport
    Qt6::DBus
    qimgv_sanitizers
    # the thumbnail store's key reader inflates zTXt/iTXt payloads itself:
    # qUncompress wants Qt's own length prefix, which a PNG chunk does not carry
    ZLIB::ZLIB)
if(EXIV2)
    # PUBLIC, not PRIVATE: this macro is a property of "is Exiv2 available",
    # and every consumer that compiles a TU including exiv2 headers (the test
    # binaries among them) needs the same answer. Declared once here, it
    # reaches every layer, the executable and the tests by inheritance.
    target_link_libraries(qimgv_base PUBLIC PkgConfig::Exiv2)
    target_compile_definitions(qimgv_base PUBLIC USE_EXIV2)
endif()
if(KDE_SUPPORT)
    target_link_libraries(qimgv_base PUBLIC KF6::WindowSystem)
endif()
if(VIDEO_SUPPORT)
    # PUBLIC, same rule as USE_EXIV2: the test binaries that compile settings
    # tests need the answer the video.cpp TU got.
    target_compile_definitions(qimgv_base PUBLIC USE_MPV)
endif()
if(OPENCV_SUPPORT)
    target_link_libraries(qimgv_base PUBLIC ${OpenCV_LIBS})
endif()

add_library(qimgv_engine_access STATIC engine_access/components/directorymanager/enginebridge.cpp)
target_include_directories(qimgv_engine_access PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../engine/qimgv-engine-ffi/include)
# PRIVATE: the engine's symbols still reach every executable's link line (a
# static library's private links are carried as link-only), but no consumer
# compiles against the ABI by inheriting it.
target_link_libraries(qimgv_engine_access PUBLIC qimgv_base PRIVATE qimgv_engine_ffi)

add_library(qimgv_model STATIC
    model/components/documentinput.cpp
    model/components/fullpixelsjob.cpp
    model/gui/idirectoryview.cpp
)
target_link_libraries(qimgv_model PUBLIC qimgv_engine_access)

add_library(qimgv_widgets STATIC
    widgets/gui/windowshell.cpp
    widgets/gui/overlayhost.cpp
    widgets/gui/dialoghost.cpp
    widgets/gui/crop/cropcontroller.cpp
)
target_link_libraries(qimgv_widgets PUBLIC qimgv_model Qt6::OpenGLWidgets)

add_library(qimgv_app STATIC
    app/core.cpp
    controllers/navigationcontroller.cpp
    controllers/fileopscontroller.cpp
    controllers/selectionquery.cpp
    controllers/editcontroller.cpp
    controllers/transfercontroller.cpp
    app/proxystyle.cpp
)
target_link_libraries(qimgv_app PUBLIC qimgv_widgets)

add_library(qimgv_resources OBJECT resources.qrc)
target_link_libraries(qimgv_resources PRIVATE Qt6::Core qimgv_sanitizers)

# The private feature macros every production TU compiled with before the
# split (qimgv_nongui and qimgv_gui both set them PRIVATE): unchanged in scope.
foreach(layer qimgv_base qimgv_engine_access qimgv_model qimgv_widgets qimgv_app)
    if(KDE_SUPPORT)
        target_compile_definitions(${layer} PRIVATE USE_KDE_BLUR)
    endif()
    if(OPENCV_SUPPORT)
        target_compile_definitions(${layer} PRIVATE USE_OPENCV)
    endif()
endforeach()

add_subdirectory(model/components)
add_subdirectory(model/sourcecontainers)
add_subdirectory(model/utils)
add_subdirectory(widgets/gui)
add_subdirectory(tests)
if(OPENCV_SUPPORT)
    add_subdirectory(model/3rdparty/QtOpenCV)
endif()

# C++ STANDARD

# LINK STUFF
target_link_libraries(qimgv PRIVATE qimgv_app qimgv_resources qimgv_sanitizers)
target_link_libraries(qimgv PRIVATE Qt6::Core Qt6::Widgets Qt6::Svg Qt6::PrintSupport)
# The Rust engine arrives through qimgv_engine_access (link-only): main.cpp does
# not compile against its C ABI.
# OPTION DEFINITIONS, LINKING
if(EXIV2)
    target_link_libraries(qimgv PRIVATE PkgConfig::Exiv2)
endif()
if(KDE_SUPPORT)
    target_link_libraries(qimgv PRIVATE KF6::WindowSystem)
    target_compile_definitions(qimgv PRIVATE USE_KDE_BLUR)
endif()
if(VIDEO_SUPPORT)
    target_compile_definitions(qimgv PRIVATE USE_MPV)
    if(WIN32)
        ADD_DEFINITIONS(-D_QIMGV_PLUGIN_DIR="plugins")
        ADD_DEFINITIONS(-D_QIMGV_PLAYER_PLUGIN="player_mpv.dll")
    else()
        ADD_DEFINITIONS(-D_QIMGV_PLUGIN_DIR="${QIMGV_PLUGIN_DIR}")
        ADD_DEFINITIONS(-D_QIMGV_PLAYER_PLUGIN="player_mpv.so")
    endif()
endif()
if(OPENCV_SUPPORT)
    target_link_libraries(qimgv PRIVATE ${OpenCV_LIBS})
    target_compile_definitions(qimgv PRIVATE USE_OPENCV)
endif()

# generate proper GUI program on specified platform
if(WIN32) # Check if we are on Windows
    if(MSVC) # Check if we are using the Visual Studio compiler
        set_target_properties(qimgv PROPERTIES WIN32_EXECUTABLE ON)
        target_link_options(qimgv PRIVATE "/ENTRY:mainCRTStartup")
    elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_link_options(qimgv PRIVATE "-mwindows")
    elseif(CMAKE_CXX_COMPILER_ID MATCHES ".*Clang")
        set(CMAKE_CXX_FLAGS "$ENV{CMAKE_CXX_FLAGS} -Wno-shift-negative-value")
        set(CMAKE_EXE_LINKER_FLAGS "$ENV{CMAKE_EXE_LINKER_FLAGS} -fuse-ld=lld")
        target_link_options(qimgv PRIVATE "-mwindows")
    else()
        message(SEND_ERROR "You are using an unsupported Windows compiler! (Not MSVC or GCC)")
    endif(MSVC)
elseif(NOT UNIX)
    message(SEND_ERROR "You are on an unsupported platform! (Not Win32 or Unix)")
endif()

## INSTALLATION
set_target_properties(qimgv PROPERTIES OUTPUT_NAME impulse)
install(TARGETS qimgv DESTINATION bin)

# .desktop
install(FILES distrib/impulse.desktop
    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications)

# icons
foreach(icon IN ITEMS 16x16 22x22 24x24 32x32 36x36 48x48 64x64 128x128 256x256)
    install(FILES distrib/hicolor/${icon}/apps/impulse.png DESTINATION
        ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/${icon}/apps)
endforeach()
install(FILES distrib/hicolor/scalable/apps/impulse.svg
    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/scalable/apps)

# AppData manifest
install(FILES distrib/impulse.appdata.xml DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/metainfo)

# Install internationalization language files
if(WIN32)
    install(DIRECTORY "${PROJECT_BINARY_DIR}/src/translations" DESTINATION "${CMAKE_INSTALL_BINDIR}")
else()
    ADD_DEFINITIONS(-DTRANSLATIONS_PATH="${CMAKE_INSTALL_FULL_DATAROOTDIR}/impulse/translations")
    install(DIRECTORY "${PROJECT_BINARY_DIR}/src/translations" DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/impulse")
endif()

# uninstall target
if(NOT TARGET uninstall)
  configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake_uninstall.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake"
    IMMEDIATE @ONLY)

  add_custom_target(uninstall
    COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake)
endif()

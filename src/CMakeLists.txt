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

# ADD EXECUTABLE
# main.cpp alone: everything else is the layer libraries below, which the test
# binaries link too, instead of a hand-copied list of source files.
add_executable(qimgv
    main.cpp
    qimgv.rc
)

# 1. 'qimgv_lupdate' updates the .ts files (run it manually)
# 2. .ts are compiled to .qm by qt_add_lrelease
qt_add_lupdate(qimgv TS_FILES ${TS_FILES})
qt_add_lrelease(qimgv
    TS_FILES ${TS_FILES}
    QM_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/translations"
    QM_FILES_OUTPUT_VARIABLE QM_FILES
)

# ADD SOURCES
# The application is a stack of STATIC libraries, one per layer. Each layer is
# a directory under src/, and that directory is the layer's include root:
#   qimgv_base           base/: settings, themes, shared resources, shortcuts,
#                        input map, scripts, the version
#   qimgv_engine_access  engine_access/: QObject/Settings bridge and engine ABI
#   qimgv_engine_adapters engine_adapters/: stateless media/file FFI adapters
#   qimgv_model          model/: listing, decode, caches, the pool, file ops
#   qimgv_widgets_api    widgets_api/: the seams the controllers drive the
#                        window through (headers only, an INTERFACE library)
#   qimgv_widgets        widgets/: the widget tree
#   qimgv_controllers    controllers/: navigation, file ops, edit, transfer, the
#                        selection query
#   qimgv_app            app/: Core and the proxy style, the composition root
#
# Two directions are build facts, each held by the tool that owns it:
#   link     a layer links only the layers below it. src/tests links every
#            layer alone, whole-archive, into a do-nothing program
#            (layer_link_*), so a call into a higher layer is an undefined
#            symbol in the default build.
#   include  a layer compiles against its own root and the roots of what it
#            links, nothing else, so a higher layer's header is not found. The
#            three narrowings below are what the plain stack would not give:
#              - qimgv_model links qimgv_engine_access PRIVATE: the widget
#                tree inherits no bridge root and cannot name EngineBridge
#                (R1). A file above the model that does name it links
#                qimgv_engine_access itself.
#              - qimgv_controllers compiles against widgets_api, not the
#                widget tree, and links the widget tree link-only
#                ($<LINK_ONLY>): it calls DialogHost, but no header of the
#                widget tree, gui/mainwindow.h among them, is on its path,
#                and neither is app/ (R17).
#              - the FFI include directory is PRIVATE to the two engine adapter
#                targets, so application/model layers cannot include qimgv_engine.h.
# A quoted include also searches the including file's own directory first;
# that lookup cannot cross a layer, because a layer's files share only their
# own directory.
#
# qimgv_resources stays OBJECT on purpose: the compiled .qrc registers itself
# from a static initializer that nothing references by name, and a static
# archive would let the linker drop it. An object library is linked whole.

add_library(qimgv_base STATIC
    base/appversion.cpp
    base/colorscheme.cpp
    base/preferencecodec.cpp
    base/preferences.cpp
    base/settings.cpp
    base/settings_serialization.cpp
    base/settings_theme.cpp
    base/runtime.cpp
    base/shortcutbuilder.cpp
    base/shortcuttokens.cpp
    base/themestore.cpp
    base/utils/inputmap.cpp
)
target_sources(qimgv_base PUBLIC FILE_SET CXX_MODULES FILES
    base/input_module.cpp
    base/preferences_module.cpp
    base/runtime_module.cpp
    base/theme_module.cpp)
target_include_directories(qimgv_base PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/base)
# Qt usage requirements remain on the base; third-party codecs are private
# dependencies of qimgv_codec_adapter.
target_link_libraries(qimgv_base PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Svg
    Qt6::PrintSupport
    Qt6::DBus
    qimgv_sanitizers)
if(EXIV2)
    # PUBLIC, not PRIVATE: this macro is a property of "is Exiv2 available",
    # and metadata fixture tests need the same answer. Declared once here, it
    # reaches every layer, the executable and the tests by inheritance.
    # Availability is a value contract; the library itself belongs to the adapter.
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

add_library(qimgv_engine_access STATIC engine_access/components/directorymanager/enginebridge.cpp)
target_include_directories(qimgv_engine_access PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../engine/qimgv-engine-ffi/include)
target_link_libraries(qimgv_engine_access PUBLIC Qt6::Core Qt6::Gui PRIVATE qimgv_base qimgv_engine_ffi)
target_include_directories(qimgv_engine_access PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/engine_access ${CMAKE_CURRENT_SOURCE_DIR}/base)

# Allocation-free file/PNG protocol and synchronous result validation. Only
# noexcept sinks can enter; Qt conversions live in the EH-enabled adapters.
add_library(qimgv_engine_seam STATIC engine_seam/engineoperations.cpp)
set_target_properties(qimgv_engine_seam PROPERTIES AUTOMOC OFF)
target_include_directories(qimgv_engine_seam
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/engine_seam_api ${CMAKE_CURRENT_SOURCE_DIR}/engine_seam_api/types
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/engine_seam ${CMAKE_CURRENT_SOURCE_DIR}/../engine/qimgv-engine-ffi/include)
target_link_libraries(qimgv_engine_seam PRIVATE qimgv_engine_ffi qimgv_sanitizers)
target_compile_options(qimgv_engine_seam PRIVATE -fno-exceptions)

# Stateless adapters keep utility calls out of the QObject bridge. Their public
# headers use QtCore value types only; both the C header and Rust archive remain
# private implementation dependencies.
add_library(qimgv_engine_adapters STATIC
    engine_adapters/utils/metaprobe.cpp
    engine_adapters/utils/resample.cpp
    engine_adapters/utils/pngtext.cpp
    engine_adapters/utils/pngdecode.cpp
    engine_adapters/utils/fileprimitives.cpp)
target_sources(qimgv_engine_adapters PUBLIC FILE_SET CXX_MODULES FILES
    engine_adapters/utils/fileprimitives_module.cpp
    engine_adapters/utils/media_module.cpp)
target_include_directories(qimgv_engine_adapters
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../engine/qimgv-engine-ffi/include
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/engine_adapters ${CMAKE_CURRENT_SOURCE_DIR}/engine_seam_api/types)
target_link_libraries(qimgv_engine_adapters PUBLIC Qt6::Core Qt6::Gui
    PRIVATE qimgv_engine_ffi qimgv_engine_seam qimgv_sanitizers)

# Codec objects never leave this private, independently linked backend. Only
# model sees its narrow API; neither GUI usage requirements nor Qt's plugin
# implementation headers can carry that API upward through the stack.
add_library(qimgv_animation_decode STATIC animation_decode/animationdecoder.cpp)
target_include_directories(qimgv_animation_decode
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/animation_decode_api
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/animation_decode)
target_link_libraries(qimgv_animation_decode PRIVATE qimgv_base)

# Complete output-job backend: no base, model, Settings or QtWidgets usage
# requirements. QObject job moc belongs to this archive alone.
add_library(qimgv_image_backend STATIC
    image_backend/components/imageexportjob.cpp
    image_backend/components/editdraftpersistence.cpp
    image_backend/components/workerpool/workerpool.cpp
    image_backend/utils/diagnostics.cpp
    image_backend/utils/pngencoding.cpp
    image_backend/utils/pngoutput.cpp
    image_backend/utils/schedlog.cpp
)
target_sources(qimgv_image_backend PUBLIC FILE_SET CXX_MODULES FILES
    image_backend/utils/diagnostics_module.cpp)
target_sources(qimgv_image_backend PRIVATE FILE_SET png_modules TYPE CXX_MODULES FILES
    image_backend/utils/pngoutput_module.cpp)
target_include_directories(qimgv_image_backend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/image_backend)
target_link_libraries(qimgv_image_backend PUBLIC Qt6::Core Qt6::Gui qimgv_sanitizers)
# Pilot only: annotate WorkerPool's registry; unrelated targets keep their policy.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set_source_files_properties(image_backend/components/workerpool/workerpool.cpp
        PROPERTIES COMPILE_OPTIONS "-Wthread-safety;-Wno-error=thread-safety")
endif()

# Exceptions stay enabled in this implementation-only third-party boundary.
add_library(qimgv_codec_adapter STATIC codec_adapter/metadata.cpp)
target_include_directories(qimgv_codec_adapter PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/codec_adapter_api
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/codec_adapter)
target_link_libraries(qimgv_codec_adapter PUBLIC Qt6::Core Qt6::Gui PRIVATE qimgv_sanitizers)
if(EXIV2)
    target_link_libraries(qimgv_codec_adapter PRIVATE PkgConfig::Exiv2)
    target_compile_definitions(qimgv_codec_adapter PRIVATE USE_EXIV2)
endif()

add_library(qimgv_model STATIC
    model/components/documentinput.cpp
    model/components/fullpixelsjob.cpp
    model/gui/idirectoryview.cpp
)
target_sources(qimgv_model PUBLIC FILE_SET CXX_MODULES FILES
    model/components/actionmanager/actions_module.cpp
    model/components/directorymanager/listing_module.cpp
    model/components/documents_module.cpp
    model/components/scriptmanager/commands_module.cpp
    model/components/thumbnailer/thumbnails_module.cpp
    model/utils/files_module.cpp
    model/utils/images_module.cpp
    model/utils/pixels_module.cpp
    model/utils/logging_module.cpp)
target_sources(qimgv_model PRIVATE FILE_SET playback_modules TYPE CXX_MODULES FILES
    model/components/playback_module.cpp)
target_include_directories(qimgv_model PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/model)
# PRIVATE: see above. The archive still reaches every link line (a static
# library's private links are carried link-only).
target_link_libraries(qimgv_model PUBLIC qimgv_base qimgv_image_backend
    PRIVATE qimgv_engine_access qimgv_engine_adapters qimgv_animation_decode qimgv_codec_adapter
    spdlog::spdlog_header_only)

target_compile_definitions(qimgv_model PRIVATE
    "$<$<PLATFORM_ID:Windows>:SPDLOG_WCHAR_FILENAMES>")

add_library(qimgv_widgets_api INTERFACE)
target_include_directories(qimgv_widgets_api INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/widgets_api)
target_link_libraries(qimgv_widgets_api INTERFACE qimgv_base)

add_library(qimgv_widgets STATIC
    widgets/gui/customwidgets/thumbnaillayout.cpp
    widgets/gui/titles.cpp
    widgets/gui/windowshell.cpp
    widgets/gui/overlayhost.cpp
    widgets/gui/dialoghost.cpp
    widgets/gui/crop/cropcontroller.cpp
)
target_sources(qimgv_widgets PUBLIC FILE_SET CXX_MODULES FILES
    widgets/gui/painting_module.cpp
    widgets/gui/titles_module.cpp)
target_include_directories(qimgv_widgets PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/widgets)
# widgets_api's two Qt objects (IOverlayHost, DialogHost) are compiled here,
# with the widget tree: their definitions live in it (widgets/gui/CMakeLists.txt)
target_link_libraries(qimgv_widgets PUBLIC qimgv_model qimgv_widgets_api Qt6::OpenGLWidgets)

add_library(qimgv_controllers STATIC
    controllers/navigationcontroller.cpp
    controllers/navigationtrace.cpp
    controllers/fileopscontroller.cpp
    controllers/selectionquery.cpp
    controllers/editcontroller.cpp
    controllers/transfercontroller.cpp
    controllers/utils/scheduler.cpp
)
target_sources(qimgv_controllers PUBLIC FILE_SET CXX_MODULES FILES
    controllers/selection_module.cpp)
target_include_directories(qimgv_controllers PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/controllers)
target_link_libraries(qimgv_controllers
    PUBLIC qimgv_model qimgv_widgets_api
    PRIVATE qimgv_engine_access "$<LINK_ONLY:qimgv_widgets>")

add_library(qimgv_app STATIC
    app/core.cpp
    app/observability.cpp
    app/proxystyle.cpp
)
target_include_directories(qimgv_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/app)
# qimgv_engine_access PUBLIC: core.h names EngineBridge, and core.h is what the
# executable and the Core-level test suites include
target_link_libraries(qimgv_app PUBLIC qimgv_controllers qimgv_widgets qimgv_engine_access)

add_library(qimgv_resources OBJECT resources.qrc)
target_link_libraries(qimgv_resources PRIVATE Qt6::Core qimgv_sanitizers)

if(KDE_SUPPORT)
    foreach(layer qimgv_base qimgv_engine_access qimgv_engine_adapters qimgv_model qimgv_widgets qimgv_controllers qimgv_app)
        target_compile_definitions(${layer} PRIVATE USE_KDE_BLUR)
    endforeach()
endif()

# Module interfaces are scanned automatically. Only their implementation units
# and direct importers need additional scans, including across static libraries.
set_source_files_properties(
    app/core.cpp
    app/observability.cpp
    base/appversion.cpp
    base/colorscheme.cpp
    base/preferencecodec.cpp
    base/preferences.cpp
    base/runtime.cpp
    base/settings.cpp
    base/settings_serialization.cpp
    base/settings_theme.cpp
    base/shortcutbuilder.cpp
    base/shortcuttokens.cpp
    base/themestore.cpp
    base/utils/inputmap.cpp
    controllers/editcontroller.cpp
    controllers/fileopscontroller.cpp
    controllers/navigationcontroller.cpp
    controllers/navigationtrace.cpp
    controllers/selectionquery.cpp
    controllers/transfercontroller.cpp
    engine_access/components/directorymanager/enginebridge.cpp
    engine_adapters/utils/fileprimitives.cpp
    engine_adapters/utils/metaprobe.cpp
    engine_adapters/utils/pngtext.cpp
    engine_adapters/utils/resample.cpp
    image_backend/components/editdraftpersistence.cpp
    image_backend/components/workerpool/workerpool.cpp
    image_backend/utils/diagnostics.cpp
    image_backend/utils/pngencoding.cpp
    image_backend/utils/pngoutput.cpp
    main.cpp
    model/components/actionmanager/actionmanager.cpp
    model/components/actionmanager/actions_table.cpp
    model/components/actionmanager/bindingpolicy.cpp
    model/components/actionmanager/shortcutprojection.cpp
    model/components/animationjob.cpp
    model/components/animationruntime.cpp
    model/components/animationsession.cpp
    model/components/cache/thumbnailcache.cpp
    model/components/directorymanager/directorymanager.cpp
    model/components/directorymanager/listing.cpp
    model/components/directorymodel.cpp
    model/components/directorypresenter.cpp
    model/components/documentcapture.cpp
    model/components/documentidentity.cpp
    model/components/documentinput.cpp
    model/components/documentoperations.cpp
    model/components/editjob.cpp
    model/components/fileops/fileoperationpaths.cpp
    model/components/fileops/fileoperationrunner.cpp
    model/components/fileopsservice.cpp
    model/components/fullpixelscoordinator.cpp
    model/components/fullpixelsjob.cpp
    model/components/loader/loader.cpp
    model/components/loader/loaderrunnable.cpp
    model/components/savejob.cpp
    model/components/scaler/scaler.cpp
    model/components/scaler/scalerrunnable.cpp
    model/components/scriptmanager/commands.cpp
    model/components/scriptmanager/scriptmanager.cpp
    model/components/thumbnailer/thumbnailer.cpp
    model/components/thumbnailer/thumbnailerrunnable.cpp
    model/components/thumbnailer/thumbnailworker.cpp
    model/sourcecontainers/documentinfo.cpp
    model/sourcecontainers/imageanimated.cpp
    model/sourcecontainers/imagestatic.cpp
    model/sourcecontainers/stilldecode.cpp
    model/utils/fatalsignal.cpp
    model/utils/filelog.cpp
    model/utils/fileoperations.cpp
    model/utils/folderend.cpp
    model/utils/imagefactory.cpp
    model/utils/imagelib.cpp
    model/utils/stallwatch.cpp
    widgets/gui/contextmenu.cpp
    widgets/gui/crop/cropoverlay.cpp
    widgets/gui/crop/croppanel.cpp
    widgets/gui/customwidgets/iconwidget.cpp
    widgets/gui/customwidgets/keysequenceedit.cpp
    widgets/gui/customwidgets/spinboxinputfix.cpp
    widgets/gui/customwidgets/styledcombobox.cpp
    widgets/gui/customwidgets/thumbnaildelegate.cpp
    widgets/gui/customwidgets/thumbnaillayout.cpp
    widgets/gui/customwidgets/thumbnaillistview.cpp
    widgets/gui/dialogs/filereplacedialog.cpp
    widgets/gui/dialogs/resizedialog.cpp
    widgets/gui/dialogs/settingsdialog.cpp
    widgets/gui/dialogs/settingsdialog_editors.cpp
    widgets/gui/dialogs/shortcutcreatordialog.cpp
    widgets/gui/folderview/filesystemmodelcustom.cpp
    widgets/gui/folderview/foldergridview.cpp
    widgets/gui/folderview/fvoptionspopup.cpp
    widgets/gui/folderview/treeviewcustom.cpp
    widgets/gui/mainwindow.cpp
    widgets/gui/overlays/clickzoneoverlay.cpp
    widgets/gui/overlays/copyoverlay.cpp
    widgets/gui/overlays/renameoverlay.cpp
    widgets/gui/overlays/saveconfirmoverlay.cpp
    widgets/gui/pixmaputils.cpp
    widgets/gui/titles.cpp
    widgets/gui/viewers/imageviewerv2.cpp
    widgets/gui/viewers/viewerwidget.cpp
    PROPERTIES CXX_SCAN_FOR_MODULES ON)

add_subdirectory(model/components)
add_subdirectory(model/sourcecontainers)
add_subdirectory(model/utils)
add_subdirectory(widgets/gui)
add_subdirectory(tests)

# C++ STANDARD

# LINK STUFF
target_link_libraries(qimgv PRIVATE qimgv_app qimgv_resources qimgv_sanitizers)
target_link_libraries(qimgv PRIVATE Qt6::Core Qt6::Widgets Qt6::Svg Qt6::PrintSupport)
# The Rust engine arrives through qimgv_engine_access (link-only): main.cpp does
# not compile against its C ABI.
# OPTION DEFINITIONS, LINKING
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

# generate proper GUI program on specified platform
if(WIN32) # Check if we are on Windows
    if(MSVC) # Check if we are using the Visual Studio compiler
        set_target_properties(qimgv PROPERTIES WIN32_EXECUTABLE ON)
        target_link_options(qimgv PRIVATE "/ENTRY:mainCRTStartup")
    else()
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            set(CMAKE_CXX_FLAGS "$ENV{CMAKE_CXX_FLAGS} -Wno-shift-negative-value")
            set(CMAKE_EXE_LINKER_FLAGS "$ENV{CMAKE_EXE_LINKER_FLAGS} -fuse-ld=lld")
        endif()
        target_link_options(qimgv PRIVATE "-mwindows")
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
    install(FILES ${QM_FILES} DESTINATION "${CMAKE_INSTALL_BINDIR}/translations")
else()
    ADD_DEFINITIONS(-DTRANSLATIONS_PATH="${CMAKE_INSTALL_FULL_DATAROOTDIR}/impulse/translations")
    install(FILES ${QM_FILES} DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/impulse/translations")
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

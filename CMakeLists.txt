cmake_minimum_required(VERSION 3.21)
project(CHARONOS VERSION 1.2.9 LANGUAGES CXX)
set(CHARONOS_DISPLAY_VERSION "${PROJECT_VERSION}")
set(CHARONOS_PACKAGE_VERSION "${PROJECT_VERSION}")

# CHARONOS Lite: the same viewer, annotation, Easy 2D Animation and Layers tools without the
# multi-track timeline editor, the motion graph and the AI (MCP) integration. Android builds are
# always Lite. yt-dlp / video downloading is NOT available on Android.
option(CHARONOS_LITE "Build CHARONOS Lite" OFF)
if(ANDROID)
  set(CHARONOS_LITE ON CACHE BOOL "" FORCE)
endif()
if(CHARONOS_LITE)
  set(CHARONOS_PRODUCT "CHARONOS Lite")
  set(CHARONOS_EXE "CHARONOS-Lite")
else()
  set(CHARONOS_PRODUCT "CHARONOS")
  set(CHARONOS_EXE "CHARONOS")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

if(ANDROID)
  set(FFMPEG_ROOT "" CACHE PATH "FFmpeg for Android (include/, lib/*.so)")
else()
  set(FFMPEG_ROOT "" CACHE PATH "FFmpeg shared dev build (include/, lib/, bin/)")
endif()
if(NOT FFMPEG_ROOT OR NOT IS_DIRECTORY "${FFMPEG_ROOT}")
  message(FATAL_ERROR
    "FFmpeg was not found.\n"
    "  Pass -DFFMPEG_ROOT=<path> pointing at a shared FFmpeg dev build that contains\n"
    "  include/, lib/ and bin/ (the build must be --enable-shared --enable-gpl).\n"
    "  See docs/BUILD.md for a step-by-step setup.")
endif()

# GitHub 'owner/repo' used by the update checker and the release links. Override it for your own
# fork: -DCHARONOS_REPOSITORY=yourname/yourrepo
set(CHARONOS_REPOSITORY "Baek121088/CHARONOS" CACHE STRING "GitHub owner/repo for updates and release links")

find_package(Qt6 REQUIRED COMPONENTS Widgets OpenGL OpenGLWidgets Svg Network CorePrivate GuiPrivate)

# Optional embedded Python for trusted plugins. Missing pybind11/Python does not
# fail the build: PluginHost falls back to the lifecycle-only null runtime.
option(CHARONOS_PYTHON "Embed Python for plugins (requires Python3 + pybind11)" ON)
set(CHARONOS_HAVE_PYTHON OFF)
if(CHARONOS_PYTHON)
  find_package(Python3 QUIET COMPONENTS Interpreter Development)
  find_package(pybind11 QUIET CONFIG)
  if(Python3_FOUND AND pybind11_FOUND)
    set(CHARONOS_HAVE_PYTHON ON)
    message(STATUS "CHARONOS: embedded Python enabled (${Python3_VERSION})")
  else()
    message(STATUS "CHARONOS: embedded Python disabled (Python3/pybind11 not found); null runtime")
  endif()
endif()

set(FFMPEG_LIBS avformat avcodec avutil swscale swresample)
add_library(ffmpeg INTERFACE)
target_include_directories(ffmpeg INTERFACE "${FFMPEG_ROOT}/include")
set(FFMPEG_SHARED_LIBS "")
foreach(lib ${FFMPEG_LIBS})
  if(ANDROID)
    target_link_libraries(ffmpeg INTERFACE "${FFMPEG_ROOT}/lib/lib${lib}.so")
    list(APPEND FFMPEG_SHARED_LIBS "${FFMPEG_ROOT}/lib/lib${lib}.so")
  else()
    target_link_libraries(ffmpeg INTERFACE "${FFMPEG_ROOT}/lib/${lib}.lib")
  endif()
endforeach()

set(APP_SOURCES
  src/main.cpp
  src/app/Edition.h
  src/app/ReleaseInfo.h           src/app/ReleaseInfo.cpp
  src/app/SecurityHelpers.h       src/app/SecurityHelpers.cpp
  src/app/UpdateChecker.h         src/app/UpdateChecker.cpp
  src/app/Open3DRelay.h           src/app/Open3DRelay.cpp
  src/bridge/MayaPlayblastBridge.h src/bridge/MayaPlayblastBridge.cpp
  src/platform/Platform.h         src/platform/Platform.cpp
  src/plugins/PluginTypes.h       src/plugins/PluginTypes.cpp
  src/plugins/PluginPaths.h       src/plugins/PluginPaths.cpp
  src/plugins/PluginManifest.h    src/plugins/PluginManifest.cpp
  src/plugins/PluginInstaller.h   src/plugins/PluginInstaller.cpp
  src/plugins/PluginManager.h     src/plugins/PluginManager.cpp
  src/plugins/PluginLogger.h      src/plugins/PluginLogger.cpp
  src/plugins/PluginSettings.h    src/plugins/PluginSettings.cpp
  src/plugins/PluginRuntime.h
  src/plugins/NullPluginRuntime.h src/plugins/NullPluginRuntime.cpp
  src/plugins/PythonPluginRuntime.h src/plugins/PythonPluginRuntime.cpp
  src/plugins/HostContext.h
  src/plugins/PluginHost.h        src/plugins/PluginHost.cpp
  src/plugins/PluginManagerDock.h src/plugins/PluginManagerDock.cpp
  src/plugins/CharonosBindings.h  src/plugins/CharonosBindings.cpp
  src/media/MediaInfo.h
  src/media/FrameSource.h
  src/media/VideoFrame.h          src/media/VideoFrame.cpp
  src/media/VideoDecoder.h        src/media/VideoDecoder.cpp
  src/media/ImageSequenceSource.h src/media/ImageSequenceSource.cpp
  src/media/FrameCache.h          src/media/FrameCache.cpp
  src/media/FrameServer.h         src/media/FrameServer.cpp
  src/media/MediaLibrary.h        src/media/MediaLibrary.cpp
  src/media/AudioClip.h           src/media/AudioClip.cpp
  src/media/AudioEngine.h
  src/media/AudioClock.h
  src/media/AudioMix.h            src/media/AudioMix.cpp
  src/model/Sequence.h
  src/model/ReviewRange.h
  src/export/VideoEncoder.h       src/export/VideoEncoder.cpp
  src/export/Exporter.h           src/export/Exporter.cpp
  src/media/CanvasSource.h
  src/ui/ConsoleDock.h src/ui/ConsoleDock.cpp
  src/ui/HotkeyManager.h src/ui/HotkeyManager.cpp
  src/ui/ExportDialog.h           src/ui/ExportDialog.cpp
  src/ui/FrameExportDialog.h      src/ui/FrameExportDialog.cpp
  src/ui/SetupWizard.h            src/ui/SetupWizard.cpp
  src/ui/CompareBar.h             src/ui/CompareBar.cpp
  src/ui/Icons.h                  src/ui/Icons.cpp
  src/ui/Palette.h
  src/ui/StrokePanel.h            src/ui/StrokePanel.cpp
  src/ui/AdjustEditor.h           src/ui/AdjustEditor.cpp
  src/ui/PenSettingsPanel.h       src/ui/PenSettingsPanel.cpp
  src/ui/FrameNotesPanel.h        src/ui/FrameNotesPanel.cpp
  src/ui/ABDelegate.h             src/ui/ABDelegate.cpp
  src/model/Track.h               src/model/Track.cpp
  src/track/Tracker.h             src/track/Tracker.cpp
  src/model/Annotation.h          src/model/Annotation.cpp
  src/model/AnnotationPainter.h   src/model/AnnotationPainter.cpp
  src/model/PenShaping.h          src/model/PenShaping.cpp
  src/model/Mesh3D.h              src/model/Mesh3D.cpp
  src/model/UsdaReader.h          src/model/UsdaReader.cpp
  src/model/UsdScene.h            src/model/UsdScene.cpp
  src/model/SceneAnimator3D.h     src/model/SceneAnimator3D.cpp
  src/model/Project.h             src/model/Project.cpp
  src/model/Adjust.h
  src/model/TimelineModel.h       src/model/TimelineModel.cpp
  src/model/NoteClips.h           src/model/NoteClips.cpp
  src/analysis/AnalysisFilter.h   src/analysis/AnalysisFilter.cpp
  src/ui/Viewport.h               src/ui/Viewport.cpp
  src/ui/Viewport3D.h             src/ui/Viewport3D.cpp
  src/ui/GridOverlay.h            src/ui/GridOverlay.cpp
  src/ui/Timeline.h               src/ui/Timeline.cpp
  src/ui/MainWindow.h             src/ui/MainWindow.cpp
  src/ui/MainWindowPanels.cpp
  src/ui/LayerWidgets.h           src/ui/LayerWidgets.cpp
  src/ui/MainWindowTimeline.cpp
  # The editor classes stay compiled in Lite (the playback code shares their model); they are
  # simply never created there.
  src/ui/TimelineEditor.h         src/ui/TimelineEditor.cpp
  src/ui/MotionGraph.h            src/ui/MotionGraph.cpp
  src/ui/Style.h                  src/ui/Style.cpp
)
if(NOT CHARONOS_LITE)
  list(APPEND APP_SOURCES src/ui/MainWindowAi.cpp src/ai/McpServer.h src/ai/McpServer.cpp
       src/ui/VideoDownloaderDialog.h src/ui/VideoDownloaderDialog.cpp)
endif()
if(ANDROID)
  list(APPEND APP_SOURCES src/media/AudioEngineAndroid.cpp)
else()
  configure_file(res/app.rc.in "${CMAKE_BINARY_DIR}/app.rc" @ONLY)
  list(APPEND APP_SOURCES src/media/AudioEngine.cpp src/FileAssociation.h src/FileAssociation.cpp "${CMAKE_BINARY_DIR}/app.rc")
endif()

if(ANDROID)
  qt_add_executable(CHRONOS ${APP_SOURCES})
else()
  add_executable(CHRONOS WIN32 ${APP_SOURCES})
endif()

file(GLOB ICON_SVGS "${CMAKE_SOURCE_DIR}/res/icons/*.svg")
file(GLOB I18N_JSONS "${CMAKE_SOURCE_DIR}/res/i18n/*.json")
qt_add_resources(CHRONOS "app_resources" PREFIX "/" BASE res FILES res/app.png ${ICON_SVGS} ${I18N_JSONS})

target_include_directories(CHRONOS PRIVATE src)
set_target_properties(CHRONOS PROPERTIES OUTPUT_NAME ${CHARONOS_EXE})
target_compile_definitions(CHRONOS PRIVATE FRAMEREVIEW_VERSION="${CHARONOS_DISPLAY_VERSION}" CHARONOS_SEMVER="${PROJECT_VERSION}"
                           CHARONOS_REPOSITORY="${CHARONOS_REPOSITORY}")
if(WIN32)
  target_compile_definitions(CHRONOS PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
if(CHARONOS_LITE)
  target_compile_definitions(CHRONOS PRIVATE CHARONOS_LITE)
endif()
if(MSVC)
  target_compile_options(CHRONOS PRIVATE /utf-8 /W3 /permissive- /MP)
endif()
target_link_libraries(CHRONOS PRIVATE Qt6::Widgets Qt6::OpenGL Qt6::OpenGLWidgets Qt6::Svg Qt6::Network Qt6::CorePrivate Qt6::GuiPrivate ffmpeg)
if(CHARONOS_HAVE_PYTHON)
  target_compile_definitions(CHRONOS PRIVATE CHARONOS_HAVE_PYTHON=1)
  target_link_libraries(CHRONOS PRIVATE Python3::Python pybind11::embed)
endif()

if(ANDROID)
  # Qt's own Korean strings for its dialogs, read from the resources.
  get_target_property(QT_QMAKE Qt6::qmake IMPORTED_LOCATION)
  qt_add_resources(CHRONOS "qt_translations" PREFIX "/translations" BASE "${QT6_INSTALL_PREFIX}/translations"
    FILES "${QT6_INSTALL_PREFIX}/translations/qtbase_ko.qm"
          "${QT6_INSTALL_PREFIX}/translations/qtbase_ja.qm"
          "${QT6_INSTALL_PREFIX}/translations/qtbase_zh_CN.qm")
  target_link_libraries(CHRONOS PRIVATE aaudio log android)
  # QtAndroidPrivate::startActivity (QtCore private) for the system file picker.
  target_link_libraries(CHRONOS PRIVATE Qt6::CorePrivate)
  set_target_properties(CHRONOS PROPERTIES
    QT_ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_SOURCE_DIR}/android"
    QT_ANDROID_EXTRA_LIBS "${FFMPEG_SHARED_LIBS}"
    QT_ANDROID_MIN_SDK_VERSION 26
    QT_ANDROID_TARGET_SDK_VERSION 35
    QT_ANDROID_COMPILE_SDK_VERSION 36
    QT_ANDROID_VERSION_NAME "${PROJECT_VERSION}"
    QT_ANDROID_VERSION_CODE "${PROJECT_VERSION_MAJOR}${PROJECT_VERSION_MINOR}${PROJECT_VERSION_PATCH}00"
    QT_ANDROID_APP_NAME "${CHARONOS_PRODUCT}")
  return()
endif()

target_link_libraries(CHRONOS PRIVATE winmm shell32 psapi advapi32)

if(NOT CHARONOS_LITE)
  # CHARONOS MCP stdio bridge for AI assistants (relays to the server built into CHARONOS)
  add_executable(charonos_mcp tools/charonos_mcp.cpp)
  set_target_properties(charonos_mcp PROPERTIES OUTPUT_NAME charonos-mcp)
  target_compile_definitions(charonos_mcp PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(charonos_mcp PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(charonos_mcp PRIVATE Qt6::Core Qt6::Network)
  add_dependencies(CHRONOS charonos_mcp)
endif()

# English user guide (Help > User Guide) and the plugin guide (Plugin Manager > Guide) next to the exe
add_custom_command(TARGET CHRONOS POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:CHRONOS>/docs
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/docs/USER-GUIDE.html" $<TARGET_FILE_DIR:CHRONOS>/docs/
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/docs/PLUGIN_GUIDE.html" $<TARGET_FILE_DIR:CHRONOS>/docs/)

# Localized translations (Korean, Japanese, Simplified Chinese) for Qt's built-in dialogs
get_target_property(QT_QMAKE Qt6::qmake IMPORTED_LOCATION)
get_filename_component(QT_ROOT "${QT_QMAKE}/../.." ABSOLUTE)
add_custom_command(TARGET CHRONOS POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:CHRONOS>/translations
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${QT_ROOT}/translations/qtbase_ko.qm" $<TARGET_FILE_DIR:CHRONOS>/translations/
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${QT_ROOT}/translations/qtbase_ja.qm" $<TARGET_FILE_DIR:CHRONOS>/translations/
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${QT_ROOT}/translations/qtbase_zh_CN.qm" $<TARGET_FILE_DIR:CHRONOS>/translations/)

# Official bundled plugins (Timeline & Tracking; disabled by default)
if(EXISTS "${CMAKE_SOURCE_DIR}/plugins/official")
  add_custom_command(TARGET CHRONOS POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:CHRONOS>/plugins/official
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/plugins/official" $<TARGET_FILE_DIR:CHRONOS>/plugins/official)
endif()

# Plugin SDK: the embedded Python imports `charonos` from <exe dir>/sdk (PythonPluginRuntime). Without
# this copy a plain build\CHARONOS.exe fails to enable any plugin with
# "ModuleNotFoundError: No module named 'charonos'"; the installer already ships sdk\charonos.
if(EXISTS "${CMAKE_SOURCE_DIR}/sdk/charonos")
  add_custom_command(TARGET CHRONOS POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:CHRONOS>/sdk
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/sdk/charonos" $<TARGET_FILE_DIR:CHRONOS>/sdk/charonos)
endif()

# Window icon file next to the exe (older shortcuts; the app itself reads it from resources)
add_custom_command(TARGET CHRONOS POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/res/app.png" $<TARGET_FILE_DIR:CHRONOS>/app.png)

# FFmpeg runtime DLLs next to the executable
file(GLOB FFMPEG_DLLS "${FFMPEG_ROOT}/bin/*.dll")
add_custom_command(TARGET CHRONOS POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${FFMPEG_DLLS} $<TARGET_FILE_DIR:CHRONOS>)

# yt-dlp for the video downloader (New Project dialog + Tools > Video Downloader)
if(EXISTS "${CMAKE_SOURCE_DIR}/tools/yt-dlp/yt-dlp.exe")
  add_custom_command(TARGET CHRONOS POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/tools/yt-dlp/yt-dlp.exe" $<TARGET_FILE_DIR:CHRONOS>)
endif()

# The Maya side (tools/maya: the CHARONOS plug-in for Maya's Plug-in Manager and its USD exporter)
# goes next to the executable; the plug-in finds CHARONOS.exe from there.
file(GLOB CHARONOS_MAYA_SCRIPTS "${CMAKE_SOURCE_DIR}/tools/maya/*.py")
if(CHARONOS_MAYA_SCRIPTS)
  add_custom_command(TARGET CHRONOS POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:CHRONOS>/tools/maya
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CHARONOS_MAYA_SCRIPTS} $<TARGET_FILE_DIR:CHRONOS>/tools/maya/)
endif()

# Qt runtime DLLs and plugins next to the executable so the build tree runs standalone
# (without this, running build\CHARONOS.exe fails with missing Qt6Core/Gui/Widgets/Network DLLs).
find_program(WINDEPLOYQT_EXE windeployqt HINTS "${QT_ROOT}/bin")
if(WINDEPLOYQT_EXE)
  add_custom_command(TARGET CHRONOS POST_BUILD
    COMMAND "${WINDEPLOYQT_EXE}" --no-translations --no-compiler-runtime "$<TARGET_FILE:CHRONOS>"
    COMMENT "Deploying Qt runtime DLLs and plugins")
endif()

option(BUILD_DEV_TOOLS "Build the console verification tools" ON)
if(BUILD_DEV_TOOLS AND NOT CHARONOS_LITE)
  # Frame-exactness verification tool (console)
  add_executable(frame_verify tests/frame_verify.cpp
    src/media/VideoDecoder.cpp src/media/VideoDecoder.h src/media/VideoFrame.cpp)
  target_include_directories(frame_verify PRIVATE src)
  target_compile_definitions(frame_verify PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(frame_verify PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(frame_verify PRIVATE Qt6::Core Qt6::Gui ffmpeg)

  # Decode / cache throughput check (console)
  add_executable(playback_probe tests/playback_probe.cpp
    src/media/VideoDecoder.cpp src/media/VideoFrame.cpp src/media/FrameCache.cpp src/media/FrameServer.cpp src/media/FrameServer.h)
  target_include_directories(playback_probe PRIVATE src)
  target_compile_definitions(playback_probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(playback_probe PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(playback_probe PRIVATE Qt6::Core Qt6::Gui ffmpeg)

  # Phase-3 I7/I19: failed-frame retry/placeholder + resize/worker lock discipline.
  add_executable(frame_server_test tests/frame_server_test.cpp
    src/media/FrameServer.cpp src/media/FrameServer.h src/media/FrameCache.cpp src/media/VideoFrame.cpp)
  target_include_directories(frame_server_test PRIVATE src)
  target_compile_definitions(frame_server_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(frame_server_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(frame_server_test PRIVATE Qt6::Core Qt6::Gui ffmpeg)

  # Tracker accuracy test (console)
  add_executable(track_test tests/track_test.cpp src/track/Tracker.cpp
    src/media/VideoDecoder.cpp src/media/VideoDecoder.h src/media/VideoFrame.cpp)
  target_include_directories(track_test PRIVATE src)
  target_compile_definitions(track_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(track_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(track_test PRIVATE Qt6::Core Qt6::Gui ffmpeg)

  # Pressure stroke rendering check (console)
  add_executable(pressure_test tests/pressure_test.cpp src/model/AnnotationPainter.cpp src/model/Annotation.cpp src/model/PenShaping.cpp)
  target_include_directories(pressure_test PRIVATE src)
  if(MSVC)
    target_compile_options(pressure_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(pressure_test PRIVATE Qt6::Gui)
  add_test(NAME pressure_pen COMMAND pressure_test --pen)

  # Layer architecture check (console): annotation <-> layer wiring, visibility, opacity,
  # locking, save/load round-trip and legacy migration.
  add_executable(layer_test tests/layer_test.cpp
    src/model/Annotation.cpp src/model/AnnotationPainter.cpp src/model/Project.cpp
    src/model/TimelineModel.cpp src/model/NoteClips.cpp src/model/Track.cpp)
  target_include_directories(layer_test PRIVATE src)
  target_compile_definitions(layer_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    FRAMEREVIEW_VERSION="${CHARONOS_DISPLAY_VERSION}" CHARONOS_SEMVER="${PROJECT_VERSION}")
  if(MSVC)
    target_compile_options(layer_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(layer_test PRIVATE Qt6::Core Qt6::Gui)

  # Project parser security: bounded arrays/containers (PL-1) and project-dir confinement (PL-2).
  add_executable(project_load_test tests/project_load_test.cpp
    src/model/Annotation.cpp src/model/Project.cpp src/model/TimelineModel.cpp
    src/model/NoteClips.cpp src/model/Track.cpp)
  target_include_directories(project_load_test PRIVATE src)
  target_compile_definitions(project_load_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    FRAMEREVIEW_VERSION="${CHARONOS_DISPLAY_VERSION}" CHARONOS_SEMVER="${PROJECT_VERSION}")
  if(MSVC)
    target_compile_options(project_load_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(project_load_test PRIVATE Qt6::Core Qt6::Gui)

  # Phase-3 I9: fades stay inside the clip after normalize/trim (no negative clamp bound).
  add_executable(timeline_fade_test tests/timeline_fade_test.cpp
    src/model/Annotation.cpp src/model/Project.cpp src/model/TimelineModel.cpp
    src/model/NoteClips.cpp src/model/Track.cpp)
  target_include_directories(timeline_fade_test PRIVATE src)
  target_compile_definitions(timeline_fade_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    FRAMEREVIEW_VERSION="${CHARONOS_DISPLAY_VERSION}" CHARONOS_SEMVER="${PROJECT_VERSION}")
  if(MSVC)
    target_compile_options(timeline_fade_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(timeline_fade_test PRIVATE Qt6::Core Qt6::Gui)

  # Audio decode / clock check (console)
  add_executable(audio_test tests/audio_test.cpp src/media/AudioClip.cpp src/media/AudioEngine.cpp src/media/AudioMix.cpp src/media/VideoDecoder.cpp src/media/VideoFrame.cpp)
  target_include_directories(audio_test PRIVATE src)
  target_compile_definitions(audio_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(audio_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(audio_test PRIVATE Qt6::Core Qt6::Gui ffmpeg winmm)

  # Grid overlay paint check (console): all eight overlays,
  # and nothing is drawn outside the video rectangle.
  add_executable(grid_paint_test tests/grid_paint_test.cpp src/ui/GridOverlay.cpp)
  target_include_directories(grid_paint_test PRIVATE src)
  target_compile_definitions(grid_paint_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(grid_paint_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(grid_paint_test PRIVATE Qt6::Gui)

  # Annotation strokes: the fast outline fill must match round-joined pen strokes (anti-aliased).
  add_executable(annotation_stroke_test tests/annotation_stroke_test.cpp src/model/AnnotationPainter.cpp src/model/Annotation.cpp)
  target_include_directories(annotation_stroke_test PRIVATE src)
  target_compile_definitions(annotation_stroke_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(annotation_stroke_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(annotation_stroke_test PRIVATE Qt6::Gui)

  # Playback resolution selector: option filtering and aspect-preserving output geometry.
  add_executable(resolution_test tests/resolution_test.cpp)
  target_include_directories(resolution_test PRIVATE src)
  target_compile_definitions(resolution_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(resolution_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(resolution_test PRIVATE Qt6::Core)

  # Update/version comparison check (console): numeric compare, "v" prefix, pre-release
  # ordering, draft/pre-release rejection, asset picking and malformed/error handling.
  add_executable(update_test tests/update_test.cpp src/app/ReleaseInfo.cpp)
  target_include_directories(update_test PRIVATE src)
  target_compile_definitions(update_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    FRAMEREVIEW_VERSION="${CHARONOS_DISPLAY_VERSION}" CHARONOS_SEMVER="${PROJECT_VERSION}")
  if(MSVC)
    target_compile_options(update_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(update_test PRIVATE Qt6::Core)

  # Security regression checks: the shared URL / checksum / consent helpers.
  add_executable(security_test tests/security_test.cpp src/app/SecurityHelpers.cpp)
  target_include_directories(security_test PRIVATE src)
  target_compile_definitions(security_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(security_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(security_test PRIVATE Qt6::Core Qt6::Gui Qt6::Network)

  # 3D animation loader regression tests (FBX Binary/ASCII + Skinning, USDA UVs/xformOp, Alembic Ogawa).
  add_executable(mesh3d_anim_test tests/mesh3d_anim_test.cpp
    src/model/Mesh3D.h src/model/Mesh3D.cpp
    src/model/UsdaReader.cpp src/model/UsdScene.cpp src/model/SceneAnimator3D.cpp)
  target_include_directories(mesh3d_anim_test PRIVATE src)
  target_compile_definitions(mesh3d_anim_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    CHARONOS_TEST_FIXTURES="${CMAKE_SOURCE_DIR}/tests/fixtures")
  if(MSVC)
    target_compile_options(mesh3d_anim_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(mesh3d_anim_test PRIVATE Qt6::Core Qt6::Gui Qt6::CorePrivate)

  # Plugin foundation (Phase 1): manifest, safe installer, lifecycle.
  add_executable(plugin_manifest_test tests/plugin_manifest_test.cpp
    src/plugins/PluginManifest.cpp)
  target_include_directories(plugin_manifest_test PRIVATE src)
  target_compile_definitions(plugin_manifest_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(plugin_manifest_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(plugin_manifest_test PRIVATE Qt6::Core)

  add_executable(plugin_installer_test tests/plugin_installer_test.cpp
    src/plugins/PluginManifest.cpp src/plugins/PluginInstaller.cpp)
  target_include_directories(plugin_installer_test PRIVATE src)
  target_compile_definitions(plugin_installer_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(plugin_installer_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(plugin_installer_test PRIVATE Qt6::Core Qt6::Gui Qt6::CorePrivate)

  add_executable(plugin_lifecycle_test tests/plugin_lifecycle_test.cpp
    src/plugins/PluginTypes.cpp src/plugins/PluginPaths.cpp src/plugins/PluginManifest.cpp
    src/plugins/PluginInstaller.cpp src/plugins/PluginManager.cpp src/plugins/PluginLogger.cpp
    src/plugins/PluginSettings.cpp src/plugins/NullPluginRuntime.cpp src/plugins/PluginHost.cpp)
  target_include_directories(plugin_lifecycle_test PRIVATE src)
  target_compile_definitions(plugin_lifecycle_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(plugin_lifecycle_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(plugin_lifecycle_test PRIVATE Qt6::Core Qt6::Gui Qt6::CorePrivate)

  if(CHARONOS_HAVE_PYTHON)
    add_executable(plugin_python_test tests/plugin_python_test.cpp
      src/plugins/PluginTypes.cpp src/plugins/PluginPaths.cpp src/plugins/PluginManifest.cpp
      src/plugins/PluginInstaller.cpp src/plugins/PluginManager.cpp src/plugins/PluginLogger.cpp
      src/plugins/PluginSettings.cpp src/plugins/PythonPluginRuntime.cpp src/plugins/CharonosBindings.cpp
      src/plugins/PluginHost.cpp)
    target_include_directories(plugin_python_test PRIVATE src)
    target_compile_definitions(plugin_python_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN CHARONOS_HAVE_PYTHON=1 CHARONOS_PLUGIN_SDK_DIR="${CMAKE_SOURCE_DIR}/sdk")
    if(MSVC)
      target_compile_options(plugin_python_test PRIVATE /utf-8 /permissive-)
    endif()
    target_link_libraries(plugin_python_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::CorePrivate Python3::Python pybind11::embed)
  endif()
  add_executable(plugin_broad_api_test tests/plugin_broad_api_test.cpp
    src/plugins/PluginTypes.cpp src/plugins/PluginPaths.cpp src/plugins/PluginManifest.cpp
    src/plugins/PluginInstaller.cpp src/plugins/PluginManager.cpp src/plugins/PluginLogger.cpp
    src/plugins/PluginSettings.cpp src/plugins/PythonPluginRuntime.cpp src/plugins/CharonosBindings.cpp
    src/plugins/PluginHost.cpp)
  target_include_directories(plugin_broad_api_test PRIVATE src)
  target_compile_definitions(plugin_broad_api_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN CHARONOS_HAVE_PYTHON=1 CHARONOS_PLUGIN_SDK_DIR="${CMAKE_SOURCE_DIR}/sdk")
  if(MSVC)
    target_compile_options(plugin_broad_api_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(plugin_broad_api_test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::CorePrivate Python3::Python pybind11::embed)

  set(PLUGIN_UI_SOURCES ${APP_SOURCES})
  list(REMOVE_ITEM PLUGIN_UI_SOURCES src/main.cpp "${CMAKE_BINARY_DIR}/app.rc")
  add_executable(plugin_manager_ui_test tests/plugin_manager_ui_test.cpp ${PLUGIN_UI_SOURCES})
  qt_add_resources(plugin_manager_ui_test "app_resources" PREFIX "/" BASE res FILES res/app.png ${ICON_SVGS} ${I18N_JSONS})
  target_include_directories(plugin_manager_ui_test PRIVATE src)
  target_compile_definitions(plugin_manager_ui_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN FRAMEREVIEW_VERSION="${CHARONOS_DISPLAY_VERSION}" CHARONOS_SEMVER="${PROJECT_VERSION}")
  if(MSVC)
    target_compile_options(plugin_manager_ui_test PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(plugin_manager_ui_test PRIVATE Qt6::Widgets Qt6::OpenGL Qt6::OpenGLWidgets Qt6::Svg Qt6::Network Qt6::CorePrivate Qt6::GuiPrivate ffmpeg winmm shell32 psapi)
  if(CHARONOS_HAVE_PYTHON)
    target_link_libraries(plugin_manager_ui_test PRIVATE Python3::Python pybind11::embed)
  endif()
  if(EXISTS "${CMAKE_SOURCE_DIR}/plugins/official")
    add_custom_command(TARGET plugin_manager_ui_test POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:plugin_manager_ui_test>/plugins/official
      COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/plugins/official" $<TARGET_FILE_DIR:plugin_manager_ui_test>/plugins/official)
  endif()
endif()

option(BUILD_FEATURE_TESTS "Build interactive feature regression checks" OFF)
if(BUILD_FEATURE_TESTS AND NOT CHARONOS_LITE)
  find_package(Qt6 REQUIRED COMPONENTS Test)
  set(FEATURE_SOURCES ${APP_SOURCES})
  list(REMOVE_ITEM FEATURE_SOURCES src/main.cpp "${CMAKE_BINARY_DIR}/app.rc")
  add_executable(feature_regression tests/feature_regression.cpp ${FEATURE_SOURCES})
  qt_add_resources(feature_regression "app_resources" PREFIX "/" BASE res FILES res/app.png ${ICON_SVGS} ${I18N_JSONS})
  target_include_directories(feature_regression PRIVATE src)
  target_compile_definitions(feature_regression PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN FRAMEREVIEW_VERSION="${CHARONOS_DISPLAY_VERSION}" CHARONOS_SEMVER="${PROJECT_VERSION}"
    CHARONOS_TEST_FIXTURES="${CMAKE_SOURCE_DIR}/tests/fixtures")
  if(MSVC)
    target_compile_options(feature_regression PRIVATE /utf-8 /permissive-)
  endif()
  target_link_libraries(feature_regression PRIVATE Qt6::Test Qt6::Widgets Qt6::OpenGL Qt6::OpenGLWidgets Qt6::Svg Qt6::Network Qt6::CorePrivate Qt6::GuiPrivate ffmpeg winmm shell32 psapi)
  if(CHARONOS_HAVE_PYTHON)
    target_link_libraries(feature_regression PRIVATE Python3::Python pybind11::embed)
  endif()

  enable_testing()
  add_test(NAME feature_regression COMMAND feature_regression)
endif()


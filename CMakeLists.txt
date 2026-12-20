cmake_minimum_required(VERSION 3.20)

project(force_app VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

# --- force and force-2 ------------------------------------------------------
# Git submodules by default (git submodule update --init); point these at
# other checkouts to build against those instead. Their own CMakeLists files
# are used unchanged, and only their libraries are built for the app: their
# test harnesses stay out of the default build (EXCLUDE_FROM_ALL).
set(FORCE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/force" CACHE PATH
    "force checkout (screen capture: the screen_capture library)")
set(FORCE2_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/force-2" CACHE PATH
    "force-2 checkout (detection: the detector library)")
option(FORCE_APP_BUILD_TESTS "Build the platform-independent tests (app_core_test)" ON)

foreach(dir IN ITEMS "${FORCE2_SOURCE_DIR}" "${FORCE_SOURCE_DIR}")
    if(NOT EXISTS "${dir}/CMakeLists.txt")
        message(FATAL_ERROR "${dir} is empty. Run: git submodule update --init")
    endif()
endforeach()

# detector: OnnxDetector, the model registry and presets, ModelSwitcher.
# Builds on any platform; needs ONNXRUNTIME_ROOT (see force-2's README).
add_subdirectory("${FORCE2_SOURCE_DIR}" force-2 EXCLUDE_FROM_ALL)
# screen_capture: DXGI Desktop Duplication, Windows only.
if(WIN32)
    add_subdirectory("${FORCE_SOURCE_DIR}" force EXCLUDE_FROM_ALL)
endif()

# ONNX Runtime's DLLs must sit next to each executable that uses the detector
# (force-2 copies them for its own harness only). The CUDA provider DLLs are
# loaded at run time, so they are copied too. ONNXRUNTIME_LIBRARY is the cache
# entry force-2's CMakeLists sets when it finds the library by hand; with a
# package (vcpkg's onnxruntime port) vcpkg deploys the DLLs itself.
function(copy_onnxruntime_dlls target)
    if(NOT WIN32 OR NOT ONNXRUNTIME_LIBRARY)
        return()
    endif()
    get_filename_component(lib_dir "${ONNXRUNTIME_LIBRARY}" DIRECTORY)
    file(GLOB dlls "${lib_dir}/*.dll")
    if(dlls)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${dlls} $<TARGET_FILE_DIR:${target}>
            COMMENT "Copying ONNX Runtime DLLs next to ${target}")
    endif()
endfunction()

# --- Platform-independent core ----------------------------------------------
# Model and preset selection, the frame-boundary swap and per-frame
# detection (DetectionSession), coordinate helpers and the log buffer.
add_library(app_core STATIC
    src/capture_status.cpp
    src/capture_status.hpp
    src/geometry.cpp
    src/geometry.hpp
    src/json_export.cpp
    src/json_export.hpp
    src/log_buffer.cpp
    src/log_buffer.hpp
    src/session.cpp
    src/session.hpp
)
target_include_directories(app_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(app_core PUBLIC detector)

# --- The UI ---------------------------------------------------------------
# App (the window's contents), the theme and the Platform interface are
# portable. The Windows app implements Platform with force's capture and
# Direct3D 11; ui_shot implements it with a still image and OpenGL, to render
# the window to a PNG on Linux.
option(FORCE_APP_BUILD_UI_SHOT
       "Build ui_shot, which renders the app's window to a PNG (Linux: X11 and OpenGL)" OFF)

if(WIN32 OR FORCE_APP_BUILD_UI_SHOT)
    # Dear ImGui: on Windows vcpkg's imgui[win32-binding,dx11-binding]
    # (vcpkg.json), else fetched with the backends this platform needs.
    if(WIN32)
        find_package(imgui CONFIG QUIET)
    endif()
    if(NOT imgui_FOUND)
        message(STATUS "imgui package not found: fetching it with FetchContent")
        FetchContent_Declare(
            imgui
            GIT_REPOSITORY https://github.com/ocornut/imgui.git
            GIT_TAG        v1.93.1
            GIT_SHALLOW    TRUE
        )
        FetchContent_MakeAvailable(imgui)
        if(WIN32)
            set(imgui_backends
                ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
                ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp)
        else()
            set(imgui_backends ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
        endif()
        add_library(imgui_fetched STATIC
            ${imgui_SOURCE_DIR}/imgui.cpp
            ${imgui_SOURCE_DIR}/imgui_draw.cpp
            ${imgui_SOURCE_DIR}/imgui_tables.cpp
            ${imgui_SOURCE_DIR}/imgui_widgets.cpp
            ${imgui_SOURCE_DIR}/imgui_demo.cpp
            ${imgui_backends}
        )
        target_include_directories(imgui_fetched PUBLIC
            ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
        if(NOT WIN32)
            # The OpenGL 3 backend loads GL itself; it needs dlopen().
            target_link_libraries(imgui_fetched PUBLIC ${CMAKE_DL_LIBS})
        endif()
        add_library(imgui::imgui ALIAS imgui_fetched)
    endif()

    # cv::imwrite, for snapshots.
    find_package(OpenCV REQUIRED COMPONENTS core imgcodecs imgproc)

    add_library(app_ui STATIC
        src/app.cpp
        src/app.hpp
        src/platform.hpp
        src/theme.cpp
        src/theme.hpp
        src/widgets.cpp
        src/widgets.hpp
    )
    target_link_libraries(app_ui PUBLIC app_core imgui::imgui ${OpenCV_LIBS})
    # Inter and Anton (SIL Open Font License 1.1, licenses alongside).
    set(FORCE_APP_FONTS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts")
endif()

# --- The app (Windows) ------------------------------------------------------
if(WIN32)
    add_executable(force_app
        src/graphics.cpp
        src/graphics.hpp
        src/main.cpp
        src/preview_texture.cpp
        src/preview_texture.hpp
        src/win32_platform.cpp
        src/win32_platform.hpp
    )
    target_link_libraries(force_app PRIVATE
        app_ui
        screen_capture
        # Before the system libraries its backends use, for single-pass
        # linkers (MinGW).
        imgui::imgui
        # The ImGui backends' system libraries: vcpkg's imgui does not link them.
        d3d11
        d3dcompiler
        dxgi
        dwmapi
    )
    # Also set by force's and force-2's option targets; stated here so the
    # app does not depend on that.
    target_compile_definitions(force_app PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    copy_onnxruntime_dlls(force_app)
    # The app looks for its fonts in fonts\ next to force_app.exe.
    add_custom_command(TARGET force_app POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${FORCE_APP_FONTS_DIR}"
                $<TARGET_FILE_DIR:force_app>/fonts
        COMMENT "Copying the fonts next to force_app")
endif()

# --- ui_shot (Linux) --------------------------------------------------------
if(FORCE_APP_BUILD_UI_SHOT AND NOT WIN32)
    # libGL also provides the GLX functions.
    find_package(OpenGL REQUIRED)
    find_package(X11 REQUIRED)
    add_executable(ui_shot tools/ui_shot.cpp)
    target_link_libraries(ui_shot PRIVATE app_ui OpenGL::GL X11::X11)
    target_compile_definitions(ui_shot PRIVATE FORCE_APP_FONTS_DIR="${FORCE_APP_FONTS_DIR}")
endif()

# --- Tests ------------------------------------------------------------------
if(FORCE_APP_BUILD_TESTS)
    enable_testing()
    add_executable(app_core_test tests/app_core_test.cpp)
    target_link_libraries(app_core_test PRIVATE app_core)
    copy_onnxruntime_dlls(app_core_test)
    add_test(NAME app_core_test
             COMMAND app_core_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/data)
endif()

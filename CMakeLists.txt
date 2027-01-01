cmake_minimum_required(VERSION 3.20)
project(virt_viewer_qt LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if("${CMAKE_EXPORT_COMPILE_COMMANDS}" STREQUAL "")
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif()

find_package(Qt6 6.2 REQUIRED COMPONENTS Core Gui Widgets OpenGL OpenGLWidgets Network)
find_package(OpenGL REQUIRED COMPONENTS OpenGL EGL)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0 gio-unix-2.0)
pkg_check_modules(PIXMAN REQUIRED IMPORTED_TARGET pixman-1)

add_library(vqt_core STATIC
    host/src/vm/dbus_peer.cpp
    host/src/vm/qemu_protocol.cpp
    host/src/clipboard/wire.cpp
    host/src/input/ptp_model.cpp
    host/src/input/raw_ptp_model.cpp
    host/src/input/pointer_resampler.cpp
    host/src/input/ptp_wire.cpp
    host/src/input/keymap.cpp
    host/src/display/scanout.cpp
)

target_include_directories(vqt_core PUBLIC host/src)
target_link_libraries(vqt_core PRIVATE PkgConfig::GIO PkgConfig::PIXMAN)

add_library(vqt_presentation STATIC
    host/src/display/presentation_feedback.cpp
    host/src/input/pointer_confinement.cpp
    host/src/clipboard/qt_clipboard.cpp
    host/src/clipboard/wayland_clipboard.cpp
)
target_include_directories(vqt_presentation PUBLIC host/src)
target_link_libraries(vqt_presentation PRIVATE vqt_core Qt6::Gui)
option(VQT_WAYLAND_PRESENTATION "Use Wayland presentation timing when available" ON)
if(UNIX AND NOT APPLE)
    pkg_check_modules(WAYLAND QUIET IMPORTED_TARGET wayland-client)
    pkg_get_variable(PROTOCOLS_DIR wayland-protocols pkgdatadir)
    find_program(WAYLAND_SCANNER wayland-scanner)
    set(protocol "${PROTOCOLS_DIR}/stable/presentation-time/presentation-time.xml")
    get_target_property(gui_includes Qt6::Gui INTERFACE_INCLUDE_DIRECTORIES)
    find_path(VQT_QPA_INCLUDE qpa/qplatformnativeinterface.h
        HINTS ${gui_includes} "$ENV{HOME}/.local/include/qt6/QtGui" PATH_SUFFIXES "${Qt6Gui_VERSION}/QtGui")
    set(constraints "${PROTOCOLS_DIR}/unstable/pointer-constraints/pointer-constraints-unstable-v1.xml")
    set(data_control "${PROTOCOLS_DIR}/staging/ext-data-control/ext-data-control-v1.xml")
    if(WAYLAND_FOUND AND WAYLAND_SCANNER AND VQT_QPA_INCLUDE AND
       Qt6Gui_VERSION VERSION_GREATER_EQUAL 6.7 AND EXISTS "${constraints}")
        enable_language(C)
        add_custom_command(OUTPUT pointer-constraints-client.h pointer-constraints.c
            COMMAND ${WAYLAND_SCANNER} client-header ${constraints} pointer-constraints-client.h
            COMMAND ${WAYLAND_SCANNER} private-code ${constraints} pointer-constraints.c
            DEPENDS "${constraints}" VERBATIM)
        target_sources(vqt_presentation PRIVATE pointer-constraints-client.h pointer-constraints.c)
        target_include_directories(vqt_presentation PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ${VQT_QPA_INCLUDE})
        target_compile_definitions(vqt_presentation PRIVATE VQT_POINTER_CONSTRAINTS)
        target_link_libraries(vqt_presentation PRIVATE PkgConfig::WAYLAND)
    endif()
    if(WAYLAND_FOUND AND WAYLAND_SCANNER AND VQT_QPA_INCLUDE AND
       Qt6Gui_VERSION VERSION_GREATER_EQUAL 6.7 AND EXISTS "${data_control}")
        enable_language(C)
        add_custom_command(OUTPUT ext-data-control-client.h ext-data-control.c
            COMMAND ${WAYLAND_SCANNER} client-header ${data_control} ext-data-control-client.h
            COMMAND ${WAYLAND_SCANNER} private-code ${data_control} ext-data-control.c
            DEPENDS "${data_control}" VERBATIM)
        target_sources(vqt_presentation PRIVATE ext-data-control-client.h ext-data-control.c)
        target_include_directories(vqt_presentation PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ${VQT_QPA_INCLUDE})
        target_compile_definitions(vqt_presentation PRIVATE VQT_WAYLAND_DATA_CONTROL)
        target_link_libraries(vqt_presentation PRIVATE PkgConfig::WAYLAND)
        set(VQT_HAS_WAYLAND_DATA_CONTROL ON)
        message(STATUS "Wayland async data-control clipboard enabled")
    endif()
    if(VQT_WAYLAND_PRESENTATION AND WAYLAND_FOUND AND WAYLAND_SCANNER AND EXISTS "${protocol}" AND VQT_QPA_INCLUDE)
        enable_language(C)
        add_custom_command(OUTPUT presentation-time-client.h presentation-time.c
            COMMAND ${WAYLAND_SCANNER} client-header ${protocol} presentation-time-client.h
            COMMAND ${WAYLAND_SCANNER} private-code ${protocol} presentation-time.c
            DEPENDS "${protocol}" VERBATIM)
        target_sources(vqt_presentation PRIVATE presentation-time-client.h presentation-time.c)
        target_include_directories(vqt_presentation PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ${VQT_QPA_INCLUDE})
        target_compile_definitions(vqt_presentation PRIVATE VQT_WAYLAND_PRESENTATION)
        target_link_libraries(vqt_presentation PRIVATE PkgConfig::WAYLAND)
        message(STATUS "Wayland presentation feedback enabled")
    elseif(VQT_WAYLAND_PRESENTATION)
        message(STATUS "Wayland timing unavailable (requires Qt QPA headers, wayland-client, protocols and scanner)")
    endif()
endif()

add_library(vqt_host STATIC
    host/src/app/gpu.cpp
    host/src/app/launch_options.cpp
    host/src/app/viewer_instance.cpp
    host/src/vm/gpu_xml.cpp
    host/src/vm/libvirt_fd.cpp
    host/src/vm/venus.cpp
    host/src/vm/venus_renderer.cpp
    host/src/vm/qemu_dbus.cpp
    host/src/vm/qemu_dmabuf3.cpp
    host/src/vm/qemu_dbus_connection.cpp
    host/src/vm/qemu_dbus_input.cpp
    host/src/clipboard/bridge_client.cpp
    host/src/input/evdev_touchpad.cpp
    host/src/input/ptp_input.cpp
    host/src/display/display_widget.cpp
    host/src/display/display_render.cpp
    host/src/display/display_dmabuf.cpp
    host/src/display/display_input.cpp
    host/src/display/frame_log.cpp
    host/src/display/frame_overlay.cpp
    host/src/display/frame_presenter.cpp
    host/src/display/frame_fence.cpp
    host/src/display/dmabuf_snapshot.cpp
    host/src/display/fullscreen_texture_renderer.cpp
    host/src/app/main_window.cpp
)
target_compile_definitions(vqt_host PUBLIC QT_NO_KEYWORDS)
target_link_libraries(vqt_host PUBLIC
    vqt_core
    vqt_presentation
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::OpenGL
    Qt6::OpenGLWidgets
    Qt6::Network
    OpenGL::OpenGL
    OpenGL::EGL
    PkgConfig::GIO
    PkgConfig::PIXMAN
    ${CMAKE_DL_LIBS}
)

add_executable(virt-viewer-qt host/src/main.cpp host/src/app/viewer_session.cpp)
target_link_libraries(virt-viewer-qt PRIVATE vqt_host)

foreach(target IN ITEMS vqt_core vqt_host virt-viewer-qt)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()
set(VQT_PRESENTATION_CXX_SOURCES
    host/src/display/presentation_feedback.cpp
    host/src/input/pointer_confinement.cpp
    host/src/clipboard/qt_clipboard.cpp
    host/src/clipboard/wayland_clipboard.cpp
)
if(MSVC)
    set_source_files_properties(${VQT_PRESENTATION_CXX_SOURCES} PROPERTIES COMPILE_OPTIONS /W4)
else()
    set_source_files_properties(${VQT_PRESENTATION_CXX_SOURCES}
        PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic")
endif()

include(cmake/Install.cmake)

option(VQT_NVIDIA_VENUS "Build a private Venus renderer with native NVIDIA fence waits" OFF)
if(VQT_NVIDIA_VENUS)
    include(cmake/NvidiaVenus.cmake)
endif()

include(CTest)
if(BUILD_TESTING)
    include(cmake/Tests.cmake)
endif()

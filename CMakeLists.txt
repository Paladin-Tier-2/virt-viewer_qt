cmake_minimum_required(VERSION 3.20)
project(virt_viewer_qt LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 6.2 REQUIRED COMPONENTS Core Gui Widgets OpenGL OpenGLWidgets Network)
find_package(OpenGL REQUIRED COMPONENTS OpenGL EGL)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0 gio-unix-2.0)
pkg_check_modules(PIXMAN REQUIRED IMPORTED_TARGET pixman-1)

add_library(vqt_core STATIC
    host/src/dbus_peer.cpp
    host/src/qemu_protocol.cpp
    host/src/wire.cpp
    host/src/ptp_model.cpp
    host/src/ptp_wire.cpp
    host/src/keymap.cpp
    host/src/scanout.cpp
)

target_include_directories(vqt_core PUBLIC host/src)
target_link_libraries(vqt_core PRIVATE PkgConfig::GIO PkgConfig::PIXMAN)

add_executable(virt-viewer-qt
    host/src/main.cpp
    host/src/viewer_session.cpp
    host/src/launch_options.cpp
    host/src/viewer_instance.cpp
    host/src/libvirt_fd.cpp
    host/src/qemu_dbus.cpp
    host/src/qemu_dbus_connection.cpp
    host/src/qemu_dbus_input.cpp
    host/src/bridge_client.cpp
    host/src/ptp_input.cpp
    host/src/display_widget.cpp
    host/src/display_render.cpp
    host/src/display_input.cpp
    host/src/frame_fence.cpp
    host/src/dmabuf_snapshot.cpp
    host/src/fullscreen_texture_renderer.cpp
    host/src/main_window.cpp
)
target_compile_definitions(virt-viewer-qt PRIVATE QT_NO_KEYWORDS)
target_link_libraries(virt-viewer-qt PRIVATE
    vqt_core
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

foreach(target IN ITEMS vqt_core virt-viewer-qt)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

include(cmake/Install.cmake)

include(CTest)
if(BUILD_TESTING)
    include(cmake/Tests.cmake)
endif()

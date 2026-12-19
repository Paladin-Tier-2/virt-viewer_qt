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

add_library(vqt_presentation STATIC host/src/presentation_feedback.cpp)
target_include_directories(vqt_presentation PUBLIC host/src)
target_link_libraries(vqt_presentation PRIVATE Qt6::Gui)
option(VQT_WAYLAND_PRESENTATION "Use Wayland presentation timing when available" ON)
if(VQT_WAYLAND_PRESENTATION)
    pkg_check_modules(WAYLAND QUIET IMPORTED_TARGET wayland-client)
    pkg_get_variable(PROTOCOLS_DIR wayland-protocols pkgdatadir)
    find_program(WAYLAND_SCANNER wayland-scanner)
    set(protocol "${PROTOCOLS_DIR}/stable/presentation-time/presentation-time.xml")
    get_target_property(gui_includes Qt6::Gui INTERFACE_INCLUDE_DIRECTORIES)
    find_path(VQT_QPA_INCLUDE qpa/qplatformnativeinterface.h
        HINTS ${gui_includes} PATH_SUFFIXES "${Qt6Gui_VERSION}/QtGui")
    if(WAYLAND_FOUND AND WAYLAND_SCANNER AND EXISTS "${protocol}" AND VQT_QPA_INCLUDE)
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
    else()
        message(STATUS "Wayland timing unavailable (requires Qt QPA headers, wayland-client, protocols and scanner)")
    endif()
endif()

add_library(vqt_host STATIC
    host/src/launch_options.cpp
    host/src/viewer_instance.cpp
    host/src/libvirt_fd.cpp
    host/src/qemu_dbus.cpp
    host/src/bridge_client.cpp
    host/src/ptp_input.cpp
    host/src/display_widget.cpp
    host/src/frame_presenter.cpp
    host/src/frame_fence.cpp
    host/src/dmabuf_snapshot.cpp
    host/src/fullscreen_texture_renderer.cpp
    host/src/main_window.cpp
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

add_executable(virt-viewer-qt host/src/main.cpp)
target_link_libraries(virt-viewer-qt PRIVATE vqt_host)

foreach(target IN ITEMS vqt_core vqt_host virt-viewer-qt)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

include(GNUInstallDirs)
install(TARGETS virt-viewer-qt RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")

# Resolve the final prefix at install time, including cmake --install --prefix.
# Launchers started by Plasma may have a different PATH from the user's shell.
install(CODE "
    get_filename_component(viewer_bindir \"${CMAKE_INSTALL_BINDIR}\"
        ABSOLUTE BASE_DIR \"\${CMAKE_INSTALL_PREFIX}\")
    string(REPLACE \"%\" \"%%\" viewer_bindir \"\${viewer_bindir}\")
    configure_file(\"${CMAKE_CURRENT_SOURCE_DIR}/config/virt-viewer-qt.desktop.in\"
                   \"${CMAKE_CURRENT_BINARY_DIR}/virt-viewer-qt.desktop\" @ONLY)
")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/virt-viewer-qt.desktop"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
install(FILES config/viewer.ini config/touchpad.ini
        DESTINATION "${CMAKE_INSTALL_DATADIR}/virt-viewer-qt/examples")

include(CTest)

if(BUILD_TESTING)
    find_package(Python3 3.10 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME scroll_trace COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/host/tests/test_scroll_trace.py)
    endif()

    pkg_check_modules(GBM QUIET IMPORTED_TARGET gbm)
    if(GBM_FOUND)
        add_executable(scroll_probe EXCLUDE_FROM_ALL host/tests/scroll_probe.cpp)
        target_link_libraries(scroll_probe PRIVATE vqt_host PkgConfig::GBM)
    endif()
    add_executable(test_frame_clock host/tests/test_frame_clock.cpp)
    target_include_directories(test_frame_clock PRIVATE host/src)
    add_test(NAME frame_clock COMMAND test_frame_clock)

    add_executable(test_launch_options host/tests/test_launch_options.cpp host/src/launch_options.cpp)
    target_include_directories(test_launch_options PRIVATE host/src)
    target_link_libraries(test_launch_options PRIVATE Qt6::Core)
    add_test(NAME launch_options COMMAND test_launch_options)

    add_library(mock_libvirt SHARED host/tests/mock_libvirt.cpp)
    set_target_properties(mock_libvirt PROPERTIES OUTPUT_NAME virt SOVERSION 0
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixtures")
    add_executable(test_libvirt_fd host/tests/test_libvirt_fd.cpp host/src/libvirt_fd.cpp)
    target_include_directories(test_libvirt_fd PRIVATE host/src)
    target_link_libraries(test_libvirt_fd PRIVATE mock_libvirt ${CMAKE_DL_LIBS})
    add_test(NAME libvirt_fd COMMAND test_libvirt_fd)
    set_tests_properties(libvirt_fd PROPERTIES TIMEOUT 10)

    add_executable(test_viewer_instance host/tests/test_viewer_instance.cpp host/src/viewer_instance.cpp)
    target_include_directories(test_viewer_instance PRIVATE host/src)
    target_link_libraries(test_viewer_instance PRIVATE Qt6::Network)
    add_dependencies(test_viewer_instance virt-viewer-qt mock_libvirt)
    add_test(NAME viewer_instance COMMAND test_viewer_instance
        $<TARGET_FILE:virt-viewer-qt> $<TARGET_FILE_DIR:mock_libvirt>)
    set_tests_properties(viewer_instance PROPERTIES TIMEOUT 30)

    foreach(test_name IN ITEMS wire keymap scanout dbus_peer qemu_protocol ptp_wire ptp_model mouse_wheel)
        add_executable(test_${test_name} host/tests/test_${test_name}.cpp)
        target_link_libraries(test_${test_name} PRIVATE vqt_core)
        if(test_name STREQUAL "scanout")
            target_link_libraries(test_${test_name} PRIVATE PkgConfig::PIXMAN)
        elseif(test_name STREQUAL "dbus_peer")
            target_link_libraries(test_${test_name} PRIVATE PkgConfig::GIO)
        endif()
        if(MSVC)
            target_compile_options(test_${test_name} PRIVATE /W4)
        else()
            target_compile_options(test_${test_name} PRIVATE -Wall -Wextra -Wpedantic)
        endif()
        add_test(NAME ${test_name} COMMAND test_${test_name})
    endforeach()
    set_tests_properties(dbus_peer PROPERTIES TIMEOUT 10)

    add_executable(test_qemu_dbus_lifecycle
        host/tests/test_qemu_dbus_lifecycle.cpp host/src/qemu_dbus.cpp)
    target_link_libraries(test_qemu_dbus_lifecycle PRIVATE vqt_core PkgConfig::GIO)
    add_test(NAME qemu_dbus_lifecycle COMMAND test_qemu_dbus_lifecycle)
    set_tests_properties(qemu_dbus_lifecycle PROPERTIES TIMEOUT 15)

    add_executable(test_dmabuf_snapshot
        host/tests/test_dmabuf_snapshot.cpp
        host/src/frame_fence.cpp
        host/src/dmabuf_snapshot.cpp
    )
    target_include_directories(test_dmabuf_snapshot PRIVATE host/src)
    target_link_libraries(test_dmabuf_snapshot PRIVATE Qt6::Gui Qt6::OpenGL OpenGL::EGL)
    add_test(NAME dmabuf_snapshot COMMAND test_dmabuf_snapshot)
    set_tests_properties(dmabuf_snapshot PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 20)

    add_executable(test_wheel_route host/tests/test_wheel_route.cpp)
    target_include_directories(test_wheel_route PRIVATE host/src)
    target_link_libraries(test_wheel_route PRIVATE Qt6::Gui)
    add_test(NAME wheel_route COMMAND test_wheel_route)

    add_executable(wheel_probe EXCLUDE_FROM_ALL tools/wheel/probe.cpp)
    target_link_libraries(wheel_probe PRIVATE vqt_host)
endif()

find_package(Python3 3.10 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME scroll_trace COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/host/tests/test_scroll_trace.py)
endif()

pkg_check_modules(GBM QUIET IMPORTED_TARGET gbm)
if(GBM_FOUND)
    add_executable(scroll_probe EXCLUDE_FROM_ALL host/tests/scroll_probe.cpp)
    target_link_libraries(scroll_probe PRIVATE vqt_host PkgConfig::GBM)
    add_executable(test_display_flips host/tests/test_display_flips.cpp)
    target_link_libraries(test_display_flips PRIVATE vqt_host PkgConfig::GBM)
    add_test(NAME display_flips COMMAND test_display_flips)
    set_tests_properties(display_flips PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 20)
endif()
add_executable(test_frame_clock host/tests/test_frame_clock.cpp)
target_include_directories(test_frame_clock PRIVATE host/src)
add_test(NAME frame_clock COMMAND test_frame_clock)

add_executable(test_frame_history host/tests/test_frame_history.cpp)
target_include_directories(test_frame_history PRIVATE host/src)
add_test(NAME frame_history COMMAND test_frame_history)

add_executable(test_launch_options host/tests/test_launch_options.cpp host/src/app/launch_options.cpp)
target_include_directories(test_launch_options PRIVATE host/src)
target_link_libraries(test_launch_options PRIVATE Qt6::Core)
add_test(NAME launch_options COMMAND test_launch_options)

foreach(test_name IN ITEMS gpu gpu_xml)
    add_executable(test_${test_name} host/tests/test_${test_name}.cpp)
    target_link_libraries(test_${test_name} PRIVATE vqt_host)
    add_test(NAME ${test_name} COMMAND test_${test_name})
endforeach()
if(VQT_NVIDIA_VENUS)
    add_dependencies(test_gpu nvidia_venus)
    target_compile_definitions(test_gpu PRIVATE VQT_TEST_VENUS_SERVER="${venus_server}")
endif()

add_library(mock_libvirt SHARED host/tests/mock_libvirt.cpp)
set_target_properties(mock_libvirt PROPERTIES OUTPUT_NAME virt SOVERSION 0
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixtures")
# Resolve the QMP entry point against the same mock domain as libvirt.
add_custom_command(TARGET mock_libvirt POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E create_symlink "$<TARGET_FILE_NAME:mock_libvirt>"
            "$<TARGET_FILE_DIR:mock_libvirt>/libvirt-qemu.so.0")
add_executable(test_libvirt_fd host/tests/test_libvirt_fd.cpp)
target_link_libraries(test_libvirt_fd PRIVATE mock_libvirt vqt_host)
add_test(NAME libvirt_fd COMMAND test_libvirt_fd)
set_tests_properties(libvirt_fd PROPERTIES TIMEOUT 10)

add_executable(test_viewer_instance host/tests/test_viewer_instance.cpp host/src/app/viewer_instance.cpp)
target_include_directories(test_viewer_instance PRIVATE host/src)
target_link_libraries(test_viewer_instance PRIVATE Qt6::Network)
add_dependencies(test_viewer_instance virt-viewer-qt mock_libvirt)
add_test(NAME viewer_instance COMMAND test_viewer_instance
    $<TARGET_FILE:virt-viewer-qt> $<TARGET_FILE_DIR:mock_libvirt>)
set_tests_properties(viewer_instance PROPERTIES TIMEOUT 30)

foreach(test_name IN ITEMS wire keymap scanout dbus_peer qemu_protocol ptp_wire ptp_model raw_ptp_model pointer_resampler mouse_wheel)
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
    host/tests/test_qemu_dbus_lifecycle.cpp
    host/src/vm/qemu_dbus.cpp host/src/vm/qemu_dmabuf3.cpp
    host/src/vm/qemu_dbus_connection.cpp host/src/vm/qemu_dbus_input.cpp)
target_link_libraries(test_qemu_dbus_lifecycle PRIVATE vqt_core PkgConfig::GIO)
add_test(NAME qemu_dbus_lifecycle COMMAND test_qemu_dbus_lifecycle)
set_tests_properties(qemu_dbus_lifecycle PROPERTIES TIMEOUT 15)

add_executable(test_dmabuf_snapshot
    host/tests/test_dmabuf_snapshot.cpp
    host/src/display/frame_fence.cpp
    host/src/display/dmabuf_snapshot.cpp
)
target_include_directories(test_dmabuf_snapshot PRIVATE host/src)
target_link_libraries(test_dmabuf_snapshot PRIVATE Qt6::Gui Qt6::OpenGL OpenGL::EGL)
add_test(NAME dmabuf_snapshot COMMAND test_dmabuf_snapshot)
set_tests_properties(dmabuf_snapshot PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 20)

add_executable(test_wheel_route host/tests/test_wheel_route.cpp)
target_include_directories(test_wheel_route PRIVATE host/src)
target_link_libraries(test_wheel_route PRIVATE Qt6::Gui)
add_test(NAME wheel_route COMMAND test_wheel_route)

add_executable(test_display_input host/tests/test_display_input.cpp)
target_link_libraries(test_display_input PRIVATE vqt_host)
add_test(NAME display_input COMMAND test_display_input)
set_tests_properties(display_input PROPERTIES TIMEOUT 15)

add_executable(test_bridge_client host/tests/test_bridge_client.cpp)
target_link_libraries(test_bridge_client PRIVATE vqt_host)
add_test(NAME bridge_client COMMAND test_bridge_client)
set_tests_properties(bridge_client PROPERTIES TIMEOUT 15)

if(VQT_HAS_WAYLAND_DATA_CONTROL)
    add_executable(test_wayland_clipboard
        host/tests/test_wayland_clipboard.cpp
        ${CMAKE_CURRENT_BINARY_DIR}/ext-data-control-client.h
    )
    add_dependencies(test_wayland_clipboard vqt_presentation)
    target_include_directories(test_wayland_clipboard PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
    target_link_libraries(test_wayland_clipboard PRIVATE vqt_host PkgConfig::WAYLAND)
    if(MSVC)
        target_compile_options(test_wayland_clipboard PRIVATE /W4)
    else()
        target_compile_options(test_wayland_clipboard PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME wayland_clipboard COMMAND test_wayland_clipboard)
    set_tests_properties(wayland_clipboard PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 20)
endif()

add_executable(wheel_probe EXCLUDE_FROM_ALL tools/wheel/probe.cpp)
target_link_libraries(wheel_probe PRIVATE vqt_host)

include(ExternalProject)
find_program(MESON_EXECUTABLE meson REQUIRED)
find_program(NINJA_EXECUTABLE ninja REQUIRED)
find_program(PATCH_EXECUTABLE patch REQUIRED)

if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

# Only the standalone renderer needs the change. QEMU keeps its system libvirglrenderer.
set(venus_build "${CMAKE_CURRENT_BINARY_DIR}/nvidia-venus")
set(venus_server "${venus_build}/server/virgl_render_server")
set(venus_patch "${CMAKE_CURRENT_LIST_DIR}/venus-private-fences.patch")
ExternalProject_Add(nvidia_venus
    URL https://gitlab.freedesktop.org/virgl/virglrenderer/-/archive/1.3.0/virglrenderer-1.3.0.tar.gz
    URL_HASH SHA256=065bc56e89e6f631f96101cd62eba0748e48eb888b434edc86e89d05395e76f3
    TLS_VERIFY TRUE
    PATCH_COMMAND "${PATCH_EXECUTABLE}" --batch --forward -p1 -i "${venus_patch}"
    BINARY_DIR "${venus_build}"
    CONFIGURE_COMMAND "${MESON_EXECUTABLE}" setup --reconfigure <BINARY_DIR> <SOURCE_DIR>
        --buildtype=release --wrap-mode=nodownload -Ddefault_library=static -Dvenus=true -Dplatforms=egl
    BUILD_COMMAND "${NINJA_EXECUTABLE}" -C <BINARY_DIR> server/virgl_render_server
    BUILD_BYPRODUCTS "${venus_server}"
    INSTALL_COMMAND "")

# Re-extract the verified archive before applying a changed patch.
ExternalProject_Add_Step(nvidia_venus patch_input INDEPENDENT TRUE
    DEPENDEES mkdir DEPENDERS download DEPENDS "${venus_patch}")
add_dependencies(virt-viewer-qt nvidia_venus)
install(PROGRAMS "${venus_server}" DESTINATION "${CMAKE_INSTALL_LIBEXECDIR}/virt-viewer-qt")
ExternalProject_Get_Property(nvidia_venus SOURCE_DIR)
install(FILES "${SOURCE_DIR}/COPYING" DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/virt-viewer-qt"
        RENAME virglrenderer-COPYING)
file(RELATIVE_PATH venus_relative "${CMAKE_INSTALL_FULL_BINDIR}"
     "${CMAKE_INSTALL_FULL_LIBEXECDIR}/virt-viewer-qt/virgl_render_server")
file(RELATIVE_PATH venus_build_relative "${CMAKE_CURRENT_BINARY_DIR}" "${venus_server}")
set_property(SOURCE host/src/vm/venus_renderer.cpp APPEND PROPERTY COMPILE_DEFINITIONS
    VQT_VENUS_BUILD_SERVER="${venus_build_relative}"
    VQT_VENUS_INSTALLED_SERVER="${venus_relative}")

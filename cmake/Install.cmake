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

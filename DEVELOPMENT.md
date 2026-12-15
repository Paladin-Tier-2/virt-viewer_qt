# Zed C++ setup

The project uses clangd for C++ diagnostics. Generate the compilation database
from the repository root with the existing Ninja build directory:

```sh
cmake -S . -B build -G Ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
```

The root `.clangd` file points clangd to `build/compile_commands.json`. The
database contains generated build data and is covered by `.gitignore`; do not
commit it.

Check Qt-dependent translation units with:

```sh
clangd --check=host/src/main.cpp
clangd --check=host/src/display_widget.cpp
```

With clangd 23.1.5, the display-widget check can exit nonzero after reporting
`tweak: ExtractFunction` failures while probing refactoring actions. These are
check-mode code-action failures; the check reported no C++ diagnostics, and the
normal CMake build remains the compilation check.

In Zed, open the Command Palette with `Ctrl+Shift+P`, run **Restart Language
Server**, and select the C++ language server if prompted. This reloads the
compilation database without suppressing diagnostics.

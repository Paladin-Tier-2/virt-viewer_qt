# `virt-viewer-qt`: Native Qt6 / Wayland Viewer for QEMU (`-display dbus`) + Windows 10 Touchpad & Clipboard Bridge

> **Audience:** This document is a complete, self-contained engineering specification and step-by-step build plan for implementing a native Qt6 Wayland viewer (`virt-viewer-qt`) replacing GTK3 `virt-viewer` / SPICE for the `win10` KVM/QEMU virtual machine on Fedora 45 KDE Plasma. Follow the milestones in strict order and pass every verification gate before moving to the next milestone.

---

## 1. Problem Statement & Objectives

The existing `virt-viewer` / `spice-gtk` stack has two hard architectural limitations on Fedora KDE Plasma Wayland:

1. **GTK3 lacks `wp_fractional_scale_v1`:** On the laptop `eDP-1` display (`2560×1440` @ `1.25×` KDE scale), GTK3 rounds `1.25×` up to integer `2×`, forcing Windows 10 to render `4030×2164` instead of native `~2519×1352` physical pixels (wasting 2.5× GPU fillrate and breaking Windows UI scaling between `eDP-1` and `1.0×` 1080p monitors).
2. **SPICE lacks multi-touch / pinch gesture forwarding:** Windows 10 OneNote cannot receive native 2-finger pinch-to-zoom or smooth 2D diagonal canvas panning over SPICE.

### Goals
- **Native Qt6 Wayland client** with full `wp_fractional_scale_v1` support: exact `1:1` physical pixels on `eDP-1` (`2560×1440` @ `1.25×`) and external `1920×1080` @ `1.0×` monitors, zero oversampling, zero blur.
- **Native KDE/Klassy integration:** Server-side Klassy active-window outline (`HideTitleBar=1`), clean `F11` fullscreen, demand-driven rendering (zero idle GPU burn on 240 Hz `eDP-1` — repaint ONLY on QEMU `UpdateDMABUF`/`Update`/`Scanout*` notifications, never a continuous timer/rAF loop!).
- **Zero-copy OpenGL DMA-BUF display via QEMU `-display dbus`:** Uses the existing AMD iGPU `virtio-vga-gl` render node (`/dev/dri/by-path/pci-0000:07:00.0-render`), keeping the NVIDIA dGPU 100% free on Fedora (for Voxtype voice dictation).
- **Direct dynamic resolution resize:** Calls `org.qemu.Display1.Console.SetUIInfo()` with exact physical pixel dimensions (`round(logicalWidth * devicePixelRatioF())`, `round(logicalHeight * devicePixelRatioF())`), driving `virtio-vga-gl` EDID → Windows `vgpusrv` + `viogpuap` directly with **no SPICE agent required**.
- **Native Mode 1 Trackpad Pinch-to-Zoom + 2D Diagonal Pan in OneNote:** Captures Qt6 Wayland `QNativeGestureEvent` (`ZoomNativeGesture`) and touchpad 2-finger smooth `QWheelEvent` (`QInputDevice::DeviceType::TouchPad`), streams fixed binary frames over a `virtio-serial` channel (`org.local.touchpad.0`, host TCP `127.0.0.1:47291`) to a silent Windows 10 user-mode C# helper using `InitializeTouchInjection` / `InjectTouchInput` (`TOUCH_FEEDBACK_NONE`) anchored at `GetCursorPos()`. External USB mouse wheel (`DeviceType::Mouse`) still sends normal QEMU mouse wheel events.
- **Bidirectional text/image clipboard sync:** Carried cleanly over a second lightweight message type on the same `virtio-serial` bridge (or QEMU D-Bus clipboard), so removing SPICE loses zero functionality.
- **Reversible VM XML profiles:** Keep a working SPICE fallback profile alongside the new D-Bus display profile in `xml/`, with a single toggle script.

---

## 2. Verified Host & Guest Environment

Every item below was inspected directly on this machine (do not re-discover or assume differently):

| Component | Verified Value |
|---|---|
| OS / Desktop | Fedora 45, KDE Plasma `6.8.3`, KWin `6.8.3` (Wayland), Klassy `6.7.3`, Krohnkite tiling |
| Displays | `eDP-1`: `2560×1440@240Hz` (`Scale: 1.25`), `DP-2`: `1920×1080@60Hz` (`Scale: 1`), `HDMI-A-1`: `1920×1080@60Hz` (`Scale: 1`) |
| GPU Render Node (VM) | `/dev/dri/by-path/pci-0000:07:00.0-render` (AMD iGPU; do NOT touch NVIDIA dGPU) |
| QEMU / Libvirt | QEMU `11.1.3`, Libvirt `12.6.0` (`qemu:///system`, user `eko` is in `libvirt` and `input` groups) |
| Installed Host Dev Tools | `g++`, `cmake`, `ninja`, `Qt6Core`, `Qt6Gui`, `Qt6Widgets`, `Qt6OpenGL`, `Qt6OpenGLWidgets`, `Qt6DBus`, `Qt6Network`, `Qt6Test`, `egl`, `opengl`, `libdrm`, `xkbcommon`, `glib-2.0`, `gio-2.0`, `gio-unix-2.0` |
| Libvirt Runtime Library | `/usr/lib64/libvirt.so.0` (exports `virConnectOpen`, `virDomainLookupByName`, `virDomainOpenGraphicsFD`; `libvirt-devel` header not installed, so either load via `dlopen` or ask user to install `libvirt-devel`) |
| **Missing Host Package (1)** | `qemu-ui-dbus` — **NOT installed yet.** The user must manually run `sudo dnf install qemu-ui-dbus` (NEVER run `sudo` from an agent). |
| Guest OS (`win10`) | Windows 10 x64, UEFI + Secure Boot, 2 vCPU, 4 GiB 2 MB `<hugepages/>`, VirtioFS `PORTAL` (`Z:`), `virtio-win 0.1.302` (`viogpudo`, `vgpusrv`, `viogpuap.exe`, `vioserial`, `VirtioFsSvc`, `qemu-ga`) |
| Guest Compiler | `C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe` (verified present; compiles standalone `/target:winexe` with zero console window) |
| Existing Backups | `/home/eko/win10-backup-20261214.xml`, `/home/eko/win10-xml-profiles/` |

---

## 3. Architecture & Critical Design Decisions

```mermaid
flowchart TB
    subgraph Host["Fedora 45 Host (Qt6 Wayland Process: virt-viewer-qt)"]
        UI["MainWindow + DisplayWidget\n(QOpenGLWidget, wp_fractional_scale_v1)"]
        IN["InputMapper (pure)\nQKeyEvent->QNumber, Mouse, Wheel"]
        GM["GestureMachine (pure)\nPinch + Touchpad 2F Pan -> WireFrame"]
        DB["QemuDbusClient\n(GDBus P2P on Qt6's GLib main loop)"]
        BR["BridgeClient\n(QTcpSocket -> 127.0.0.1:47291)"]
        LV["LibvirtOpener\n(dlopen libvirt.so.0 -> virDomainOpenGraphicsFD)"]

        UI --> IN --> DB
        UI --> GM --> BR
        UI <-->|"QClipboard"| BR
        LV -->|"connected Unix FD"| DB
        DB -->|"DMA-BUF FD / Scanout / Cursor"| UI
    end

    subgraph QEMU["QEMU 11.1.3 (win10, qemu:///system)"]
        QG["-display dbus,p2p=yes,gl=on"]
        VS["virtio-serial\norg.local.touchpad.0\n(TCP bind 127.0.0.1:47291)"]
    end

    subgraph Guest["Windows 10 Guest (Session 1, silent winexe)"]
        WA["win10-bridge-agent.exe\n(\\\\.\\Global\\org.local.touchpad.0)"]
        TM["TouchModel (pure)\n2-contact geometry + clamping"]
        TI["Win32 InjectTouchInput\n(TOUCH_FEEDBACK_NONE)"]
        CB["Win32 Clipboard Sync"]
        VG["viogpudo + vgpusrv + viogpuap"]

        VS --> WA
        WA --> TM --> TI
        WA <--> CB
        QG -->|"VIRTIO_GPU_EVENT_DISPLAY"| VG
    end

    DB <-->|"P2P D-Bus over Unix socketpair\n+ SCM_RIGHTS DMA-BUF FD"| QG
    BR <-->|"Framed binary packets"| VS
```

### Critical Technical Invariants (Read Before Coding!)

1. **Use `GDBus` (`gio-2.0` / `gio-unix-2.0`), NOT `QDBusConnection`, for QEMU P2P D-Bus:**
   - `QDBusConnection::connectToPeer()` only accepts a string address and **cannot** wrap a pre-connected Unix socket FD returned by `virDomainOpenGraphicsFD()`, nor an anonymous `socketpair(AF_UNIX, SOCK_STREAM, 0, sv)` required by `Console.RegisterListener(h)`.
   - On Linux/Fedora, Qt6's `QApplication` runs directly on `QEventDispatcherGlib` (`GMainContext`), so `GDBusConnection` callbacks fire seamlessly on the Qt6 main thread with **zero background threads** and **zero manual loop pumping**.
   - Wrap the FD with `g_socket_new_from_fd()` → `g_socket_connection_factory_create_connection()` → `g_dbus_connection_new_sync(..., G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT, ...)`.
   - For the listener socketpair (`socketpair(AF_UNIX, SOCK_STREAM, 0, sv)`): pass `sv[1]` as a `GUnixFDList` handle (`h`) to `org.qemu.Display1.Console.RegisterListener`, and wrap `sv[0]` in a server-authenticated `GDBusConnection` (`G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_SERVER | G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_ALLOW_ANONYMOUS`) exporting `/org/qemu/Display1/Listener`.

2. **Demand-Driven Rendering Only (240 Hz Thermal Invariant):**
   - **NEVER** create a `QTimer` or unconditional `update()` loop inside `paintGL()`.
   - Call `QOpenGLWidget::update()` **strictly** when QEMU invokes `ScanoutDMABUF`, `UpdateDMABUF`, `Scanout`, `Update`, or `Disable`, or when the widget resizes. Idle GPU/CPU usage must be `0.0%`.

3. **Zero-Copy DMA-BUF Import in `QOpenGLWidget`:**
   - Import the DMA-BUF FD using EGL: `eglCreateImageKHR(eglDisplay, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attrs)` with `EGL_WIDTH`, `EGL_HEIGHT`, `EGL_LINUX_DRM_FOURCC_EXT`, `EGL_DMA_BUF_PLANE0_FD_EXT`, `EGL_DMA_BUF_PLANE0_OFFSET_EXT`, `EGL_DMA_BUF_PLANE0_PITCH_EXT`, and if `modifier != DRM_FORMAT_MOD_INVALID` (`0x00ffffffffffffffULL`), also `EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT` and `EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT`.
   - Bind to a GL texture via `glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, eglImage)` and draw a fullscreen textured quad (honoring `y0_top` by flipping texture V coordinates when `y0_top == false`).
   - Close the received DMA-BUF FD immediately after `eglCreateImageKHR` succeeds, and destroy the previous `EGLImageKHR` before replacing it (preventing FD/VRAM leaks across resizes!).
   - Also implement the software fallback (`Scanout` + `Update` with `pixman_format` → `glTexImage2D` / `glTexSubImage2D`) so UEFI boot splash / early boot (before `virtio-vga-gl` enables DMA-BUF) renders cleanly!

4. **Exact Physical Pixel Sizing (`SetUIInfo`):**
   - Compute physical dimensions as:
     ```cpp
     uint32_t physW = static_cast<uint32_t>(std::lround(width() * devicePixelRatioF()));
     uint32_t physH = static_cast<uint32_t>(std::lround(height() * devicePixelRatioF()));
     ```
   - Debounce `SetUIInfo` calls by **120 ms** (`QTimer::singleShot`) on resize events so Krohnkite tiling animations do not flood Windows with rapid mode switches.
   - Guard against zero sizes (`physW < 64 || physH < 64`) and skip redundant calls when `(physW, physH)` equals the last accepted size.
   - Map mouse coordinates cleanly: `guestX = std::clamp(std::lround(localX * guestW / widgetW), 0L, guestW - 1)`.

5. **Clean Code & Module Design (Metis Discipline):**
   - **Plain data + pure functions inside, thin I/O at the edges.** Keep keyboard translation, gesture state machine, wire codec, and Windows touch-contact geometry in pure modules with zero Qt/GLib/Win32 I/O dependencies, and unit-test them directly.
   - **Tagged unions (`std::variant`) for mutually exclusive states** (e.g., `GestureState = Idle | Panning | Pinching`, `ScanoutBacking = None | Software | DmaBuf`).
   - **Parse once at every trust boundary:** Reject malformed wire frames (bad magic, unknown version, NaN/Inf floats, invalid phase, oversized clipboard payloads) before touching state.
   - **Zero tutorial comments:** Only write a 1-line comment for genuinely non-obvious invariants (e.g., `y0_top` flip, EGL modifier sentinel, scancode encoding).

---

## 4. Verified Protocol Specifications

### 4.1 QEMU `org.qemu.Display1` D-Bus Reference (QEMU 11.1)

Object paths & interfaces on the main P2P connection (from `virDomainOpenGraphicsFD`):

| Object Path | Interface | Methods / Properties (Exact D-Bus Signatures) |
|---|---|---|
| `/org/qemu/Display1/VM` | `org.qemu.Display1.VM` | Property `ConsoleIDs` (`au`), Property `Name` (`s`) |
| `/org/qemu/Display1/Console_0` | `org.qemu.Display1.Console` | `RegisterListener(h listener)` → `()`<br>`SetUIInfo(q width_mm, q height_mm, i xoff, i yoff, u width, u height)` → `()`<br>Properties: `Width` (`u`), `Height` (`u`), `Type` (`s`, `"Graphic"`), `Interfaces` (`as`) |
| `/org/qemu/Display1/Console_0` | `org.qemu.Display1.Keyboard` | `Press(u keycode)` → `()` (QEMU QNumber / AT Set 1 scancode)<br>`Release(u keycode)` → `()`<br>Property `Modifiers` (`u`) |
| `/org/qemu/Display1/Console_0` | `org.qemu.Display1.Mouse` | `Press(u button)` → `()` (`0=Left, 1=Middle, 2=Right, 3=WheelUp, 4=WheelDown, 5=Side, 6=Extra, 7=WheelLeft, 8=WheelRight`)<br>`Release(u button)` → `()`<br>`SetAbsPosition(u x, u y)` → `()`<br>`RelMotion(i dx, i dy)` → `()`<br>Property `IsAbsolute` (`b`) |

> **Important QEMU 11.x check:** Before coding `RegisterListener` and `ScanoutDMABUF`, once `qemu-ui-dbus` is installed, run `gdbus introspect` on a running test VM (or inspect `/usr/share/qemu/dbus-display1.xml` if shipped, or `strings /usr/lib64/qemu/ui-dbus.so`) to confirm whether `RegisterListener` takes `(h)` and whether `ScanoutDMABUF2` is advertised. Never guess a signature if QEMU's live introspection is available.

Client-exported listener on the second P2P socketpair connection at `/org/qemu/Display1/Listener`, interface `org.qemu.Display1.Listener`:
- `Scanout(u width, u height, u stride, u pixman_format, ay data)` → `()`
- `Update(i x, i y, i width, i height, u stride, u pixman_format, ay data)` → `()`
- `ScanoutDMABUF(h dmabuf, u width, u height, u stride, u fourcc, t modifier, b y0_top)` → `()`
- `UpdateDMABUF(i x, i y, i width, i height)` → `()`
- `Disable()` → `()`
- `MouseSet(i x, i y, i on)` → `()`
- `CursorDefine(i width, i height, i hot_x, i hot_y, ay data)` → `()` (ARGB 32-bit cursor image)

> **Keycode note (`Press(u)` / `Release(u)`):** QEMU's `org.qemu.Display1.Keyboard` expects **QEMU QNumber values: AT Set 1 scancodes, not QAPI QKeyCode enum ordinals**. For an `0xe0`-prefixed extended scancode, encode `0x80 | code` (for example, Up `E0 48` becomes `0xc8`). On Linux Wayland, `QKeyEvent::nativeScanCode()` returns `evdev_code + 8` (XKB offset of 8). Subtract 8 to obtain the Linux `KEY_*` evdev code, then look up its QNumber in a static compile-time table. Forward repeated key presses so held Backspace and arrows repeat; track each held evdev key once and release it once on key-up or `focusOutEvent()`.

### 4.2 Bridge Binary Wire Protocol (`org.local.touchpad.0`)

Transport: QEMU `<channel type='tcp'><source mode='bind' host='127.0.0.1' service='47291'/><protocol type='raw'/><target type='virtio' name='org.local.touchpad.0'/></channel>`.
Inside Windows: `\\.\Global\org.local.touchpad.0`.

Every message starts with a 12-byte little-endian header:

```text
Offset  Size  Type      Field
0       4     bytes     magic   = ASCII `VQT1` (little-endian uint32 value `0x31545156`)
4       1     uint8     version = 1
5       1     uint8     msg_type:
                          1 = TouchGesture (payload = 16 bytes)
                          2 = ClipboardTextUtf8 (payload = <= 4 MiB UTF-8 bytes)
                          3 = ClipboardImagePng (payload = <= 16 MiB PNG bytes)
6       2     uint16    flags   (reserved, 0)
8       4     uint32    payload_len (bytes following header)
```

**Message Type 1 — `TouchGesture` (fixed 16-byte payload):**
```text
Offset  Size  Type      Field
0       1     uint8     phase: 0 = Begin, 1 = Update, 2 = End, 3 = Cancel
1       3     uint8[3]  pad (0)
4       4     float32   dx_px (logical/physical pan delta X; natural direction)
8       4     float32   dy_px (logical/physical pan delta Y; natural direction)
12      4     float32   scale (cumulative gesture scale, 1.0 on Begin; >1 zoom in, <1 zoom out)
```

- **Host → Guest:** sends `TouchGesture` (Type 1) and clipboard updates (Types 2 & 3).
- **Guest → Host:** sends clipboard updates (Types 2 & 3) when Windows clipboard changes (`AddClipboardFormatListener`), with a content hash deduplication guard on both sides so clipboard sync can never echo-loop!

---

## 5. Project Directory Layout (`/home/eko/Projects/virt-viewer_qt/`)

```text
/home/eko/Projects/virt-viewer_qt/
├── PLAN.md                         # This plan
├── CMakeLists.txt                  # Builds virt-viewer-qt + unit tests
├── host/
│   ├── src/
│   │   ├── main.cpp                # CLI parsing (--domain win10, --uri qemu:///system), QApplication
│   │   ├── wire.hpp / .cpp         # Pure VQT1 frame encoder/decoder (zero I/O)
│   │   ├── gesture.hpp / .cpp      # Pure GestureMachine (Idle | Panning | Pinching)
│   │   ├── keymap.hpp / .cpp       # Pure Linux evdev -> QEMU QNumber lookup table + held-key tracker
│   │   ├── libvirt_fd.hpp / .cpp   # Thin dlopen(libvirt.so.0) wrapper for virDomainOpenGraphicsFD
│   │   ├── qemu_dbus.hpp / .cpp    # GDBus P2P client + exported org.qemu.Display1.Listener
│   │   ├── bridge_client.hpp / .cpp# QTcpSocket client to 127.0.0.1:47291 + clipboard loop-guard
│   │   ├── display_widget.hpp/.cpp # QOpenGLWidget (EGL DMA-BUF + software fallback + input/gestures)
│   │   └── main_window.hpp / .cpp  # Frameless/Klassy-friendly window, F11 fullscreen, VM title
│   └── tests/
│       ├── test_wire.cpp           # Round-trip, bad magic/version, NaN/Inf, oversize rejection
│       ├── test_gesture.cpp        # Pan, pinch, pan->pinch, focus-lost Cancel, invariants
│       └── test_keymap.cpp         # Core ASCII, modifiers, arrows, F-keys, focus-out release-all
├── guest/
│   ├── Wire.cs                     # Pure VQT1 frame parser/serializer
│   ├── TouchModel.cs               # Pure 2-contact geometry + screen-bounds clamping
│   ├── ClipboardSync.cs            # Win32 AddClipboardFormatListener + PNG/UTF-8 + hash dedup
│   ├── Program.cs                  # Win32 winexe main loop: virtio-serial + InjectTouchInput + 250ms watchdog
│   ├── Tests/
│   │   └── TestTouchModel.cs       # Standalone C# unit test runner (compiled & run via csc.exe)
│   └── build-and-install.ps1       # Compiles win10-bridge-agent.exe via csc.exe /target:winexe
├── xml/
│   ├── win10-dbus-virtiofs.xml     # New default: -display dbus (p2p=yes, gl=on) + VirtioFS + touchpad channel
│   ├── win10-dbus-private.xml      # Same without VirtioFS (private hugepages A/B option)
│   └── win10-spice-fallback.xml    # Snapshot of working SPICE + VirtioFS fallback
└── bin/
    ├── win10-qt.sh                 # Starts VM if stopped, launches virt-viewer-qt
    └── toggle-display-mode.sh      # Switches win10 between dbus and spice fallback XML cleanly
```

---

## 6. Step-by-Step Execution Milestones

Follow these milestones strictly in order. Do not start a milestone until the previous milestone's verification gate passes.

### Milestone 0 — User Prerequisite & XML Backup
1. **Ask the user to install `qemu-ui-dbus`** (never run `sudo`):
   ```bash
   sudo dnf install qemu-ui-dbus
   ```
2. Verify `qemu-system-x86_64 -display help` now lists `dbus`.
3. Back up current inactive XML into `xml/win10-spice-fallback.xml`:
   ```bash
   virsh -c qemu:///system dumpxml --inactive win10 > /home/eko/Projects/virt-viewer_qt/xml/win10-spice-fallback.xml
   ```
4. Generate `xml/win10-dbus-virtiofs.xml` from `win10-spice-fallback.xml`:
   - Replace `<graphics type='spice'>...</graphics>` with:
     ```xml
     <graphics type='dbus' p2p='yes'>
       <gl enable='yes' rendernode='/dev/dri/by-path/pci-0000:07:00.0-render'/>
     </graphics>
     ```
   - Add `<channel type='tcp'>` for `org.local.touchpad.0` on `127.0.0.1:47291` (`mode='bind'`, `protocol type='raw'`).
   - Keep `<video><model type='virtio' heads='1' primary='yes' device='virtio-vga-gl'><acceleration accel3d='yes'/>...</video>`, `<memoryBacking><hugepages/><access mode='shared'/></memoryBacking>`, VirtioFS `PORTAL`, `org.qemu.guest_agent.0`, and `<input type='tablet' bus='virtio'/>`.
   - Validate with `virt-xml-validate xml/win10-dbus-virtiofs.xml` (must exit 0).
5. Generate the optional `xml/win10-dbus-private.xml` from the fallback with the D-Bus graphics and bridge channel, but keep private `<memoryBacking><hugepages/></memoryBacking>` and omit VirtioFS plus `<access mode='shared'/>`. Select this profile only when private RAM without the `PORTAL` share is desired.
   - Validate with `virt-xml-validate xml/win10-dbus-private.xml` (must exit 0).

**Gate 0:** `qemu-system-x86_64 -display help` includes `dbus` AND `virt-xml-validate` passes for both D-Bus profiles.

---

### Milestone 1 — Pure Core Modules & Host Unit Tests (No VM Restart Yet)
Build `CMakeLists.txt` and implement ONLY the pure host modules + unit tests first:
1. `host/src/wire.hpp` / `.cpp` — VQT1 header + `TouchGesture` + clipboard framing + strict boundary parsing.
2. `host/src/gesture.hpp` / `.cpp` — Pure `GestureMachine` with `std::variant<Idle, Panning, Pinching>`:
   - `onTouchpadScroll(dx, dy, isEnd)` → emits `Begin` / `Update` / `End` (clamping `scale = 1.0f`).
   - `onPinch(phase, dx, dy, scale)` → emits `Begin` / `Update` / `End` / `Cancel` (if currently `Panning`, cleanly emits `End` before `Begin` for pinch).
   - `onFocusLost()` → if not `Idle`, emits `Cancel` and resets to `Idle`.
   - Assert invariants: never emit `Update` while `Idle`.
3. `host/src/keymap.hpp` / `.cpp` — Complete Linux `evdev` → QEMU QNumber (AT Set 1) table (letters, digits, punctuation, modifiers, Enter/Esc/Tab/Backspace/Delete, arrows, Home/End/PgUp/PgDn, F1–F12, Super/Meta, PrintScreen) + `PressedKeySet` that forwards repeat presses while tracking each held key once for focus-loss release.
4. Ensure `guest/Wire.cs` uses the same literal ASCII magic bytes `V`, `Q`, `T`, `1` as the host codec.
5. `host/tests/test_wire.cpp`, `test_gesture.cpp`, `test_keymap.cpp` wired into CTest (`ctest --output-on-failure`).

**Gate 1:** `cmake -B build -G Ninja && cmake --build build && ctest --test-dir build --output-on-failure` builds with `-Wall -Wextra` and passes 100% of tests.

---

### Milestone 2 — Live QEMU D-Bus Display + DMA-BUF Rendering + Dynamic Resize
1. Define `xml/win10-dbus-virtiofs.xml` via `virsh -c qemu:///system define`, shut down and start `win10`.
2. Implement `host/src/libvirt_fd.hpp/.cpp`:
   - `dlopen("libvirt.so.0", RTLD_LAZY)` → resolve `virConnectOpen`, `virDomainLookupByName`, `virDomainOpenGraphicsFD`, `virDomainFree`, `virConnectClose`.
   - Call `virDomainOpenGraphicsFD(dom, 0, 0)` (or `VIR_DOMAIN_OPEN_GRAPHICS_SKIPAUTH = 1`) and return the connected Unix socket FD.
3. Implement `host/src/qemu_dbus.hpp/.cpp`:
   - Wrap the libvirt FD in a `GDBusConnection` (`g_socket_new_from_fd` + `g_dbus_connection_new_sync`).
   - Query `/org/qemu/Display1/VM` `ConsoleIDs` (pick graphic console `0`), introspect `/org/qemu/Display1/Console_0`.
   - Create `socketpair(AF_UNIX, SOCK_STREAM, 0, sv)`, register a server `GDBusConnection` on `sv[0]` exporting `/org/qemu/Display1/Listener`, and call `Console.RegisterListener(sv[1])` via `GUnixFDList`.
   - Implement `Listener` handlers: `ScanoutDMABUF`, `UpdateDMABUF`, `Scanout`, `Update`, `Disable`, `CursorDefine`, `MouseSet`.
   - Implement `setUIInfo(physW, physH)` calling `Console.SetUIInfo(0, 0, 0, 0, physW, physH)`.
   - Implement `sendKey(qcode, pressed)`, `sendMouseAbs(x, y)`, `sendMouseButton(btn, pressed)`.
4. Implement `host/src/display_widget.hpp/.cpp` (`QOpenGLWidget`) & `host/src/main_window.hpp/.cpp`:
   - In `initializeGL()`: resolve `eglGetCurrentDisplay()`, `eglCreateImageKHR`, `eglDestroyImageKHR`, `glEGLImageTargetTexture2DOES`; compile minimal textured-quad shader.
   - On `ScanoutDMABUF`: import DMA-BUF FD into `EGLImageKHR` → bind to `GL_TEXTURE_2D` → close FD → `update()`.
   - On `UpdateDMABUF`: `update()` (demand-driven only!).
   - On `Scanout` / `Update`: upload pixman BGRA/XRGB bytes via `glTexImage2D`/`glTexSubImage2D` → `update()`.
   - On `CursorDefine`: construct `QCursor(QPixmap::fromImage(...), hotX, hotY)` and set on widget.
   - On `resizeEvent`: debounce 120 ms → compute `round(width() * devicePixelRatioF())`, `round(height() * devicePixelRatioF())` → call `setUIInfo()`.
   - Keyboard (`keyPressEvent` / `keyReleaseEvent`, `nativeScanCode() - 8`), mouse (`mouseMoveEvent`, `mousePressEvent`, `mouseReleaseEvent`, external USB `wheelEvent` where `event->device()->type() != QInputDevice::DeviceType::TouchPad`), and `F11` fullscreen toggle (plus `Ctrl+Alt+F` fallback so `F11` can also be sent or toggled cleanly).
   - Release all held keys on `focusOutEvent()`.

**Gate 2:** Launch `./build/virt-viewer-qt --domain win10`:
- Windows 10 desktop renders smoothly with zero-copy DMA-BUF (`ScanoutDMABUF` log line confirmed, no software fallback once Windows boots).
- On `eDP-1` (`2560×1440` @ `1.25×`): Windows Display Settings reports exact `~2519×1352` physical pixels (NOT `4030×2164`!).
- On `DP-2` / `HDMI-A-1` (`1920×1080` @ `1.0×`): Windows reports exact `~1888×1044` tiled and `1920×1080` fullscreen.
- Klassy active-window cyan outline works natively with zero GTK CSS hacks; `F11` fullscreen is borderless and 100% clean.
- Typing, modifiers, mouse clicks, and USB scroll wheel work with zero stuck keys on focus change.
- Idle CPU/GPU usage when Windows desktop is static is `~0%`.

---

### Milestone 3 — Windows 10 Guest Agent (`win10-bridge-agent.exe`) + Pure C# Tests
1. Implement `guest/Wire.cs` (exact VQT1 parser/encoder matching `host/src/wire.hpp`).
2. Implement `guest/TouchModel.cs` (pure contact geometry):
   - `Begin(anchorX, anchorY, screenRect)` → stores anchor, sets `baseRadius = clamp(min(screenW, screenH) * 0.08, 40, 120)`, returns 2 contacts at `(anchorX - baseRadius, anchorY)` and `(anchorX + baseRadius, anchorY)` clamped to `screenRect` with 4 px margin.
   - `Update(dx, dy, scale, screenRect)` → accumulates `(panX, panY)` and sets `radius = clamp(baseRadius * scale, 12, min(screenW, screenH) * 0.45)`, returns 2 clamped contacts.
   - `End()` / `Cancel()` → returns final contact positions with `Up` state and resets to `Idle`.
3. Implement `guest/Tests/TestTouchModel.cs` and run it inside Windows via QEMU Guest Agent (`csc.exe` + execute): verifies symmetry, zoom in/out clamping, edge clamping at `937×1052`, `1920×1080`, `2519×1352`, and bad-packet rejection.
4. Implement `guest/ClipboardSync.cs` (hidden message-only window with `AddClipboardFormatListener`, syncs `CF_UNICODETEXT` and PNG/DIB images with SHA-256 hash deduplication).
5. Implement `guest/Program.cs`:
   - Calls `InitializeTouchInjection(2, TOUCH_FEEDBACK_NONE)` (flag `0x3`).
   - Opens `\\.\Global\org.local.touchpad.0` (overlapped/async read with reconnect loop if channel resets).
   - Runs a **250 ms watchdog timer**: if `TouchModel` is `Active` and no frame arrives for 250 ms, automatically injects `POINTER_FLAG_UP` for both contacts and resets to `Idle`.
   - Compiles via `guest/build-and-install.ps1` using `C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe /target:winexe /optimize+` into `C:\Program Files\Win10Bridge\win10-bridge-agent.exe` and adds a shortcut to `shell:startup`.

**Gate 3:** `TestTouchModel.exe` passes inside Windows; synthetic `VQT1` loopback test from Fedora (`python3` sending `Begin → Update(scale=1.2, dx=30, dy=20) → End` to `127.0.0.1:47291`) causes `InjectTouchInput` to return `TRUE` (`GetLastError() == 0`) and lifts both contacts cleanly.

---

### Milestone 4 — Wire Mode 1 Touchpad Gestures + Clipboard in `virt-viewer-qt`
1. Implement `host/src/bridge_client.hpp/.cpp`:
   - Non-blocking `QTcpSocket` to `127.0.0.1:47291` (`LowDelayOption = 1`) with throttled auto-reconnect.
   - Sends `TouchGesture` frames from `GestureMachine`.
   - Hooks `QGuiApplication::clipboard()->dataChanged()` → sends `ClipboardTextUtf8` / `ClipboardImagePng` (skipping if SHA-256 matches last received from guest).
   - On incoming guest clipboard frame → updates `QGuiApplication::clipboard()` after recording its SHA-256.
2. Wire gestures in `DisplayWidget`:
   - Override `event(QEvent*)` to handle `QEvent::NativeGesture` (`QNativeGestureEvent`):
     - `Qt::BeginNativeGesture` / `Qt::ZoomNativeGesture` / `Qt::EndNativeGesture` → feed into `GestureMachine::onPinch()` → send over `BridgeClient`.
   - In `wheelEvent(QWheelEvent*)`:
     - If `event->device()->type() == QInputDevice::DeviceType::TouchPad`:
       - Feed `pixelDelta()` (and `phase() == Qt::ScrollEnd`) into `GestureMachine::onTouchpadScroll()` → send over `BridgeClient` (do NOT forward as QEMU mouse wheel!).
     - Else (physical USB mouse wheel):
       - Forward `angleDelta()` as QEMU `Mouse.Press` + `Mouse.Release` (`3=WheelUp, 4=WheelDown, 7=WheelLeft, 8=WheelRight`).
   - On `focusOutEvent()` / `leaveEvent()`: call `GestureMachine::onFocusLost()` → send `Cancel` if active.
3. Add `bin/win10-qt.sh` (starts `win10` if stopped, launches `build/virt-viewer-qt --domain win10`) and `bin/toggle-display-mode.sh` (switches between `win10-dbus-virtiofs.xml` and `win10-spice-fallback.xml`).

**Gate 4 (End-to-End Acceptance):**
1. **Fractional scaling:** `eDP-1` (`1440p` @ `1.25×`) shows exact `~2519×1352` physical pixels in Windows Settings; external `1080p` shows exact `~1888×1044` tiled and `1920×1080` fullscreen.
2. **OneNote pinch-to-zoom:** 2-finger pinch zooms smoothly at 60+ Hz centered under the cursor, with zero white touch ripple dots and zero stepped wheel jumps.
3. **OneNote 2D diagonal pan:** 2-finger drag pans smoothly in all directions without double-scrolling and without drawing ink when a pen is selected.
4. **USB mouse wheel:** External USB mouse still scrolls normally in Windows.
5. **Clipboard:** Copy text/screenshot on Fedora → paste in OneNote works; copy in Windows → paste on Fedora works, with zero echo loops.
6. **Safety / KDE UX:** 3-finger/4-finger KDE workspace swipes remain 100% native; moving pointer out of the window mid-gesture never leaves a stuck touch contact or stuck key; Klassy active-window outline and `F11` fullscreen work cleanly; idle GPU usage is `~0%`.

---

## 7. Known Gotchas & Troubleshooting Checklist for the Implementer

- **Do NOT use `sudo`:** Ask the user to run `sudo dnf install qemu-ui-dbus` before Milestone 0.
- **Do NOT touch existing user shell scripts (`~/bin/win10-vm.sh`) without asking:** Create new launchers in `/home/eko/Projects/virt-viewer_qt/bin/` first; leave `~/bin/win10-vm.sh` untouched as the SPICE fallback until the user asks to swap it.
- **Check exact `dbus-display1` XML after `qemu-ui-dbus` is installed:** Run `strings /usr/lib64/qemu/ui-dbus.so | grep -E "RegisterListener|ScanoutDMABUF"` or introspect the live VM on the first test run to match QEMU 11.1's exact method signatures.
- **Keep `QEMU` DMA-BUF FD ownership strict:** `g_unix_fd_list_get()` returns a `dup()`'d FD that the caller owns and MUST `close()` after `eglCreateImageKHR` (otherwise you leak FDs and hit `EMFILE` after ~1,000 resizes).
- **Cursor scale on HiDPI:** When `CursorDefine` gives a cursor bitmap from Windows (at physical pixels), divide cursor display size by `devicePixelRatioF()` (`QPixmap::setDevicePixelRatio(devicePixelRatioF())`) so the cursor renders at the exact right physical size on `eDP-1`!
- **Win10 `InjectTouchInput` DPI awareness:** Mark `win10-bridge-agent.exe` as **Per-Monitor DPI Aware v2** (`SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)` at startup) so `GetCursorPos()`, `GetSystemMetrics()`, and `InjectTouchInput()` all use consistent physical pixel coordinates even when Windows Scaling is `125%` or `150%`!
- **Disable legacy `spice-agent` only when in D-Bus mode? No need:** In `-display dbus` mode without a SPICE channel, `spice-agent` simply idles harmlessly (and keeping it Automatic means switching back to `win10-spice-fallback.xml` keeps working without touching Windows services!).

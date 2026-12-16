# Native QEMU Precision Touchpad (experimental)

This is the native-device port of the accepted 400 x 300 mm VQT prototype.
The normal mouse, Qt contact model, legacy synthetic touchscreen opt-in, USB
redirection fallback, display renderer and clipboard are retained. The native
device receives the same PTP1 binary reports via a QEMU chardev. It derives
the HID descriptor from the verified Python implementation at build time;
no Python process is required at runtime.

## Build and one end-to-end acceptance run

Use the existing QEMU 11.1.3 source checkout containing the 8 ms display patch.
Do not overwrite the working /opt/qemu-refresh8 installation. From this repo:

    python3 -m unittest discover -s tools -p 'test_*.py'
    python3 tools/install_qemu_ptp.py ~/Projects/qemu-refresh
    cmake -B build -G Ninja
    cmake --build build -j"$(nproc)"
    ctest --test-dir build --output-on-failure

Configure a separate QEMU build (retain any additional flags needed by your VM):

    cd ~/Projects/qemu-refresh
    mkdir -p build-ptp
    cd build-ptp
    ../configure --prefix=/opt/qemu-ptp --target-list=x86_64-softmmu \
        --enable-kvm --enable-dbus-display --enable-opengl \
        --enable-virglrenderer --enable-spice
    ninja -j"$(nproc)"
    sudo ninja install
    /opt/qemu-ptp/bin/qemu-system-x86_64 -device usb-ptp,help

Back up the **actual inactive** domain XML, not a sample in this repository.
Stop the viewer and Python relay, shut down the guest cleanly, and check that
the domain is off before defining a new configuration.

    virsh -c qemu:///system dumpxml --inactive win10 > ~/win10-before-native-ptp.xml
    python3 tools/prepare_native_ptp_xml.py ~/win10-before-native-ptp.xml ~/win10-native-ptp.xml
    diff -u ~/win10-before-native-ptp.xml ~/win10-native-ptp.xml
    virt-xml-validate ~/win10-native-ptp.xml domain
    virsh -c qemu:///system define ~/win10-native-ptp.xml
    virsh -c qemu:///system start win10
    ./build/virt-viewer-qt --ptp-native

Only the emulator, old prototype redirdev, and native chardev/device arguments
are intentionally changed. The helper does not define or start the VM itself.
Run the XML preparation commands from the viewer repo. Existing USB devices,
virtio tablet, keyboard, clipboard channel, display, and storage stay in place.

One end-to-end acceptance session: let Windows boot, verify its Touchpad settings
recognize the device, use OneNote pinch in/out and reverse horizontal/vertical/
diagonal pans, use physical mouse and Ctrl+wheel, paste text/image, then close
and reopen the viewer while the VM stays running. Verify no stuck contacts or
USB disconnect chime. Include a stationary/idle interval. This is the first
full-system test of the native implementation, not a claim that the prototype's
successful runtime results automatically transfer to QEMU.

## Configuration

Device properties (QEMU startup/INI or libvirt QEMU command line):
width-mm=400, height-mm=300, units-per-mm=20, poll-interval-ms=4,
watchdog-ms=400. The PTPC v1 greeting communicates the geometry to the viewer
automatically, so its coordinate model and HID descriptor stay consistent.

Optional viewer settings: copy config/touchpad.ini to
~/.config/virt-viewer-qt/touchpad.ini, or use --ptp-config path.
The default pan gain remains 0.16 mm/px. VQT_PTP_PAN_GAIN takes precedence over
the file, and --invert-ptp-scroll explicitly enables inversion. Pinch tuning
is unchanged. Choose exactly one of --ptp-native, --ptp-relay, or
--enable-synthetic-touch; plain viewer invocation retains the ordinary mouse
backend.

The example binds TCP only on 127.0.0.1, not on the LAN. This trusts other
processes on the host: local users could connect to the socket and send
guest input. For shared or multi-user machines use a permission-restricted
Unix chardev socket instead (QEMU socket,path=...,server=on,wait=off, with
appropriate libvirt/SELinux access and [native] socket=... in the viewer INI).
The native device is currently unmigratable: live migration and VM saved-state
restore are not supported. The experimental USB VID/PID is not intended for
public hardware distribution. Windows 10's unsigned certification status
report is retained; Windows 8.1 compatibility is not claimed.

## Rollback

Close the native viewer, shut down the VM, redefine the saved original XML,
and start the guest using the old QEMU. Launch the proven Python relay and
viewer with --ptp-relay if its original USB redirdev was persistent, or attach
the existing tools/ptp-redirdev.xml live if necessary. No guest driver install,
Secure Boot changes or storage changes are needed.

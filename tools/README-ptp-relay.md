# Experimental live Precision Touchpad relay

The standalone usbredir harness was live-validated on Windows 10: InputMode 3,
native OneNote pinch-in/out, diagonal scrolling and normal mouse coexistence.
The Qt-to-USB relay has demonstrated live pan and pinch. This experimental
revision advertises a 400 x 300 mm surface at 20 units/mm, with continuous
contact IDs and clamped pan coordinates on both axes. Live calibration remains
necessary; Windows gesture sensitivity may depend on reported dimensions.
No QEMU rebuild, guest driver, or VM configuration change is needed beyond the
already attached temporary usb-redir device.

Stop the standalone `poc_usbredir_ptp.py` first. Leave the live redirdev attached.
Start `python3 tools/live_ptp_relay.py`, wait for `Ready: mode=3`, then launch
`./build/virt-viewer-qt --ptp-relay`. Use `--invert-ptp-scroll` if scroll polarity
is wrong and `--log-ptp-gestures` for input diagnostics (including contact IDs
and both pad limits). Set `VQT_PTP_PAN_GAIN=0.12` before the viewer command to
try calmer scrolling. Default is 0.16 mm/px; the range is 0.02–0.5 mm/px.
This changes both pan axes but leaves pinch radius and translation gain unchanged.
Restart the relay and viewer together when changing geometry. The standard mouse
backend remains the default; `--ptp-relay` and `--enable-synthetic-touch` are
mutually exclusive. Ordinary mouse events, rendering, and clipboard are unchanged.

The relay uses a user-private Unix stream socket, bounded queues, paced HID
reports, a 400 ms transport watchdog, and a 750 ms host inactivity cancellation
fallback. A long stationary hold may be cancelled during this prototype; this
is intentionally conservative and not the final gesture policy. On a relay
failure, restart the experimental viewer after the relay is ready again.

Run `ctest --test-dir build --output-on-failure` and
`python3 -m unittest discover -s tools -p 'test_*.py'`. Test short and long pan,
zoom reversal, lift after recentering, pointer coexistence, and clipboard.
Do not merge until the live experiment passes. Roll back by closing the
experimental viewer and Python process, then launching the original main build.
Detach the redirdev with `virsh -c qemu:///system detach-device win10
 tools/ptp-redirdev.xml --live` if no further PTP tests are needed.

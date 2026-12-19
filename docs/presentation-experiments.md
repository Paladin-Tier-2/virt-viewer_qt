# Presentation experiments

## Windows display-only reference

A private Windows 10 19045 guest with 2 vCPUs and 4 GiB ran desktop OneNote
on a local page of 900 generated lines. The display used the Red Hat VirtIO
GPU DOD driver 100.103.104.30200, virtio-vga-gl, a 2560 × 1440 scanout and
the Radeon 680M. The Qt window filled a separate KWin virtual output at
239.91 Hz with 125% scaling. The output supplies compositor timestamps,
without measuring physical scanout or panel latency.

The harness passed Qt wheel events through the viewer and used the lab's
D-Bus graphics connection. It omitted host clipboard and touchpad connections.
The main comparison reproduced the capture rules of 1eea22b with the same
trace points and presentation feedback. Two runs per path each sent 140
detents down and 140 up at 16 ms intervals. Values below pool frames during
input and show median / 95th percentile in milliseconds.

| Stage | Main rules (268 batches) | Immediate, retained FBO (277 batches) |
| --- | ---: | ---: |
| Incoming update gap | 31.32 / 47.04 | 31.28 / 47.22 |
| Arrival to capture start | 1.09 / 1.15 | 0.04 / 0.07 |
| Arrival to producer reply | 2.27 / 3.01 | 1.34 / 1.75 |
| Arrival to compositor presentation | 5.27 / 7.55 | 4.69 / 6.44 |

The two viewer changes removed a timer on single partial updates and a
full-screen draw at matching physical sizes. The shared buffer remains
protected until the GPU read finishes. Set `VQT_DIRECT_CAPTURE=0` to compare
the private texture path. Scaling always uses that path. The retained target
is copied to a private texture before Qt replaces the framebuffer.

A separate sequence spaced 48 detents per run 513 ms apart. The first large
presented update after each input had a median delay of 53.12 ms under the main
rules and 52.92 ms with the changes. This is a proximity estimate, with no
guest event ID or physical input timestamp. There is no clear improvement in
that measure. A typical application animation spanned about 400 ms.

The Windows composition clock reported 64 Hz. The incoming 31 ms cadence
persisted with the guest driver's UsePresentProgress and UsePhysicalMemory
options enabled separately and again with both disabled. A synthetic GDI
control produced 598 updates over an experiment with two five-second drawing
intervals. That rules out a universal 32 Hz limit in this configuration.
The QEMU 8 ms refresh setting covers accumulated display-surface damage.
The virgl resource flush path also has direct GL update notifications.

## Open questions

Repeat the application and input tests with an accelerated WDDM driver.
Separate the effect of guest acceleration from transport changes. Measure the
new protocol's buffer reuse, fences, damage and presentation cadence before
trying alternative swap timing or renderer changes. The display-only traces
cannot predict the accelerated driver's behaviour.

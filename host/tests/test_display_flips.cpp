#include "app/gpu.hpp"
#include "display/display_widget.hpp"
#include "display/fullscreen_texture_renderer.hpp"
#include "test_support.hpp"
#include <QApplication>
#include <QEventLoop>
#include <QKeyEvent>
#include <QSurfaceFormat>
#include <QTimer>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <gbm.h>
#include <memory>
#include <pixman.h>
#include <poll.h>

void settle(int ms = 100) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

int main(int argc, char **argv) {
    const auto renderNode = qgetenv("VQT_TEST_RENDER_NODE");
    if (renderNode.isEmpty()) {
        std::fprintf(stderr, "Set VQT_TEST_RENDER_NODE to run the windowed scanout test.\n");
        return 77;
    }
    const auto selected = vqt::resolveGpu({}, renderNode);
    vqt::configureViewerGpu(selected);
    QSurfaceFormat::setDefaultFormat(vqt::viewerSurfaceFormat(selected.name == "nvidia"));
    QApplication app(argc, argv);
    vqt::UniqueFd node(open(renderNode.constData(), O_RDWR | O_CLOEXEC));
    CHECK(node);
    std::unique_ptr<gbm_device, decltype(&gbm_device_destroy)> gpu(gbm_create_device(node.get()),
                                                                   gbm_device_destroy);
    CHECK(gpu);
    vqt::DisplayWidget view;
    view.resize(480, 320);
    view.show();
    settle(400);
    CHECK(view.isValid());
    view.makeCurrent();
    vqt::verifyViewerGpu(*view.context(), selected);
    view.doneCurrent();
    auto toggle = [&](bool repeat = false) {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_F10, Qt::NoModifier, QString(), repeat);
        QApplication::sendEvent(&view, &key);
    };
    CHECK(!view.overlayVisible());
    toggle();
    CHECK(view.overlayVisible());
    CHECK(!view.findChild<QWidget *>("frameOverlay"));
    toggle(true);
    CHECK(view.overlayVisible());
    const QSize size = view.size() * view.devicePixelRatioF();
    const int w = size.width(), h = size.height();
    std::unique_ptr<gbm_bo, decltype(&gbm_bo_destroy)> buf(
        gbm_bo_create(gpu.get(), w, h, GBM_FORMAT_XRGB8888, GBM_BO_USE_LINEAR | GBM_BO_USE_SCANOUT),
        gbm_bo_destroy);
    CHECK(buf);
    CHECK(gbm_bo_get_plane_count(buf.get()) == 1);
    auto paint = [&](uint32_t color) {
        void *m         = nullptr;
        uint32_t stride = 0;
        auto data       = static_cast<unsigned char *>(
            gbm_bo_map(buf.get(), 0, 0, w, h, GBM_BO_TRANSFER_WRITE, &stride, &m));
        CHECK(data);
        for (int y = 0; y < h; y++)
            std::fill_n(reinterpret_cast<uint32_t *>(data + y * stride), w, color);
        gbm_bo_unmap(buf.get(), m);
    };
    auto cb = view.listenerCallbacks();
    paint(0xffff0000);
    auto scanout = [&] {
        cb.scanoutDmaBuf(vqt::UniqueFd(gbm_bo_get_fd(buf.get())),
                         {{GBM_FORMAT_XRGB8888, gbm_bo_get_modifier(buf.get())},
                          static_cast<std::uint32_t>(w),
                          static_cast<std::uint32_t>(h),
                          gbm_bo_get_stride(buf.get()),
                          0,
                          false});
    };
    scanout();
    auto capture = [&](int id, int width, int height, std::uint64_t buffer = 0) {
        vqt::FrameDamage d;
        d.id       = id;
        d.bufferId = buffer;
        d.add(0, 0, width, height, w, h);
        auto fd = cb.updateDmaBuf(d);
        if (fd) {
            pollfd f{fd.get(), POLLIN, 0};
            CHECK(poll(&f, 1, 2000) == 1 && f.revents == POLLIN);
        }
    };
    auto check = [&](QRgb top, QRgb bottom, bool expectHud = false) {
        settle();
        const auto image = view.grabFramebuffer();
        CHECK(image.size() == view.size() * view.devicePixelRatioF());
        auto at = [&](int x, int y) {
            return image.pixelColor(x * image.width() / 4, y * image.height() / 4).rgb();
        };
        const int hudX = static_cast<int>(15 * view.devicePixelRatioF());
        const int hudY = static_cast<int>(15 * view.devicePixelRatioF());
        if (expectHud) {
            CHECK(image.pixelColor(hudX, hudY).rgb() != top);
            // Sample just outside the top-left HUD box (which sits in x < 230, y < 94).
            CHECK(image.pixelColor(image.width() / 2 - 2, image.height() / 2 - 2).rgb() == top &&
                  at(3, 3) == bottom);
            return;
        }
        CHECK(image.pixelColor(hudX, hudY).rgb() == top);
        CHECK(at(1, 1) == top && at(3, 3) == bottom);
    };
    // Each producer write after the fence must stay invisible until the
    // next update, even if Qt repaints after a resize or expose event.
    capture(1, 1, 1);
    paint(0xff00ff00);
    check(0xffff0000, 0xffff0000, true);
    capture(2, w / 2, h / 2);
    paint(0xff0000ff);
    check(0xff00ff00, 0xffff0000, true);
    view.resize(579, 397);
    check(0xff00ff00, 0xffff0000, true);
    view.resize(480, 320);
    check(0xff00ff00, 0xffff0000, true);
    capture(3, w, h);
    paint(0xff00ff00);
    check(0xff0000ff, 0xff0000ff, true);
    toggle();
    CHECK(!view.overlayVisible());
    check(0xff0000ff, 0xff0000ff, false);
    view.hide();
    settle();
    view.show();
    check(0xff0000ff, 0xff0000ff);
    capture(4, w / 2, h / 2);
    check(0xff00ff00, 0xff0000ff);
    // Rotating a scanout can precede its update by a complete repaint.
    // The replacement needs a full first capture even for a tiny hint.
    paint(0xffff0000);
    scanout();
    view.update();
    check(0xff00ff00, 0xff0000ff);
    capture(5, 1, 1);
    check(0xffff0000, 0xffff0000);
    // Registration alone must never expose an imported frame. An unregister
    // immediately after its fence leaves an owned image that Qt may redraw.
    const vqt::DmaBufLayout layout{{GBM_FORMAT_XRGB8888, gbm_bo_get_modifier(buf.get())},
                                   static_cast<uint32_t>(w),
                                   static_cast<uint32_t>(h),
                                   gbm_bo_get_stride(buf.get()),
                                   0,
                                   false};
    auto add = [&](uint64_t id) {
        return cb.pool.add(id, vqt::UniqueFd(gbm_bo_get_fd(buf.get())), layout);
    };
    CHECK(!cb.pool.formats().empty());
    constexpr uint64_t first = (1ULL << 33) + 1, second = first + 1;
    CHECK(add(first));
    CHECK(!add(first));
    paint(0xff0000ff);
    check(0xffff0000, 0xffff0000);
    capture(6, 1, 1, first);
    paint(0xff00ff00);
    check(0xff0000ff, 0xff0000ff);
    capture(7, w / 2, h / 2, first);
    check(0xff00ff00, 0xff0000ff);
    CHECK(add(second));
    capture(8, 1, 1, second);
    check(0xff00ff00, 0xff00ff00);
    paint(0xffff0000);
    capture(9, 1, 1, first);
    cb.pool.remove(first);
    cb.pool.remove(second);
    paint(0xff0000ff);
    check(0xffff0000, 0xffff0000);
    scanout();
    capture(10, w, h);
    check(0xff0000ff, 0xff0000ff);
    cb.disable();
    check(0xff000000, 0xff000000);
    // Firmware and early boot can still send BGRA pixels before DMA-BUF starts.
    cb.scanoutSoftware(1, 1, 4, PIXMAN_x8r8g8b8, {0, 0, 255, 255});
    check(0xffff0000, 0xffff0000);
}

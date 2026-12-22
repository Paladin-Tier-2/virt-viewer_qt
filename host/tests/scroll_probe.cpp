// Exercise Qt input and actual DMA-BUF presentation under independent periodic
// loads. A local sink stands in for QEMU's PTP endpoint. No VM is contacted.
#include "display/display_widget.hpp"
#include "display/frame_trace.hpp"
#include "input/ptp_input.hpp"
#include "test_support.hpp"

#include <QApplication>
#include <QFile>
#include <QLocalServer>
#include <QOpenGLContext>
#include <QScreen>
#include <QSocketNotifier>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QWheelEvent>

#include <cstring>
#include <fcntl.h>
#include <gbm.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>

using namespace std::chrono_literals;

int main(int argc, char **argv) {
    QSurfaceFormat format;
    format.setVersion(3, 3);
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setSwapInterval(0);
    QSurfaceFormat::setDefaultFormat(format);
    QApplication app(argc, argv);
    CHECK(argc == 3 || argc == 4);
    const int interval = QString(argv[2]).toInt();
    CHECK(interval >= 2 && interval <= 50);
    vqt::UniqueFd node(open(argv[1], O_RDWR | O_CLOEXEC));
    CHECK(node);
    std::unique_ptr<gbm_device, decltype(&gbm_device_destroy)> gpu(gbm_create_device(node.get()),
                                                                   gbm_device_destroy);
    CHECK(gpu);
    constexpr int width = 2560, height = 1440;
    std::unique_ptr<gbm_bo, decltype(&gbm_bo_destroy)> buffer(
        gbm_bo_create(gpu.get(), width, height, GBM_FORMAT_XRGB8888,
                      GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING),
        gbm_bo_destroy);
    CHECK(buffer);
    // A static texture isolates copy/compose cadence from producer drawing cost.
    uint32_t stride = 0;
    void *mapping   = nullptr;
    auto *data      = static_cast<unsigned char *>(
        gbm_bo_map(buffer.get(), 0, 0, width, height, GBM_BO_TRANSFER_WRITE, &stride, &mapping));
    CHECK(data);
    for (int y = 0; y < height; ++y)
        std::memset(data + y * stride, 32 + (y % 96), width * 4);
    gbm_bo_unmap(buffer.get(), mapping);

    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QLocalServer server;
    CHECK(server.listen(tmp.filePath("ptp")));
    QFile config(tmp.filePath("test.ini"));
    CHECK(config.open(QIODevice::WriteOnly));
    config.write("[native]\nsocket=" + server.fullServerName().toUtf8() + "\n");
    config.close();
    const auto listener = int(server.socketDescriptor());
    std::jthread hello([listener] {
        pollfd ready{listener, POLLIN, 0};
        CHECK(poll(&ready, 1, 2000) == 1);
        int fd = accept(listener, nullptr, nullptr);
        CHECK(fd >= 0);
        CHECK(write(fd, "PTPC\1\0\x90\1\x2c\1\x14\0", 12) == 12);
        char bytes[4096];
        while (read(fd, bytes, sizeof(bytes)) > 0) {
        }
        close(fd);
    });
    vqt::PtpInput input(false, false, config.fileName());
    QPointingDevice pad("Probe", 123, QInputDevice::DeviceType::TouchPad,
                        QPointingDevice::PointerType::Finger, QInputDevice::Capability::Scroll, 2,
                        0);
    vqt::DisplayWidget view;
    view.setPtpInput(&input);
    view.resize(480, 270);
    view.setWindowFlags(Qt::Window | Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus);
    view.setAttribute(Qt::WA_ShowWithoutActivating);
    if (argc == 4) {
        for (auto *screen : app.screens()) {
            if (screen->name() == argv[3]) view.setScreen(screen);
        }
    }
    view.show();
    auto callbacks = view.listenerCallbacks();
    QTimer producer;
    producer.setTimerType(Qt::PreciseTimer);
    vqt::UniqueFd fence;
    std::uint64_t id = 0;
    std::jthread events;
    const bool burst              = qEnvironmentVariableIsSet("VQT_PROBE_BURST");
    bool second                   = false;
    std::function<void()> produce = [&] {
        if (fence) return;
        vqt::FrameDamage damage;
        damage.id = ++id;
        if (burst)
            damage.add(0, second ? height / 2 : 0, width, height / 2, width, height);
        else
            damage.add(0, 0, width, height, width, height);
        vqt::traceFrame(id, "arrival");
        vqt::traceFrame(id, "capture", damage.count, damage.full);
        fence = callbacks.updateDmaBuf(damage);
        if (fence) {
            auto *watch = new QSocketNotifier(fence.get(), QSocketNotifier::Read, &view);
            QObject::connect(watch, &QSocketNotifier::activated, [&, watch] {
                watch->setEnabled(false);
                watch->deleteLater();
                fence.reset();
                vqt::traceFrame(id, "reply");
                if (burst && !second) {
                    second = true;
                    produce();
                }
            });
        } else {
            vqt::traceFrame(id, "reply");
        }
    };
    QObject::connect(&producer, &QTimer::timeout, [&] {
        if (!fence) {
            second = false;
            produce();
            if (burst && !fence) {
                second = true;
                produce();
            }
        }
    });
    QTimer::singleShot(300, &view, [&] {
        CHECK(view.isValid());
        view.makeCurrent();
        fprintf(stderr, "Probe GPU %s\n", view.context()->functions()->glGetString(GL_RENDERER));
        view.doneCurrent();
        callbacks.scanoutDmaBuf(vqt::UniqueFd(gbm_bo_get_fd(buffer.get())),
                                {{GBM_FORMAT_XRGB8888, gbm_bo_get_modifier(buffer.get())},
                                 static_cast<std::uint32_t>(width),
                                 static_cast<std::uint32_t>(height),
                                 gbm_bo_get_stride(buffer.get()),
                                 0,
                                 false});
        producer.start(interval);
        events = std::jthread([&](std::stop_token stop) {
            auto next = std::chrono::steady_clock::now();
            for (int i = 0; i < 500 && !stop.stop_requested(); ++i) {
                auto *wheel =
                    new QWheelEvent({20, 20}, {20, 20}, {0, 1}, {}, Qt::NoButton, Qt::NoModifier,
                                    Qt::ScrollUpdate, false, Qt::MouseEventNotSynthesized, &pad);
                wheel->setTimestamp(g_get_monotonic_time() / 1000);
                QCoreApplication::postEvent(&view, wheel);
                next += 8ms;
                std::this_thread::sleep_until(next);
            }
        });
    });
    QTimer::singleShot(4300, Qt::PreciseTimer, &producer, &QTimer::stop);
    QTimer::singleShot(4500, Qt::PreciseTimer, &app, &QCoreApplication::quit);
    const int result = app.exec();
    events.request_stop();
    if (events.joinable()) events.join();
    view.setPtpInput(nullptr);
    return result;
}

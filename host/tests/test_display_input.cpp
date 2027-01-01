#include "display/display_widget.hpp"
#include "display/frame_trace.hpp"
#include "input/ptp_input.hpp"
#include "input/ptp_wire.hpp"
#include "test_support.hpp"
#include "vm/dbus_peer.hpp"
#include "vm/qemu_dbus.hpp"

#include <QApplication>
#include <QEnterEvent>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QTemporaryFile>
#include <arpa/inet.h>
#include <gio/gio.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace vqt {
struct QemuDbusClientTestAccess {
    static std::unique_ptr<QemuDbusClient> createMainPeer(GDBusConnection *peer) {
        std::unique_ptr<QemuDbusClient> client(new QemuDbusClient(nullptr));
        client->mainConnection_ = G_DBUS_CONNECTION(g_object_ref(peer));
        client->consolePath_    = "/org/qemu/Display1/Console_0";
        return client;
    }
};

struct PtpInputTestAccess {
    static void attachRawModel(PtpInput &ptp, ptp::RawPadGeometry geom) {
        ptp.rawModel_.emplace(geom);
        ptp.rawModel_->setOutputPeriodNs(ptp.resamplePeriodNs_);
    }

    static bool rawTargetActive(const PtpInput &ptp) noexcept { return ptp.rawTargetActive_; }

    static bool resampleArmed(const PtpInput &ptp) noexcept {
        return ptp.resampleTimer_.isRunning();
    }

    static void injectRawSync(PtpInput &ptp, const ptp::RawSlotSnapshot &slots) {
        ptp.onRawSync(slots);
    }
};
} // namespace vqt

namespace {
using namespace std::chrono_literals;

struct RecordedCall {
    std::string iface;
    std::string method;
    std::uint32_t arg;
    std::uint32_t arg2 = 0;
};

struct MockQemuPeer {
    GDBusConnection *server = nullptr;
    GDBusConnection *client = nullptr;
    GDBusNodeInfo *node     = nullptr;
    guint kbdReg            = 0;
    guint mouseReg          = 0;
    bool recordAbsPos       = false;
    std::vector<RecordedCall> calls;

    MockQemuPeer() {
        int fds[2] = {-1, -1};
        CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);
        auto makeStream = [](int fd) {
            GSocket *s = g_socket_new_from_fd(fd, nullptr);
            CHECK(s);
            auto *conn = g_socket_connection_factory_create_connection(s);
            g_object_unref(s);
            return conn;
        };
        auto *sStream = makeStream(fds[0]);
        auto *cStream = makeStream(fds[1]);
        std::thread serverThread([&] {
            GError *err = nullptr;
            server      = g_dbus_connection_new_sync(
                G_IO_STREAM(sStream), "0123456789abcdef0123456789abcdef",
                static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_SERVER),
                nullptr, nullptr, &err);
            CHECK(!err && server);
        });
        GError *err = nullptr;
        client      = g_dbus_connection_new_sync(
            G_IO_STREAM(cStream), nullptr,
            static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT),
            nullptr, nullptr, &err);
        CHECK(!err && client);
        serverThread.join();
        g_object_unref(sStream);
        g_object_unref(cStream);

        static constexpr char xml[] = R"(
      <node>
        <interface name='org.qemu.Display1.Keyboard'>
          <method name='Press'><arg type='u' name='keycode' direction='in'/></method>
          <method name='Release'><arg type='u' name='keycode' direction='in'/></method>
        </interface>
        <interface name='org.qemu.Display1.Mouse'>
          <method name='Press'><arg type='u' name='button' direction='in'/></method>
          <method name='Release'><arg type='u' name='button' direction='in'/></method>
          <method name='SetAbsPosition'>
            <arg type='u' name='x' direction='in'/>
            <arg type='u' name='y' direction='in'/>
          </method>
        </interface>
      </node>)";
        node                        = g_dbus_node_info_new_for_xml(xml, &err);
        CHECK(!err && node);
        static const GDBusInterfaceVTable vtable{
            [](GDBusConnection *, const gchar *, const gchar *, const gchar *iface,
               const gchar *method, GVariant *params, GDBusMethodInvocation *inv, gpointer data) {
            auto *self = static_cast<MockQemuPeer *>(data);
            if (std::string(method) == "Press" || std::string(method) == "Release") {
                guint32 value = 0;
                g_variant_get(params, "(u)", &value);
                self->calls.push_back({iface, method, value, 0});
            } else if (std::string(method) == "SetAbsPosition" && self->recordAbsPos) {
                guint32 x = 0, y = 0;
                g_variant_get(params, "(uu)", &x, &y);
                self->calls.push_back({iface, method, x, y});
            }
            g_dbus_method_invocation_return_value(inv, nullptr);
        },
            nullptr,
            nullptr,
            {}};
        kbdReg =
            g_dbus_connection_register_object(server, "/org/qemu/Display1/Console_0",
                                              node->interfaces[0], &vtable, this, nullptr, &err);
        CHECK(!err && kbdReg);
        mouseReg =
            g_dbus_connection_register_object(server, "/org/qemu/Display1/Console_0",
                                              node->interfaces[1], &vtable, this, nullptr, &err);
        CHECK(!err && mouseReg);
    }

    ~MockQemuPeer() {
        if (kbdReg) g_dbus_connection_unregister_object(server, kbdReg);
        if (mouseReg) g_dbus_connection_unregister_object(server, mouseReg);
        if (node) g_dbus_node_info_unref(node);
        if (client) {
            g_dbus_connection_close_sync(client, nullptr, nullptr);
            g_object_unref(client);
        }
        if (server) {
            g_dbus_connection_close_sync(server, nullptr, nullptr);
            g_object_unref(server);
        }
    }

    void pump(std::size_t expectedCalls) {
        const auto deadline = std::chrono::steady_clock::now() + 1s;
        while (calls.size() < expectedCalls && std::chrono::steady_clock::now() < deadline) {
            g_main_context_iteration(nullptr, FALSE);
            std::this_thread::sleep_for(1ms);
        }
    }

    void drain() {
        for (int i = 0; i < 30; ++i) {
            g_main_context_iteration(nullptr, FALSE);
            std::this_thread::sleep_for(1ms);
        }
    }
};

void sendKey(QWidget *w, QEvent::Type type, int key, Qt::KeyboardModifiers mods,
             quint32 nativeScanCode, bool autoRepeat = false) {
    QKeyEvent ev(type, key, mods, nativeScanCode, 0, 0, {}, autoRepeat);
    QApplication::sendEvent(w, &ev);
}

void sendMouse(QWidget *w, QEvent::Type type, Qt::MouseButton btn) {
    QMouseEvent ev(type, QPointF(10, 10), QPointF(10, 10), btn, btn, Qt::NoModifier);
    QApplication::sendEvent(w, &ev);
}

struct MockPtpServer {
    int listenFd            = -1;
    std::uint16_t boundPort = 0;
    std::atomic<bool> stop{false};
    std::mutex mu;
    std::vector<vqt::ptp::Frame> frames;
    std::thread thread;

    MockPtpServer() {
        listenFd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        CHECK(listenFd >= 0);
        sockaddr_in addr{};
        addr.sin_family      = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port        = 0;
        CHECK(::bind(listenFd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
        socklen_t len = sizeof(addr);
        CHECK(::getsockname(listenFd, reinterpret_cast<sockaddr *>(&addr), &len) == 0);
        boundPort = ntohs(addr.sin_port);
        CHECK(::listen(listenFd, 1) == 0);

        thread = std::thread([this] {
            const int fd = ::accept(listenFd, nullptr, nullptr);
            if (fd < 0) {
                return;
            }
            const unsigned char hello[12] = {
                'P', 'T', 'P', 'C', 1, 0, 0x90, 0x01, 0x2C, 0x01, 20, 0,
            };
            CHECK(::write(fd, hello, sizeof(hello)) == static_cast<ssize_t>(sizeof(hello)));
            std::uint8_t buf[vqt::ptp::FrameSize];
            std::size_t have = 0;
            while (!stop.load()) {
                const ssize_t n = ::read(fd, buf + have, sizeof(buf) - have);
                if (n <= 0) {
                    break;
                }
                have += static_cast<std::size_t>(n);
                if (have == sizeof(buf)) {
                    const auto decoded = vqt::ptp::decodeFrame(
                        std::span<const std::uint8_t>(buf, sizeof(buf)), 8000, 6000);
                    const auto *frame = std::get_if<vqt::ptp::Frame>(&decoded);
                    CHECK(frame != nullptr);
                    {
                        std::lock_guard<std::mutex> lock(mu);
                        frames.push_back(*frame);
                    }
                    have = 0;
                }
            }
            ::close(fd);
        });
    }

    ~MockPtpServer() {
        stop.store(true);
        if (listenFd >= 0) {
            ::shutdown(listenFd, SHUT_RDWR);
            ::close(listenFd);
        }
        if (thread.joinable()) {
            thread.join();
        }
    }

    std::uint16_t port() const { return boundPort; }

    std::size_t frameCount() {
        std::lock_guard<std::mutex> lock(mu);
        return frames.size();
    }

    vqt::ptp::Frame frameAt(std::size_t i) {
        std::lock_guard<std::mutex> lock(mu);
        return frames.at(i);
    }

    void pump(std::size_t expectedFrames) {
        const auto deadline = std::chrono::steady_clock::now() + 1s;
        while (frameCount() < expectedFrames && std::chrono::steady_clock::now() < deadline) {
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(1ms);
        }
    }

    void drain() {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(1ms);
        }
    }
};

void testHoverRawTouchpadWithoutFocus() {
    qputenv("VQT_PTP_EVDEV", "0");
    MockPtpServer ptpServer;
    QTemporaryFile cfg;
    CHECK(cfg.open());
    cfg.write(QByteArray("[native]\nport=") + QByteArray::number(ptpServer.port()) + "\n");
    cfg.flush();

    vqt::PtpInput ptp(false, false, cfg.fileName());
    vqt::ptp::RawPadGeometry geom{
        .minX          = 0,
        .maxX          = 3990,
        .resX          = 31,
        .minY          = 0,
        .maxY          = 2578,
        .resY          = 31,
        .ptpWidthMm    = 400.0F,
        .ptpHeightMm   = 300.0F,
        .ptpMaxX       = 8000,
        .ptpMaxY       = 6000,
        .tapSuppressMm = 3.0F,
        .invertScroll  = false,
    };
    vqt::PtpInputTestAccess::attachRawModel(ptp, geom);

    QWidget otherWindow;
    otherWindow.setAttribute(Qt::WA_DontShowOnScreen);
    otherWindow.setGeometry(0, 0, 640, 480);
    otherWindow.show();

    vqt::DisplayWidget widget;
    // Skip paintEvent/FBO creation under QT_QPA_PLATFORM=offscreen (crashes Qt 6.4).
    widget.setAttribute(Qt::WA_DontShowOnScreen);
    widget.setUpdatesEnabled(false);
    widget.setGeometry(640, 0, 640, 480);
    widget.show();
    otherWindow.activateWindow();
    otherWindow.setFocus();
    QCoreApplication::processEvents();
    widget.setPtpInput(&ptp);

    // Cursor outside: raw target inactive, 2-finger input must not leak to guest.
    CHECK(!widget.hasFocus());
    CHECK(!vqt::PtpInputTestAccess::rawTargetActive(ptp));
    vqt::ptp::RawSlotSnapshot slots{};
    slots[0] = vqt::ptp::RawSlot{true, 1, 1500, 1200};
    slots[1] = vqt::ptp::RawSlot{true, 2, 2000, 1200};
    vqt::PtpInputTestAccess::injectRawSync(ptp, slots);
    ptpServer.drain();
    CHECK(ptpServer.frameCount() == 0);

    // Lift fingers before entering so suppression clears.
    slots[0] = {};
    slots[1] = {};
    vqt::PtpInputTestAccess::injectRawSync(ptp, slots);

    // Hover into visible widget WITHOUT keyboard focus (e.g. VS Code keeps focus).
    QEnterEvent enter(QPointF(50, 50), QPointF(50, 50), QPointF(50, 50));
    QApplication::sendEvent(&widget, &enter);
    CHECK(!widget.hasFocus());
    CHECK(vqt::PtpInputTestAccess::rawTargetActive(ptp));

    slots[0] = vqt::ptp::RawSlot{true, 10, 1500, 1200};
    slots[1] = vqt::ptp::RawSlot{true, 11, 2000, 1200};
    vqt::frameEvents.start();
    vqt::PtpInputTestAccess::injectRawSync(ptp, slots);
    slots[0].y += 310;
    slots[1].y += 310;
    vqt::PtpInputTestAccess::injectRawSync(ptp, slots);
    ptpServer.pump(2);
    CHECK(ptpServer.frameCount() == 2);
    CHECK(ptpServer.frameAt(0).contacts[0].tipSwitch && ptpServer.frameAt(1).contacts[0].tipSwitch);
    CHECK(ptpServer.frameAt(1).contacts[0].y - ptpServer.frameAt(0).contacts[0].y == 200);

    // Focus loss while pointer stays inside must NOT kill hover scrolling.
    QFocusEvent focusOut(QEvent::FocusOut, Qt::ActiveWindowFocusReason);
    QApplication::sendEvent(&widget, &focusOut);
    CHECK(vqt::PtpInputTestAccess::rawTargetActive(ptp));
    slots[0].y += 310;
    slots[1].y += 310;
    vqt::PtpInputTestAccess::injectRawSync(ptp, slots);
    ptpServer.pump(3);
    CHECK(ptpServer.frameCount() == 3);
    CHECK(ptpServer.frameAt(2).contacts[0].tipSwitch);
    CHECK(ptpServer.frameAt(2).contacts[0].y - ptpServer.frameAt(1).contacts[0].y == 200);

    std::vector<std::int64_t> travel;
    for (const auto &event : vqt::frameEvents.take(true)) {
        if (std::strcmp(event.name, "evdev-sync") == 0 && event.extra)
            travel.push_back(event.value);
    }
    CHECK(travel == std::vector<std::int64_t>({0, 10000, 10000}));

    // Moving cursor out immediately deactivates and cancels held contacts.
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(&widget, &leave);
    CHECK(!vqt::PtpInputTestAccess::rawTargetActive(ptp));
    ptpServer.pump(5);
    CHECK(ptpServer.frameCount() == 5);
    CHECK(!ptpServer.frameAt(3).contacts[0].confidence &&
          ptpServer.frameAt(3).contacts[0].tipSwitch);
    CHECK(!ptpServer.frameAt(4).contacts[0].confidence &&
          !ptpServer.frameAt(4).contacts[0].tipSwitch);

    // Further motion outside produces zero frames.
    slots[0].y += 310;
    slots[1].y += 310;
    vqt::PtpInputTestAccess::injectRawSync(ptp, slots);
    ptpServer.drain();
    CHECK(ptpServer.frameCount() == 5);

    // Lift, re-enter, touch down, and hide widget -> deactivates and cancels.
    slots[0] = {};
    slots[1] = {};
    vqt::PtpInputTestAccess::injectRawSync(ptp, slots);
    QApplication::sendEvent(&widget, &enter);
    CHECK(vqt::PtpInputTestAccess::rawTargetActive(ptp));
    slots[0] = vqt::ptp::RawSlot{true, 20, 1500, 1200};
    slots[1] = vqt::ptp::RawSlot{true, 21, 2000, 1200};
    vqt::PtpInputTestAccess::injectRawSync(ptp, slots);
    ptpServer.pump(6);
    CHECK(ptpServer.frameCount() == 6);
    widget.hide();
    QCoreApplication::processEvents();
    CHECK(!vqt::PtpInputTestAccess::rawTargetActive(ptp));
    ptpServer.pump(8);
    CHECK(ptpServer.frameCount() == 8);
    CHECK(!ptpServer.frameAt(7).contacts[0].confidence &&
          !ptpServer.frameAt(7).contacts[0].tipSwitch);

    widget.setPtpInput(nullptr);
}

void testRawTouchpadResamplerTimerIntegration() {
    qputenv("VQT_PTP_EVDEV", "0");
    qunsetenv("VQT_PTP_RESAMPLE");
    MockPtpServer ptpServer;
    QTemporaryFile cfg;
    CHECK(cfg.open());
    cfg.write(QByteArray("[native]\nport=") + QByteArray::number(ptpServer.port()) + "\n");
    cfg.flush();

    vqt::PtpInput ptp(false, false, cfg.fileName());
    vqt::ptp::RawPadGeometry geom{
        .minX          = 0,
        .maxX          = 3990,
        .resX          = 31,
        .minY          = 0,
        .maxY          = 2578,
        .resY          = 31,
        .ptpWidthMm    = 400.0F,
        .ptpHeightMm   = 300.0F,
        .ptpMaxX       = 8000,
        .ptpMaxY       = 6000,
        .tapSuppressMm = 3.0F,
        .invertScroll  = false,
    };
    vqt::PtpInputTestAccess::attachRawModel(ptp, geom);
    ptp.setRefreshMilliHz(240000);
    ptp.setRawTargetActive(true);

    // Feed 5 real 143 Hz (~7 ms) samples; timerfd should emit >= 7 total monotonic frames.
    vqt::ptp::RawSlotSnapshot slots{};
    slots[0] = vqt::ptp::RawSlot{true, 10, 1500, 1200};
    slots[1] = vqt::ptp::RawSlot{true, 11, 2000, 1200};
    vqt::PtpInputTestAccess::injectRawSync(ptp, slots);
    for (int i = 0; i < 4; ++i) {
        const auto next = std::chrono::steady_clock::now() + 7ms;
        while (std::chrono::steady_clock::now() < next) {
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(1ms);
        }
        slots[0].y += 310;
        slots[1].y += 310;
        vqt::PtpInputTestAccess::injectRawSync(ptp, slots);
    }
    // Wait for resampler to catch up and disarm cleanly.
    const auto deadline = std::chrono::steady_clock::now() + 500ms;
    while (vqt::PtpInputTestAccess::resampleArmed(ptp) &&
           std::chrono::steady_clock::now() < deadline) {
        QCoreApplication::processEvents();
        std::this_thread::sleep_for(1ms);
    }
    CHECK(!vqt::PtpInputTestAccess::resampleArmed(ptp));
    ptpServer.drain();
    const auto count = ptpServer.frameCount();
    CHECK(count >= 7);
    const auto startY = ptpServer.frameAt(0).contacts[0].y;
    for (std::size_t i = 1; i < count; ++i) {
        CHECK(ptpServer.frameAt(i).contacts[0].y >= ptpServer.frameAt(i - 1).contacts[0].y);
    }
    CHECK(ptpServer.frameAt(count - 1).contacts[0].y == startY + 800);

    // Lift ends gesture with timer disarmed.
    slots[0] = {};
    slots[1] = {};
    vqt::PtpInputTestAccess::injectRawSync(ptp, slots);
    ptpServer.pump(count + 1);
    CHECK(!vqt::PtpInputTestAccess::resampleArmed(ptp));
    CHECK(!ptpServer.frameAt(count).contacts[0].tipSwitch);
}

void testPointerResamplerWidgetIntegration() {
    qunsetenv("VQT_POINTER_RESAMPLE");
    MockQemuPeer peer;
    peer.recordAbsPos = true;
    auto client       = vqt::QemuDbusClientTestAccess::createMainPeer(peer.client);

    vqt::DisplayWidget widget;
    widget.setAttribute(Qt::WA_DontShowOnScreen);
    widget.setUpdatesEnabled(false);
    widget.resize(1000, 1000);
    widget.setQemuClient(client.get());
    widget.setPointerRefreshMilliHz(240000);

    // Send 5 mouse moves at 143 Hz (~7 ms); timerfd should emit >= 7 monotonic SetAbsPosition calls.
    auto sendMove = [&](double x, double y) {
        QMouseEvent ev(QEvent::MouseMove, QPointF(x, y), QPointF(x, y), Qt::NoButton, Qt::NoButton,
                       Qt::NoModifier);
        QApplication::sendEvent(&widget, &ev);
    };
    sendMove(100, 500);
    for (int i = 1; i <= 4; ++i) {
        const auto next = std::chrono::steady_clock::now() + 7ms;
        while (std::chrono::steady_clock::now() < next) {
            QCoreApplication::processEvents();
            g_main_context_iteration(nullptr, FALSE);
            std::this_thread::sleep_for(1ms);
        }
        sendMove(100 + i * 20, 500);
    }
    const auto settleEnd = std::chrono::steady_clock::now() + 40ms;
    while (std::chrono::steady_clock::now() < settleEnd) {
        QCoreApplication::processEvents();
        g_main_context_iteration(nullptr, FALSE);
        std::this_thread::sleep_for(1ms);
    }

    CHECK(peer.calls.size() >= 7);
    for (std::size_t i = 1; i < peer.calls.size(); ++i) {
        CHECK(peer.calls[i].method == "SetAbsPosition");
        CHECK(peer.calls[i].arg >= peer.calls[i - 1].arg);
    }
    CHECK(peer.calls.back().arg == 180);

    // Clicking mid-motion must snap to the exact click coordinate before Press.
    peer.calls.clear();
    sendMove(200, 500);
    std::this_thread::sleep_for(7ms);
    sendMove(240, 500);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(250, 500), QPointF(250, 500),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&widget, &press);
    peer.pump(2);
    peer.drain();
    CHECK(peer.calls.size() == 2);
    CHECK(peer.calls[0].method == "SetAbsPosition" && peer.calls[0].arg == 250);
    CHECK(peer.calls[1].method == "Press" && peer.calls[1].arg == 0);

    widget.setQemuClient(nullptr);
}

} // namespace

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    MockQemuPeer peer;
    auto client = vqt::QemuDbusClientTestAccess::createMainPeer(peer.client);
    vqt::DisplayWidget widget;
    widget.setQemuClient(client.get());

    int toggles = 0;
    widget.setFullscreenToggleHandler([&] { ++toggles; });

    // 1. F11 press + auto-repeat + release must toggle once and never reach Windows.
    sendKey(&widget, QEvent::KeyPress, Qt::Key_F11, Qt::NoModifier, 87 + 8, false);
    sendKey(&widget, QEvent::KeyPress, Qt::Key_F11, Qt::NoModifier, 87 + 8, true);
    sendKey(&widget, QEvent::KeyPress, Qt::Key_F11, Qt::NoModifier, 87 + 8, true);
    sendKey(&widget, QEvent::KeyRelease, Qt::Key_F11, Qt::NoModifier, 87 + 8, false);
    CHECK(toggles == 1);

    // 2. Ctrl+Alt+F press + auto-repeat must toggle once and never leak F.
    const auto ctrlAlt = Qt::ControlModifier | Qt::AltModifier;
    sendKey(&widget, QEvent::KeyPress, Qt::Key_F, ctrlAlt, 33 + 8, false);
    sendKey(&widget, QEvent::KeyPress, Qt::Key_F, ctrlAlt, 33 + 8, true);
    sendKey(&widget, QEvent::KeyRelease, Qt::Key_F, ctrlAlt, 33 + 8, false);
    CHECK(toggles == 2);

    // 3. Normal key press/release still forwards to QEMU.
    sendKey(&widget, QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, 30 + 8, false);
    sendKey(&widget, QEvent::KeyRelease, Qt::Key_A, Qt::NoModifier, 30 + 8, false);
    peer.pump(2);
    peer.drain();
    CHECK(peer.calls.size() == 2);
    CHECK(peer.calls[0].iface == "org.qemu.Display1.Keyboard" && peer.calls[0].method == "Press" &&
          peer.calls[0].arg == 30);
    CHECK(peer.calls[1].iface == "org.qemu.Display1.Keyboard" &&
          peer.calls[1].method == "Release" && peer.calls[1].arg == 30);

    peer.calls.clear();

    // 4. Held mouse buttons stay held across leaveEvent, then release on focusOutEvent.
    sendMouse(&widget, QEvent::MouseButtonPress, Qt::LeftButton);
    sendMouse(&widget, QEvent::MouseButtonPress, Qt::RightButton);
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(&widget, &leave);
    peer.pump(2);
    peer.drain();
    CHECK(peer.calls.size() == 2);
    CHECK(peer.calls[0].method == "Press" && peer.calls[0].arg == 0);
    CHECK(peer.calls[1].method == "Press" && peer.calls[1].arg == 2);

    QFocusEvent focusOut(QEvent::FocusOut, Qt::ActiveWindowFocusReason);
    QApplication::sendEvent(&widget, &focusOut);
    peer.pump(4);
    // Stray release after focus loss must not emit a duplicate Release.
    sendMouse(&widget, QEvent::MouseButtonRelease, Qt::LeftButton);
    peer.drain();
    CHECK(peer.calls.size() == 4);
    CHECK(peer.calls[2].iface == "org.qemu.Display1.Mouse" && peer.calls[2].method == "Release" &&
          peer.calls[2].arg == 0);
    CHECK(peer.calls[3].iface == "org.qemu.Display1.Mouse" && peer.calls[3].method == "Release" &&
          peer.calls[3].arg == 2);

    widget.setQemuClient(nullptr);
    testHoverRawTouchpadWithoutFocus();
    testRawTouchpadResamplerTimerIntegration();
    testPointerResamplerWidgetIntegration();
    return 0;
}

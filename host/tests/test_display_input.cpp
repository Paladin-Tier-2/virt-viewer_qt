#include "display/display_widget.hpp"
#include "vm/dbus_peer.hpp"
#include "vm/qemu_dbus.hpp"
#include "test_support.hpp"

#include <QApplication>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <gio/gio.h>
#include <sys/socket.h>

#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace vqt {
struct QemuDbusClientTestAccess {
  static std::unique_ptr<QemuDbusClient> createMainPeer(GDBusConnection *peer) {
    std::unique_ptr<QemuDbusClient> client(new QemuDbusClient(nullptr));
    client->mainConnection_ = G_DBUS_CONNECTION(g_object_ref(peer));
    client->consolePath_ = "/org/qemu/Display1/Console_0";
    return client;
  }
};
} // namespace vqt

namespace {
using namespace std::chrono_literals;

struct RecordedCall {
  std::string iface;
  std::string method;
  std::uint32_t arg;
};

struct MockQemuPeer {
  GDBusConnection *server = nullptr;
  GDBusConnection *client = nullptr;
  GDBusNodeInfo *node = nullptr;
  guint kbdReg = 0;
  guint mouseReg = 0;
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
      server = g_dbus_connection_new_sync(
          G_IO_STREAM(sStream), "0123456789abcdef0123456789abcdef",
          static_cast<GDBusConnectionFlags>(
              G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_SERVER),
          nullptr, nullptr, &err);
      CHECK(!err && server);
    });
    GError *err = nullptr;
    client = g_dbus_connection_new_sync(
        G_IO_STREAM(cStream), nullptr,
        static_cast<GDBusConnectionFlags>(
            G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT),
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
    node = g_dbus_node_info_new_for_xml(xml, &err);
    CHECK(!err && node);
    static const GDBusInterfaceVTable vtable{
        [](GDBusConnection *, const gchar *, const gchar *, const gchar *iface,
           const gchar *method, GVariant *params,
           GDBusMethodInvocation *inv, gpointer data) {
          auto *self = static_cast<MockQemuPeer *>(data);
          if (std::string(method) == "Press" || std::string(method) == "Release") {
            guint32 value = 0;
            g_variant_get(params, "(u)", &value);
            self->calls.push_back({iface, method, value});
          }
          g_dbus_method_invocation_return_value(inv, nullptr);
        },
        nullptr, nullptr, {}};
    kbdReg = g_dbus_connection_register_object(
        server, "/org/qemu/Display1/Console_0", node->interfaces[0], &vtable,
        this, nullptr, &err);
    CHECK(!err && kbdReg);
    mouseReg = g_dbus_connection_register_object(
        server, "/org/qemu/Display1/Console_0", node->interfaces[1], &vtable,
        this, nullptr, &err);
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
    while (calls.size() < expectedCalls &&
           std::chrono::steady_clock::now() < deadline) {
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
  CHECK(peer.calls[0].iface == "org.qemu.Display1.Keyboard" &&
        peer.calls[0].method == "Press" && peer.calls[0].arg == 30);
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
  CHECK(peer.calls[2].iface == "org.qemu.Display1.Mouse" &&
        peer.calls[2].method == "Release" && peer.calls[2].arg == 0);
  CHECK(peer.calls[3].iface == "org.qemu.Display1.Mouse" &&
        peer.calls[3].method == "Release" && peer.calls[3].arg == 2);

  widget.setQemuClient(nullptr);
  return 0;
}

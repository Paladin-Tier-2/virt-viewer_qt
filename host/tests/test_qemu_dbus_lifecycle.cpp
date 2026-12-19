#include "dbus_peer.hpp"
#include "qemu_dbus.hpp"
#include "test_support.hpp"

#include <gio/gio.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <fcntl.h>

#include <chrono>
#include <iostream>
#include <memory>
#include <thread>
#include <utility>

namespace vqt {
struct QemuDbusClientTestAccess {
  static std::unique_ptr<QemuDbusClient> create(GDBusConnection *peer) {
    return std::unique_ptr<QemuDbusClient>(new QemuDbusClient(peer));
  }
  static void setDimensions(QemuDbusClient &client) {
    client.scanoutWidth_ = 100;
    client.scanoutHeight_ = 100;
  }
  static std::size_t queued(const QemuDbusClient &client) {
    return client.queuedUpdates_.size();
  }
  static std::size_t deferred(const QemuDbusClient &client) {
    return client.deferredMethods_.size();
  }
};
}

namespace {
using namespace std::chrono_literals;

GSocketConnection *stream(int fd) {
  GSocket *socket = g_socket_new_from_fd(fd, nullptr);
  CHECK(socket);
  auto *connection = g_socket_connection_factory_create_connection(socket);
  g_object_unref(socket);
  return connection;
}

template <typename Predicate>
void waitFor(Predicate ready) {
  const auto deadline = std::chrono::steady_clock::now() + 2s;
  while (!ready() && std::chrono::steady_clock::now() < deadline) {
    g_main_context_iteration(nullptr, FALSE);
    std::this_thread::sleep_for(1ms);
  }
  CHECK(ready());
}

struct Reply {
  bool done = false;
  bool success = false;
};

void send(GDBusConnection *peer, const char *method, GVariant *parameters,
          Reply &reply) {
  g_dbus_connection_call(peer, nullptr, "/org/qemu/Display1/Listener",
      "org.qemu.Display1.Listener", method, parameters, G_VARIANT_TYPE_UNIT,
      G_DBUS_CALL_FLAGS_NONE, 4000, nullptr,
      [](GObject *object, GAsyncResult *result, gpointer data) {
        auto &reply = *static_cast<Reply *>(data);
        GError *error = nullptr;
        auto *value = g_dbus_connection_call_finish(
            G_DBUS_CONNECTION(object), result, &error);
        reply.success = value != nullptr;
        reply.done = true;
        if (value) {
          g_variant_unref(value);
        }
        g_clear_error(&error);
      }, &reply);
}

void update(GDBusConnection *peer, Reply &reply) {
  send(peer, "UpdateDMABUF", g_variant_new("(iiii)", 0, 0, 100, 100), reply);
}

void testLifecycle() {
  int sockets[2];
  CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
  GDBusConnection *server = nullptr;
  std::thread authenticate([&] {
    auto *connection = stream(sockets[1]);
    gchar *guid = g_dbus_generate_guid();
    server = g_dbus_connection_new_sync(G_IO_STREAM(connection), guid,
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_SERVER, nullptr, nullptr, nullptr);
    g_free(guid);
    g_object_unref(connection);
  });
  auto *connection = stream(sockets[0]);
  auto *peer = vqt::newQemuListenerPeerClient(G_IO_STREAM(connection), nullptr);
  g_object_unref(connection);
  authenticate.join();
  CHECK(server && peer);
  g_dbus_connection_set_exit_on_close(server, FALSE);
  g_dbus_connection_set_exit_on_close(peer, FALSE);
  std::unique_ptr<GDBusConnection, decltype(&g_object_unref)>
      serverOwner(server, &g_object_unref), peerOwner(peer, &g_object_unref);

  vqt::UniqueFd signal(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
  CHECK(signal);
  vqt::UniqueFd batchSignal(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
  CHECK(batchSignal);
  int captures = 0;
  int disables = 0;
  bool closeReady = false;
  Reply first, left, right, obsolete, disable, last, duringClose;
  auto client = vqt::QemuDbusClientTestAccess::create(peer);
  vqt::QemuDisplayCallbacks callbacks;
  callbacks.updateDmaBuf = [&](const vqt::FrameDamage &damage) {
    ++captures;
    if (captures == 2) {
      CHECK(damage.id == 2 && damage.count == 2 && !damage.full);
      CHECK(damage.x == 10 && damage.y == 20);
      CHECK(damage.width == 60 && damage.height == 30);
    } else {
      CHECK(damage.count == 1 && damage.full);
    }
    const int fd = captures == 2 ? batchSignal.get() : signal.get();
    vqt::UniqueFd fence(fcntl(fd, F_DUPFD_CLOEXEC, 0));
    CHECK(fence);
    return fence;
  };
  callbacks.disable = [&] { ++disables; };
  client->startListening(std::move(callbacks));

  try {
    vqt::QemuDbusClientTestAccess::setDimensions(*client);
    update(server, first);
    waitFor([&] { return captures == 1; });
    CHECK(!first.done);
    send(server, "UpdateDMABUF", g_variant_new("(iiii)", 10, 20, 20, 20), left);
    send(server, "UpdateDMABUF", g_variant_new("(iiii)", 50, 30, 20, 20), right);
    waitFor([&] { return vqt::QemuDbusClientTestAccess::queued(*client) == 2; });
    CHECK(eventfd_write(signal.get(), 1) == 0);
    waitFor([&] { return first.done && captures == 2; });
    CHECK(first.success && !left.done && !right.done);
    eventfd_t counter;
    CHECK(eventfd_read(signal.get(), &counter) == 0);

    update(server, obsolete);
    send(server, "Disable", nullptr, disable);
    waitFor([&] {
      return vqt::QemuDbusClientTestAccess::queued(*client) == 1 &&
             vqt::QemuDbusClientTestAccess::deferred(*client) == 1;
    });
    CHECK(captures == 2 && disables == 0);
    CHECK(!left.done && !right.done && !obsolete.done && !disable.done);

    CHECK(eventfd_write(batchSignal.get(), 1) == 0);
    waitFor([&] { return left.done && right.done && obsolete.done && disable.done; });
    CHECK(left.success && right.success && obsolete.success && disable.success);
    CHECK(captures == 2 && disables == 1);

    update(server, last);
    waitFor([&] { return captures == 3; });
    CHECK(!client->prepareClose([&] { closeReady = true; }));
    update(server, duringClose);
    waitFor([&] {
      return vqt::QemuDbusClientTestAccess::deferred(*client) == 1;
    });
    CHECK(!closeReady && !last.done && !duringClose.done && captures == 3);
    CHECK(eventfd_write(signal.get(), 1) == 0);
    waitFor([&] { return closeReady && last.done && duringClose.done; });
    CHECK(last.success && duringClose.success && captures == 3);
    CHECK(client->prepareClose({}));
  } catch (...) {
    // Do not leave a synthetic fence unsignalled on a test failure.
    eventfd_write(signal.get(), 1);
    eventfd_write(batchSignal.get(), 1);
    throw;
  }
}
}

int main() {
  try {
    testLifecycle();
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}

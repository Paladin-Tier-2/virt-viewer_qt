#include "display/frame_trace.hpp"
#include "test_support.hpp"
#include "vm/dbus_peer.hpp"
#include "vm/qemu_dbus.hpp"

#include <fcntl.h>
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <libdrm/drm_fourcc.h>
#include <sys/eventfd.h>
#include <sys/socket.h>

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

    static std::unique_ptr<QemuDbusClient> createMain(GDBusConnection *mainPeer) {
        std::unique_ptr<QemuDbusClient> client(new QemuDbusClient(nullptr));
        client->mainConnection_ = G_DBUS_CONNECTION(g_object_ref(mainPeer));
        return client;
    }

    static void setDimensions(QemuDbusClient &client) {
        client.scanoutWidth_  = 100;
        client.scanoutHeight_ = 100;
    }

    static std::size_t queued(const QemuDbusClient &client) { return client.queuedUpdates_.size(); }

    static std::size_t deferred(const QemuDbusClient &client) {
        return client.deferredMethods_.size();
    }
};
} // namespace vqt

namespace {
using namespace std::chrono_literals;

GSocketConnection *stream(int fd) {
    GSocket *socket = g_socket_new_from_fd(fd, nullptr);
    CHECK(socket);
    auto *connection = g_socket_connection_factory_create_connection(socket);
    g_object_unref(socket);
    return connection;
}

template <typename Predicate> void waitFor(Predicate ready, GMainContext *context = nullptr) {
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!ready() && std::chrono::steady_clock::now() < deadline) {
        g_main_context_iteration(context, FALSE);
        std::this_thread::sleep_for(1ms);
    }
    CHECK(ready());
}

struct Reply {
    bool done    = false;
    bool success = false;
};

void send(GDBusConnection *peer, const char *method, GVariant *parameters, Reply &reply) {
    g_dbus_connection_call(peer, nullptr, "/org/qemu/Display1/Listener",
                           "org.qemu.Display1.Listener", method, parameters, G_VARIANT_TYPE_UNIT,
                           G_DBUS_CALL_FLAGS_NONE, 4000, nullptr,
                           [](GObject *object, GAsyncResult *result, gpointer data) {
        auto &reply   = *static_cast<Reply *>(data);
        GError *error = nullptr;
        auto *value   = g_dbus_connection_call_finish(G_DBUS_CONNECTION(object), result, &error);
        reply.success = value != nullptr;
        reply.done    = true;
        if (value) {
            g_variant_unref(value);
        }
        g_clear_error(&error);
    }, &reply);
}

void update(GDBusConnection *peer, Reply &reply) {
    send(peer, "UpdateDMABUF", g_variant_new("(iiii)", 0, 0, 100, 100), reply);
}

template <class Test> void withListener(Test test) {
    int sockets[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
    GDBusConnection *server = nullptr;
    std::thread authenticate([&] {
        auto *connection = stream(sockets[1]);
        gchar *guid      = g_dbus_generate_guid();
        server = g_dbus_connection_new_sync(G_IO_STREAM(connection), guid,
                                            G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_SERVER, nullptr,
                                            nullptr, nullptr);
        g_free(guid);
        g_object_unref(connection);
    });
    auto *connection = stream(sockets[0]);
    auto *peer       = vqt::newQemuListenerPeerClient(G_IO_STREAM(connection), nullptr);
    g_object_unref(connection);
    authenticate.join();
    CHECK(server && peer);
    g_dbus_connection_set_exit_on_close(server, FALSE);
    g_dbus_connection_set_exit_on_close(peer, FALSE);
    std::unique_ptr<GDBusConnection, decltype(&g_object_unref)> serverOwner(server,
                                                                            &g_object_unref),
        peerOwner(peer, &g_object_unref);

    test(server, peer);
}

struct PoolReply {
    std::unique_ptr<GVariant, decltype(&g_variant_unref)> value{nullptr, &g_variant_unref};
    bool done = false;
};

void poolCall(GDBusConnection *peer, const char *method, GVariant *args, PoolReply &reply,
              GUnixFDList *fds = nullptr) {
    g_dbus_connection_call_with_unix_fd_list(
        peer, nullptr, "/org/qemu/Display1/Listener", vqt::DmaBuf3Interface, method, args, nullptr,
        G_DBUS_CALL_FLAGS_NONE, 4000, fds, nullptr,
        [](GObject *object, GAsyncResult *result, gpointer data) {
        auto &reply   = *static_cast<PoolReply *>(data);
        GError *error = nullptr;
        reply.value.reset(g_dbus_connection_call_with_unix_fd_list_finish(G_DBUS_CONNECTION(object),
                                                                          nullptr, result, &error));
        reply.done = true;
        g_clear_error(&error);
    }, &reply);
}

void testPool(GDBusConnection *server, GDBusConnection *peer) {
    constexpr guint64 first = 0x100000008, serial = 0x200000007;
    constexpr guint32 rgb      = DRM_FORMAT_XRGB8888;
    constexpr guint64 implicit = DRM_FORMAT_MOD_INVALID;
    vqt::UniqueFd signal(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    CHECK(signal);
    int adds = 0, drops = 0;
    std::vector<vqt::FrameDamage> frames;
    vqt::QemuDisplayCallbacks cb;
    cb.pool.formats = [] { return std::vector<vqt::DmaBufFormat>{{rgb, implicit}}; };
    cb.pool.add     = [&](uint64_t id, vqt::UniqueFd fd, const vqt::DmaBufLayout &layout) {
        CHECK(fd && layout.width == 100 && layout.height == 100);
        CHECK(layout.stride == 400 && layout.offset == 16 && !layout.y0Top);
        if (id == 99) return false;
        ++adds;
        return true;
    };
    cb.pool.remove  = [&](uint64_t) { ++drops; };
    cb.updateDmaBuf = [&](const vqt::FrameDamage &damage) {
        frames.push_back(damage);
        if (frames.size() == 1) return vqt::UniqueFd(fcntl(signal.get(), F_DUPFD_CLOEXEC, 0));
        return vqt::UniqueFd{};
    };
    auto client = vqt::QemuDbusClientTestAccess::create(peer);
    client->startListening(std::move(cb));
    PoolReply capabilities;
    poolCall(server, "GetCapabilities", nullptr, capabilities);
    waitFor([&] { return capabilities.done; });
    CHECK(capabilities.value);
    CHECK(g_variant_is_of_type(capabilities.value.get(), G_VARIANT_TYPE("(uua(utu)a{sv})")));

    std::unique_ptr<GUnixFDList, decltype(&g_object_unref)> fds(g_unix_fd_list_new(),
                                                                &g_object_unref);
    CHECK(g_unix_fd_list_append(fds.get(), signal.get(), nullptr) == 0);
    auto add = [&](guint64 id, guint32 stride = 400, gint index = 0,
                   guint64 modifier = DRM_FORMAT_MOD_INVALID, guint32 crop = 0) {
        GVariantBuilder planes, offsets, strides, metadata;
        g_variant_builder_init(&planes, G_VARIANT_TYPE("ah"));
        g_variant_builder_add(&planes, "h", index);
        g_variant_builder_init(&offsets, G_VARIANT_TYPE("au"));
        g_variant_builder_add(&offsets, "u", 16u);
        g_variant_builder_init(&strides, G_VARIANT_TYPE("au"));
        g_variant_builder_add(&strides, "u", stride);
        g_variant_builder_init(&metadata, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&metadata, "{sv}", "source-x", g_variant_new_uint32(crop));
        auto *args = g_variant_new("(tahauauutuua{sv})", id, &planes, &offsets, &strides, rgb,
                                   modifier, 100u, 100u, &metadata);
        PoolReply reply;
        poolCall(server, "RegisterBuffer", args, reply, fds.get());
        waitFor([&] { return reply.done; });
        CHECK(reply.value);
        guint status;
        g_variant_get_child(reply.value.get(), 0, "u", &status);
        return status;
    };
    CHECK(add(0) == 1);
    CHECK(add(1, 399) == 1);
    CHECK(add(1, 400, 2) == 1);
    CHECK(add(1, 400, 0, 7) == 2);
    CHECK(add(1, 400, 0, implicit, 1) == 2);
    CHECK(add(99) == 5);
    CHECK(add(first) == 0);
    CHECK(add(first) == 4);
    CHECK(adds == 1 && frames.empty());

    using Released = std::vector<std::pair<guint64, guint64>>;
    Released released;
    auto subscription = g_dbus_connection_signal_subscribe(
        server, nullptr, vqt::DmaBuf3Interface, "Release", nullptr, nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE,
        [](GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *,
           GVariant *args, gpointer data) {
        guint64 buffer, frame;
        g_variant_get_child(args, 0, "t", &buffer);
        g_variant_get_child(args, 1, "t", &frame);
        static_cast<Released *>(data)->emplace_back(buffer, frame);
    },
        &released, nullptr);
    auto present = [&](PoolReply &reply, guint64 id, guint64 seq, bool damage,
                       bool acquire = false) {
        GVariantBuilder rects, fences;
        g_variant_builder_init(&rects, G_VARIANT_TYPE("a(uuuu)"));
        g_variant_builder_init(&fences, G_VARIANT_TYPE("ah"));
        if (damage) {
            g_variant_builder_add(&rects, "(uuuu)", 3u, 4u, 5u, 6u);
            g_variant_builder_add(&rects, "(uuuu)", 4u, 5u, 8u, 9u);
        }
        if (acquire) g_variant_builder_add(&fences, "h", 0);
        poolCall(server, "Present", g_variant_new("(tta(uuuu)ah)", id, seq, &rects, &fences), reply,
                 acquire ? fds.get() : nullptr);
    };
    PoolReply missing, invalid, fenced, next, removed, stale;
    present(missing, first + 1, serial, false);
    present(invalid, first, serial, false, true);
    waitFor([&] { return missing.done && invalid.done; });
    CHECK(!missing.value && !invalid.value && frames.empty());
    try {
        // Run QEMU's reply callback on a separate context so the viewer
        // main loop can stay completely stopped during a simulated swap.
        std::unique_ptr<GMainContext, decltype(&g_main_context_unref)> remote(
            g_main_context_new(), &g_main_context_unref);
        g_main_context_push_thread_default(remote.get());
        present(fenced, first, serial, true);
        g_main_context_pop_thread_default(remote.get());
        waitFor([&] { return frames.size() == 1; });
        CHECK(frames[0].bufferId == first && frames[0].count == 2);
        CHECK(frames[0].x == 3 && frames[0].y == 4);
        CHECK(frames[0].width == 9 && frames[0].height == 10);
        present(next, first, serial + 1, false);
        poolCall(server, "UnregisterBuffer", g_variant_new("(t)", first), removed);
        waitFor([&] { return vqt::QemuDbusClientTestAccess::deferred(*client) == 2; });
        CHECK(released.empty() && drops == 0);
        CHECK(!fenced.done && !next.done && !removed.done);
        CHECK(eventfd_write(signal.get(), 1) == 0);
        waitFor([&] { return fenced.done; }, remote.get());
        CHECK(fenced.value && frames.size() == 1 && drops == 0);
        waitFor([&] { return removed.done && released.size() == 2 && next.done; });
        CHECK(fenced.value && next.value && removed.value);
        CHECK((released == Released{{first, serial}, {first, serial + 1}}));
        CHECK(frames.size() == 2 && frames[1].full);
        CHECK(drops == 1);
    } catch (...) {
        eventfd_write(signal.get(), 1);
        throw;
    }
    g_dbus_connection_signal_unsubscribe(server, subscription);
    present(stale, first, serial + 2, false);
    waitFor([&] { return stale.done; });
    CHECK(!stale.value && frames.size() == 2);
    for (unsigned i = 1; i <= 8; ++i)
        CHECK(add(i) == 0);
    CHECK(add(9) == 3);
    PoolReply disable;
    poolCall(server, "Disable", nullptr, disable);
    waitFor([&] { return disable.done; });
    CHECK(disable.value && drops == 9);
    CHECK(add(1) == 0);
}

void testLifecycle(GDBusConnection *server, GDBusConnection *peer) {
    vqt::UniqueFd signal(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    CHECK(signal);
    vqt::UniqueFd batchSignal(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    CHECK(batchSignal);
    int captures    = 0;
    int disables    = 0;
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
        waitFor([&] { return vqt::QemuDbusClientTestAccess::deferred(*client) == 1; });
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

void testExitWithRead(GDBusConnection *server, GDBusConnection *peer) {
    auto client = vqt::QemuDbusClientTestAccess::create(peer);
    vqt::QemuDbusClientTestAccess::setDimensions(*client);
    vqt::UniqueFd signal(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    CHECK(signal);
    bool captured = false;
    vqt::QemuDisplayCallbacks cb;
    cb.updateDmaBuf = [&](const vqt::FrameDamage &) {
        captured = true;
        return vqt::UniqueFd(fcntl(signal.get(), F_DUPFD_CLOEXEC, 0));
    };
    client->startListening(std::move(cb));
    Reply reply;
    update(server, reply);
    waitFor([&] { return captured; });
    CHECK(eventfd_write(signal.get(), 1) == 0);
    // Teardown must drain the read without needing a GUI event, then
    // tolerate the completion callback arriving after destruction.
    client.reset();
    waitFor([&] { return reply.done; });
    CHECK(reply.success);
}

void testOpenChardev() {
    int sockets[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
    GDBusConnection *server = nullptr;
    GDBusConnection *client = nullptr;
    GMainContext *serverCtx = g_main_context_new();
    GMainLoop *serverLoop   = g_main_loop_new(serverCtx, FALSE);
    vqt::UniqueFd registeredFd;

    static constexpr char objectManagerXml[] = R"(
      <node>
        <interface name='org.freedesktop.DBus.ObjectManager'>
          <method name='GetManagedObjects'>
            <arg type='a{oa{sa{sv}}}' name='objects' direction='out'/>
          </method>
        </interface>
        <interface name='org.qemu.Display1.Chardev'>
          <method name='Register'>
            <arg type='h' name='stream' direction='in'/>
          </method>
        </interface>
      </node>)";
    GError *nodeError                        = nullptr;
    GDBusNodeInfo *node = g_dbus_node_info_new_for_xml(objectManagerXml, &nodeError);
    CHECK(node && !nodeError);

    static const GDBusInterfaceVTable objMgrVTable{
        [](GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *method,
           GVariant *, GDBusMethodInvocation *inv, gpointer) {
        CHECK(g_str_equal(method, "GetManagedObjects"));
        GVariantBuilder objects;
        g_variant_builder_init(&objects, G_VARIANT_TYPE("a{oa{sa{sv}}}"));
        GVariantBuilder ifaces;
        g_variant_builder_init(&ifaces, G_VARIANT_TYPE("a{sa{sv}}"));
        GVariantBuilder props;
        g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&props, "{sv}", "Name", g_variant_new_string("org.local.touchpad.0"));
        g_variant_builder_add(&ifaces, "{sa{sv}}", "org.qemu.Display1.Chardev", &props);
        g_variant_builder_add(&objects, "{oa{sa{sv}}}", "/org/qemu/Display1/Chardev_charchannel0",
                              &ifaces);
        g_dbus_method_invocation_return_value(inv, g_variant_new("(a{oa{sa{sv}}})", &objects));
    },
        nullptr,
        nullptr,
        {}};

    static const GDBusInterfaceVTable chardevVTable{
        [](GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *method,
           GVariant *params, GDBusMethodInvocation *inv, gpointer data) {
        CHECK(g_str_equal(method, "Register"));
        gint handle = -1;
        g_variant_get(params, "(h)", &handle);
        auto *fds = g_dbus_message_get_unix_fd_list(g_dbus_method_invocation_get_message(inv));
        CHECK(fds != nullptr);
        GError *err = nullptr;
        auto *out   = static_cast<vqt::UniqueFd *>(data);
        out->reset(g_unix_fd_list_get(fds, handle, &err));
        CHECK(*out && !err);
        g_dbus_method_invocation_return_value(inv, nullptr);
    },
        nullptr,
        nullptr,
        {}};

    guint objMgrReg  = 0;
    guint chardevReg = 0;
    std::thread serverThread([&] {
        g_main_context_push_thread_default(serverCtx);
        auto *conn  = stream(sockets[1]);
        gchar *guid = g_dbus_generate_guid();
        server      = g_dbus_connection_new_sync(
            G_IO_STREAM(conn), guid,
            static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_SERVER |
                                              G_DBUS_CONNECTION_FLAGS_DELAY_MESSAGE_PROCESSING),
            nullptr, nullptr, nullptr);
        g_free(guid);
        g_object_unref(conn);
        CHECK(server);
        g_dbus_connection_set_exit_on_close(server, FALSE);
        objMgrReg =
            g_dbus_connection_register_object(server, "/org/qemu/Display1", node->interfaces[0],
                                              &objMgrVTable, nullptr, nullptr, nullptr);
        chardevReg = g_dbus_connection_register_object(
            server, "/org/qemu/Display1/Chardev_charchannel0", node->interfaces[1], &chardevVTable,
            &registeredFd, nullptr, nullptr);
        CHECK(objMgrReg && chardevReg);
        g_dbus_connection_start_message_processing(server);
        g_main_loop_run(serverLoop);
        g_dbus_connection_unregister_object(server, chardevReg);
        g_dbus_connection_unregister_object(server, objMgrReg);
        g_dbus_connection_close_sync(server, nullptr, nullptr);
        g_object_unref(server);
        g_main_context_pop_thread_default(serverCtx);
    });

    auto *clientConn = stream(sockets[0]);
    client = g_dbus_connection_new_sync(G_IO_STREAM(clientConn), nullptr,
                                        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT, nullptr,
                                        nullptr, nullptr);
    g_object_unref(clientConn);
    CHECK(client);
    g_dbus_connection_set_exit_on_close(client, FALSE);

    {
        auto dbusClient = vqt::QemuDbusClientTestAccess::createMain(client);
        CHECK(!dbusClient->openChardev("org.local.nonexistent"));

        auto localFd = dbusClient->openChardev("org.local.touchpad.0");
        CHECK(localFd && registeredFd);

        const char ping[] = "ping";
        CHECK(::write(localFd.get(), ping, 4) == 4);
        char buf[5]{};
        CHECK(::read(registeredFd.get(), buf, 4) == 4);
        CHECK(std::string(buf, 4) == "ping");

        const char pong[] = "pong";
        CHECK(::write(registeredFd.get(), pong, 4) == 4);
        CHECK(::read(localFd.get(), buf, 4) == 4);
        CHECK(std::string(buf, 4) == "pong");
    }

    g_dbus_connection_close_sync(client, nullptr, nullptr);
    g_object_unref(client);
    g_main_loop_quit(serverLoop);
    serverThread.join();
    g_main_loop_unref(serverLoop);
    g_main_context_unref(serverCtx);
    g_dbus_node_info_unref(node);
}
} // namespace

int main() {
    try {
        g_setenv("VQT_DMABUF3", "1", TRUE);
        withListener(testLifecycle);
        vqt::frameEvents.start();
        withListener(testPool);
        const auto batch = vqt::frameEvents.take(true);
        bool workerReply = false, callback = false;
        for (const auto &event : batch) {
            if (g_str_equal(event.name, "reply") && event.frame == 1 && event.value)
                workerReply = true;
            if (g_str_equal(event.name, "received") && event.extra)
                callback = true;
        }
        CHECK(workerReply && callback);
        CHECK(!vqt::frameEvents.enabled());
        withListener(testExitWithRead);
        testOpenChardev();
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

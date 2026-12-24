#include "vm/qemu_dbus.hpp"
#include "display/frame_trace.hpp"
#include "display/scanout.hpp"
#include "vm/dbus_peer.hpp"

#include <cerrno>
#include <gio/gunixfdlist.h>
#include <poll.h>

#include <chrono>
#include <exception>
#include <memory>
#include <semaphore>
#include <stdexcept>
#include <utility>

namespace vqt {

namespace {

constexpr int FencePollTimeoutMs        = 1000;
constexpr char ListenerPath[]           = "/org/qemu/Display1/Listener";
constexpr char ListenerInterface[]      = "org.qemu.Display1.Listener";
constexpr std::uint64_t MaxCursorBuffer = 16ULL * 1024ULL * 1024ULL;

constexpr char ListenerXml[] = R"xml(
<node>
  <interface name='org.qemu.Display1.Listener'>
    <property name='Interfaces' type='as' access='read'/>
    <method name='Scanout'>
      <arg type='u' direction='in'/><arg type='u' direction='in'/>
      <arg type='u' direction='in'/><arg type='u' direction='in'/>
      <arg type='ay' direction='in'/>
    </method>
    <method name='Update'>
      <arg type='i' direction='in'/><arg type='i' direction='in'/>
      <arg type='i' direction='in'/><arg type='i' direction='in'/>
      <arg type='u' direction='in'/><arg type='u' direction='in'/>
      <arg type='ay' direction='in'/>
    </method>
    <method name='ScanoutDMABUF'>
      <arg type='h' direction='in'/><arg type='u' direction='in'/>
      <arg type='u' direction='in'/><arg type='u' direction='in'/>
      <arg type='u' direction='in'/><arg type='t' direction='in'/>
      <arg type='b' direction='in'/>
    </method>
    <method name='UpdateDMABUF'>
      <arg type='i' direction='in'/><arg type='i' direction='in'/>
      <arg type='i' direction='in'/><arg type='i' direction='in'/>
    </method>
    <method name='Disable'/>
    <method name='MouseSet'>
      <arg type='i' direction='in'/><arg type='i' direction='in'/>
      <arg type='i' direction='in'/>
    </method>
    <method name='CursorDefine'>
      <arg type='i' direction='in'/><arg type='i' direction='in'/>
      <arg type='i' direction='in'/><arg type='i' direction='in'/>
      <arg type='ay' direction='in'/>
    </method>
  </interface>
  <interface name='org.qemu.Display1.Listener.Unix.DMABUF3'>
    <method name='GetCapabilities'>
      <arg type='u' direction='out'/><arg type='u' direction='out'/>
      <arg type='a(utu)' direction='out'/><arg type='a{sv}' direction='out'/>
    </method>
    <method name='RegisterBuffer'>
      <arg type='t'/><arg type='ah'/><arg type='au'/><arg type='au'/>
      <arg type='u'/><arg type='t'/><arg type='u'/><arg type='u'/>
      <arg type='a{sv}'/>
      <arg type='u' direction='out'/><arg type='s' direction='out'/>
    </method>
    <method name='Present'>
      <arg type='t'/><arg type='t'/><arg type='a(uuuu)'/><arg type='ah'/>
    </method>
    <method name='UnregisterBuffer'><arg type='t'/></method>
    <method name='Disable'/>
    <signal name='Release'><arg type='t'/><arg type='t'/><arg type='ah'/></signal>
  </interface>
</node>
)xml";

wire::Bytes copyByteArray(GVariant *array) {
    gsize length     = 0;
    const auto *data = static_cast<const std::uint8_t *>(
        g_variant_get_fixed_array(array, &length, sizeof(std::uint8_t)));
    if (length == 0) {
        return {};
    }
    return {data, data + length};
}

std::size_t byteArraySize(GVariant *array) {
    gsize length = 0;
    g_variant_get_fixed_array(array, &length, sizeof(std::uint8_t));
    return static_cast<std::size_t>(length);
}

void returnInvalidArguments(GDBusMethodInvocation *invocation, const char *message) {
    g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR,
                                                  G_DBUS_ERROR_INVALID_ARGS, message);
}

void replyEmpty(GDBusMethodInvocation *invocation) {
    g_dbus_method_invocation_return_value(invocation, g_variant_new("()"));
}

} // namespace

// GIO dispatches registered object callbacks on the registering thread's
// main context. Keep processing delayed until the GUI owns the listener.
void QemuDbusClient::startListening(QemuDisplayCallbacks callbacks) {
    callbacks_    = std::move(callbacks);
    GError *error = nullptr;
    listenerNode_ = g_dbus_node_info_new_for_xml(ListenerXml, &error);
    if (listenerNode_ == nullptr) {
        throwGError("Parsing listener D-Bus interface", error);
    }
    GDBusInterfaceInfo *listenerInterface =
        g_dbus_node_info_lookup_interface(listenerNode_, ListenerInterface);
    static const GDBusInterfaceVTable listenerVTable{
        &QemuDbusClient::handleMethodCall,
        [](GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *, GError **,
           gpointer data) -> GVariant * {
        auto *client        = static_cast<QemuDbusClient *>(data);
        const char *names[] = {DmaBuf3Interface};
        return g_variant_new_strv(names, client->poolRegistration_ ? 1 : 0);
    },
        nullptr,
        {nullptr},
    };
    listenerRegistration_ =
        g_dbus_connection_register_object(listenerConnection_, ListenerPath, listenerInterface,
                                          &listenerVTable, this, nullptr, &error);
    if (listenerRegistration_ == 0) {
        throwGError("Registering listener D-Bus object", error);
    }
    if (callbacks_.pool.formats && callbacks_.pool.add && callbacks_.pool.remove &&
        callbacks_.updateDmaBuf && g_strcmp0(g_getenv("VQT_DMABUF3"), "0") != 0) {
        poolRegistration_ = g_dbus_connection_register_object(
            listenerConnection_, ListenerPath,
            g_dbus_node_info_lookup_interface(listenerNode_, DmaBuf3Interface), &listenerVTable,
            this, nullptr, &error);
        if (!poolRegistration_) throwGError("Registering DMABUF3 listener", error);
    }
    g_dbus_connection_start_message_processing(listenerConnection_);
    g_message("Registered QEMU display listener on %s", ListenerPath);
}

void QemuDbusClient::replyAll(const Replies &replies, const char *error) {
    for (auto *reply : replies) {
        const auto *method = g_dbus_method_invocation_get_method_name(reply);
        if (g_str_equal(method, "Present")) releaseBuffer(reply);
        if (error) {
            g_dbus_method_invocation_return_error_literal(reply, G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
                                                          error);
        } else if (g_str_equal(method, "RegisterBuffer")) {
            g_dbus_method_invocation_return_value(reply,
                                                  g_variant_new("(us)", 6u, "Viewer closing"));
        } else {
            g_dbus_method_invocation_return_value(reply, nullptr);
        }
    }
}

void QemuDbusClient::discardQueuedUpdates(const char *error) {
    cancelCapture();
    replyAll(queuedUpdates_, error);
    queuedUpdates_.clear();
    damage_ = {};
}

// Only discard outstanding methods after any submitted GPU read has finished.
void QemuDbusClient::discardOutstandingMethods(const char *error) {
    discardQueuedUpdates(error);
    replyAll(deferredMethods_, error);
    deferredMethods_.clear();
}

bool QemuDbusClient::prepareClose(std::function<void()> ready) {
    closing_ = true;
    cancelCapture();
    if (pendingRead_) {
        closeReady_ = std::move(ready);
        return false;
    }
    discardOutstandingMethods();
    return true;
}

void QemuDbusClient::finishFence() {
    pendingRead_ = nullptr;
    if (closing_) {
        discardOutstandingMethods();
        auto ready = std::exchange(closeReady_, std::function<void()>{});
        if (ready) {
            ready();
        }
        return;
    }

    // Replay transitions and later methods in wire order, after the old
    // framebuffer is no longer being sampled.
    auto deferred = std::exchange(deferredMethods_, Replies{});
    for (auto *invocation : deferred) {
        dispatchInvocation(invocation);
    }
    if (!queuedUpdates_.empty() && !captureSource_ && !pendingRead_) {
        captureUpdates();
    }
}

// QEMU holds the renderer until the method reply. Wait for the snapshot
// fence independently of Qt composition, which can occupy the GUI thread
// through the next swap. Only the listener context touches the client.
struct QemuDbusClient::PendingRead {
    QemuDbusClient *client;
    Replies replies;
    UniqueFd fence;
    std::uint64_t frame;
    std::binary_semaphore sent{0};

    void reply(bool success) {
        traceFrame(frame, "reply", success, replies.size());
        fence.reset();
        replyAll(replies, success ? nullptr : "DMA-BUF GPU fence failed");
    }

    static void wait(GTask *task, gpointer, gpointer data, GCancellable *) {
        auto &read = *static_cast<PendingRead *>(data);
        pollfd fd{read.fence.get(), POLLIN, 0};
        int result;
        do {
            result = poll(&fd, 1, -1);
        } while (result < 0 && errno == EINTR);
        read.reply(result > 0 && fd.revents == POLLIN);
        read.sent.release();
        g_task_return_boolean(task, TRUE);
    }
};

void QemuDbusClient::captureUpdates() {
    cancelCapture();
    auto read    = std::make_unique<PendingRead>();
    read->client = this;
    read->replies.swap(queuedUpdates_);
    read->frame = damage_.id;
    traceFrame(read->frame, "capture", damage_.count, damage_.full);
    try {
        read->fence = callbacks_.updateDmaBuf(std::exchange(damage_, {}));
    } catch (const std::exception &error) {
        replyAll(read->replies, error.what());
        return;
    }
    if (!read->fence) {
        read->reply(true);
        return;
    }

    // One outstanding read per listener. Later scanout changes and close
    // callbacks still run on the GUI thread, in their original wire order.
    auto *task   = g_task_new(nullptr, nullptr, [](GObject *, GAsyncResult *result, gpointer) {
        auto *read = static_cast<PendingRead *>(g_task_get_task_data(G_TASK(result)));
        if (read->client) read->client->finishFence();
    }, nullptr);
    pendingRead_ = read.release();
    g_task_set_task_data(task, pendingRead_,
                         [](gpointer data) { delete static_cast<PendingRead *>(data); });
    g_task_run_in_thread(task, PendingRead::wait);
    g_object_unref(task);
}

void QemuDbusClient::drainRead() noexcept {
    if (!pendingRead_) return;
    // The event loop may already have stopped. Disconnect the continuation
    // and wait only for the worker, never for a GUI callback.
    auto *read   = std::exchange(pendingRead_, nullptr);
    read->client = nullptr;
    while (!read->sent.try_acquire_for(std::chrono::milliseconds(FencePollTimeoutMs))) {
        g_warning("Still waiting for the DMA-BUF GPU fence during teardown");
    }
}

void QemuDbusClient::handleMethodCall(GDBusConnection *, const gchar *, const gchar *,
                                      const gchar *interface, const gchar *method, GVariant *args,
                                      GDBusMethodInvocation *invocation, gpointer userData) {
    // A previous snapshot fence can defer dispatch. Match the first callback
    // to the eventual frame ID by buffer and serial, even across a replay.
    if (traceFrames() && g_str_equal(interface, DmaBuf3Interface) && g_str_equal(method, "Present")) {
        guint64 buffer, serial;
        g_variant_get_child(args, 0, "t", &buffer);
        g_variant_get_child(args, 1, "t", &serial);
        traceFrame(0, "received", buffer, serial);
    }
    static_cast<QemuDbusClient *>(userData)->dispatchInvocation(invocation);
}

void QemuDbusClient::dispatchInvocation(GDBusMethodInvocation *invocation) {
    const char *methodName = g_dbus_method_invocation_get_method_name(invocation);
    GVariant *parameters   = g_dbus_method_invocation_get_parameters(invocation);
    try {
        dispatchMethod(methodName, parameters, invocation);
    } catch (const std::exception &error) {
        g_warning("QEMU listener method %s failed: %s", methodName, error.what());
        g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
                                                      error.what());
    }
}

void QemuDbusClient::dispatchMethod(const char *methodName, GVariant *parameters,
                                    GDBusMethodInvocation *invocation) {
    const bool pooled =
        g_str_equal(g_dbus_method_invocation_get_interface_name(invocation), DmaBuf3Interface);
    if (pooled && g_str_equal(methodName, "GetCapabilities")) {
        dispatchDmaBuf3(methodName, parameters, invocation);
        return;
    }

    const bool transition =
        g_str_has_prefix(methodName, "Scanout") || g_str_equal(methodName, "Disable");
    if (closing_) {
        // No new GPU work during close. Keep replies behind the last read.
        if (pendingRead_) {
            deferredMethods_.push_back(invocation);
        } else {
            replyAll({invocation}, nullptr);
        }
        return;
    }

    if (!deferredMethods_.empty() || ((transition || pooled) && pendingRead_)) {
        deferredMethods_.push_back(invocation);
        return;
    }

    if (pooled && !g_str_equal(methodName, "Disable")) {
        dispatchDmaBuf3(methodName, parameters, invocation);
        return;
    }

    if (transition) {
        // The queued damage refers to an obsolete scanout. No GPU read was
        // submitted for it, so it can be acknowledged without a capture.
        discardQueuedUpdates();
        scanoutWidth_  = 0;
        scanoutHeight_ = 0;
    }

    if (g_str_equal(methodName, "Disable")) {
        handleDisable(invocation);
    } else if (g_str_equal(methodName, "Scanout")) {
        handleScanout(parameters, invocation);
    } else if (g_str_equal(methodName, "Update")) {
        handleUpdate(parameters, invocation);
    } else if (g_str_equal(methodName, "ScanoutDMABUF")) {
        handleScanoutDmaBuf(parameters, invocation);
    } else if (g_str_equal(methodName, "UpdateDMABUF")) {
        handleUpdateDmaBuf(parameters, invocation);
    } else if (g_str_equal(methodName, "MouseSet")) {
        handleMouseSet(parameters, invocation);
    } else if (g_str_equal(methodName, "CursorDefine")) {
        handleCursorDefine(parameters, invocation);
    } else {
        returnInvalidArguments(invocation, "Unsupported listener method");
    }
}

void QemuDbusClient::handleDisable(GDBusMethodInvocation *invocation) {
    if (++disableCalls_ == 1) {
        g_message("First QEMU listener Disable call");
    }
    for (const auto &[id, layout] : layouts_)
        callbacks_.pool.remove(id);
    layouts_.clear();
    if (callbacks_.disable) {
        callbacks_.disable();
    }
    replyEmpty(invocation);
}

void QemuDbusClient::handleScanout(GVariant *parameters, GDBusMethodInvocation *invocation) {
    ++softwareScanoutCalls_;
    guint32 width   = 0;
    guint32 height  = 0;
    guint32 stride  = 0;
    guint32 format  = 0;
    GVariant *array = nullptr;
    g_variant_get(parameters, "(uuuu@ay)", &width, &height, &stride, &format, &array);
    if (softwareScanoutCalls_ == 1) {
        g_message("First QEMU software Scanout: %ux%u stride=%u format=0x%08x "
                  "bytes=%zu",
                  width, height, stride, format, byteArraySize(array));
    }

    const auto bytesPerPixel   = scanout::softwareBytesPerPixel(format);
    const std::size_t dataSize = byteArraySize(array);
    if (!bytesPerPixel || !scanout::packedBufferFits(width, height, stride, *bytesPerPixel,
                                                     scanout::MaxBufferBytes, dataSize)) {
        g_variant_unref(array);
        returnInvalidArguments(invocation, "Invalid software scanout dimensions, format, "
                                           "stride, or data length");
        return;
    }

    wire::Bytes data = copyByteArray(array);
    g_variant_unref(array);
    if (callbacks_.scanoutSoftware) {
        callbacks_.scanoutSoftware(width, height, stride, format, std::move(data));
    }
    replyEmpty(invocation);
}

void QemuDbusClient::handleUpdate(GVariant *parameters, GDBusMethodInvocation *invocation) {
    ++softwareUpdateCalls_;
    gint32 x        = 0;
    gint32 y        = 0;
    gint32 width    = 0;
    gint32 height   = 0;
    guint32 stride  = 0;
    guint32 format  = 0;
    GVariant *array = nullptr;
    g_variant_get(parameters, "(iiiiuu@ay)", &x, &y, &width, &height, &stride, &format, &array);
    if (softwareUpdateCalls_ == 1) {
        g_message("First QEMU software Update: x=%d y=%d %dx%d stride=%u "
                  "format=0x%08x bytes=%zu",
                  x, y, width, height, stride, format, byteArraySize(array));
    }

    const auto bytesPerPixel   = scanout::softwareBytesPerPixel(format);
    const std::size_t dataSize = byteArraySize(array);
    if (!bytesPerPixel ||
        !scanout::updateRegionFits(x, y, width, height, scanout::MaxDimension,
                                   scanout::MaxDimension) ||
        !scanout::packedBufferFits(static_cast<std::uint32_t>(width),
                                   static_cast<std::uint32_t>(height), stride, *bytesPerPixel,
                                   scanout::MaxBufferBytes, dataSize)) {
        g_variant_unref(array);
        returnInvalidArguments(invocation, "Invalid software update dimensions, format, "
                                           "stride, or data length");
        return;
    }

    wire::Bytes data = copyByteArray(array);
    g_variant_unref(array);
    if (callbacks_.updateSoftware) {
        callbacks_.updateSoftware(x, y, width, height, stride, format, std::move(data));
    }
    replyEmpty(invocation);
}

void QemuDbusClient::handleScanoutDmaBuf(GVariant *parameters, GDBusMethodInvocation *invocation) {
    ++dmaBufScanoutCalls_;
    gint handle      = -1;
    guint32 width    = 0;
    guint32 height   = 0;
    guint32 stride   = 0;
    guint32 fourcc   = 0;
    guint64 modifier = 0;
    gboolean y0Top   = FALSE;
    g_variant_get(parameters, "(huuuutb)", &handle, &width, &height, &stride, &fourcc, &modifier,
                  &y0Top);
    if (dmaBufScanoutCalls_ == 1) {
        g_message("First QEMU DMA-BUF Scanout: %ux%u stride=%u fourcc=0x%08x "
                  "modifier=%" G_GUINT64_FORMAT " y0_top=%s",
                  width, height, stride, fourcc, modifier, y0Top ? "true" : "false");
    }

    GDBusMessage *message = g_dbus_method_invocation_get_message(invocation);
    GUnixFDList *fdList   = g_dbus_message_get_unix_fd_list(message);
    if (fdList == nullptr) {
        returnInvalidArguments(invocation, "ScanoutDMABUF omitted its Unix FD list");
        return;
    }

    GError *error = nullptr;
    UniqueFd fd(g_unix_fd_list_get(fdList, handle, &error));
    if (!fd) {
        throwGError("Reading DMA-BUF FD from D-Bus", error);
    }

    const auto bytesPerPixel = scanout::drmBytesPerPixel(fourcc);
    if (!bytesPerPixel || !scanout::packedBufferSize(width, height, stride, *bytesPerPixel,
                                                     scanout::MaxBufferBytes)) {
        returnInvalidArguments(invocation, "Invalid DMA-BUF format, dimensions, or stride");
        return;
    }

    scanoutWidth_  = width;
    scanoutHeight_ = height;
    if (callbacks_.scanoutDmaBuf) {
        // The legacy protocol describes one plane at offset zero.
        callbacks_.scanoutDmaBuf(std::move(fd),
                                 {{fourcc, modifier}, width, height, stride, 0, y0Top != FALSE});
    }
    replyEmpty(invocation);
}

void QemuDbusClient::handleUpdateDmaBuf(GVariant *parameters, GDBusMethodInvocation *invocation) {
    ++dmaBufUpdateCalls_;
    gint32 x      = 0;
    gint32 y      = 0;
    gint32 width  = 0;
    gint32 height = 0;
    g_variant_get(parameters, "(iiii)", &x, &y, &width, &height);
    if (dmaBufUpdateCalls_ == 1) {
        g_message("First QEMU DMA-BUF Update: x=%d y=%d %dx%d", x, y, width, height);
    }

    // QEMU may issue one call per damage rectangle in one refresh. Keep
    // every invocation until one snapshot covers the accumulated damage.
    if (queuedUpdates_.empty()) {
        damage_.id = ++batchId_;
        traceFrame(damage_.id, "arrival");
    }
    damage_.add(x, y, width, height, scanoutWidth_, scanoutHeight_);
    queuedUpdates_.push_back(invocation);
    if (!captureSource_ && !pendingRead_) {
        // Let already queued calls share one read. A virgl resource flush can
        // be a single partial rectangle and blocks the next GPU command until
        // our reply, so never wait for a timer to collect speculative damage.
        captureSource_ = g_idle_add_full(G_PRIORITY_DEFAULT, [](gpointer data) -> gboolean {
            auto *self           = static_cast<QemuDbusClient *>(data);
            self->captureSource_ = 0;
            self->captureUpdates();
            return G_SOURCE_REMOVE;
        }, this, nullptr);
    }
}

void QemuDbusClient::handleMouseSet(GVariant *parameters, GDBusMethodInvocation *invocation) {
    ++mouseSetCalls_;
    gint32 x  = 0;
    gint32 y  = 0;
    gint32 on = 0;
    g_variant_get(parameters, "(iii)", &x, &y, &on);
    if (callbacks_.mouseSet) {
        callbacks_.mouseSet(x, y, on);
    }
    replyEmpty(invocation);
}

void QemuDbusClient::handleCursorDefine(GVariant *parameters, GDBusMethodInvocation *invocation) {
    ++cursorDefineCalls_;
    gint32 width    = 0;
    gint32 height   = 0;
    gint32 hotX     = 0;
    gint32 hotY     = 0;
    GVariant *array = nullptr;
    g_variant_get(parameters, "(iiii@ay)", &width, &height, &hotX, &hotY, &array);
    wire::Bytes data = copyByteArray(array);
    g_variant_unref(array);

    const std::uint64_t required =
        width > 0 && height > 0
            ? static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4U
            : 0;
    if (required == 0 || required > MaxCursorBuffer || required > data.size()) {
        returnInvalidArguments(invocation, "Invalid cursor dimensions or data length");
        return;
    }

    if (callbacks_.cursorDefine) {
        callbacks_.cursorDefine(width, height, hotX, hotY, std::move(data));
    }
    replyEmpty(invocation);
}

} // namespace vqt

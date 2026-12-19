#include "qemu_dbus.hpp"
#include "dbus_peer.hpp"
#include "qemu_protocol.hpp"
#include "scanout.hpp"
#include "frame_trace.hpp"

#include <gio/gunixfdlist.h>
#include <glib-unix.h>
#include <poll.h>
#include <cerrno>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace vqt {
namespace {

constexpr char ListenerPath[] = "/org/qemu/Display1/Listener";
constexpr char VmInterface[] = "org.qemu.Display1.VM";
constexpr char ConsoleInterface[] = "org.qemu.Display1.Console";
constexpr char ListenerInterface[] = "org.qemu.Display1.Listener";
constexpr std::uint64_t MaxCursorBuffer = 16ULL * 1024ULL * 1024ULL;

constexpr char ListenerXml[] = R"xml(
<node>
  <interface name='org.qemu.Display1.Listener'>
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
</node>
)xml";

[[noreturn]] void throwGError(const char *operation, GError *error) {
  const std::string message =
      error == nullptr ? "unknown GIO error" : error->message;
  if (error != nullptr) {
    g_error_free(error);
  }
  throw std::runtime_error(std::string(operation) + ": " + message);
}

GVariant *callSync(GDBusConnection *connection, const char *objectPath,
                   const char *interfaceName, const char *methodName,
                   GVariant *parameters, const GVariantType *replyType,
                   GCancellable *cancel = nullptr) {
  GError *error = nullptr;
  GVariant *reply = g_dbus_connection_call_sync(
      connection, nullptr, objectPath, interfaceName, methodName, parameters,
      replyType, G_DBUS_CALL_FLAGS_NONE, 5000, cancel, &error);
  if (reply == nullptr) {
    throwGError(methodName, error);
  }
  return reply;
}

GVariant *getProperty(GDBusConnection *connection, const char *objectPath,
                      const char *interfaceName, const char *propertyName,
                      GCancellable *cancel) {
  GVariant *reply =
      callSync(connection, objectPath, "org.freedesktop.DBus.Properties", "Get",
               g_variant_new("(ss)", interfaceName, propertyName),
               G_VARIANT_TYPE("(v)"), cancel);
  GVariant *boxedValue = nullptr;
  g_variant_get(reply, "(@v)", &boxedValue);
  g_variant_unref(reply);
  GVariant *value = g_variant_get_variant(boxedValue);
  g_variant_unref(boxedValue);
  return value;
}

void callFinished(GObject *source, GAsyncResult *result, gpointer) {
  GError *error = nullptr;
  GVariant *reply =
      g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
  if (error != nullptr) {
    g_warning("QEMU D-Bus call failed: %s", error->message);
    g_error_free(error);
  }
  if (reply != nullptr) {
    g_variant_unref(reply);
  }
}

GSocketConnection *socketConnectionFromFd(int fd) {
  GError *error = nullptr;
  GSocket *socket = g_socket_new_from_fd(fd, &error);
  if (socket == nullptr) {
    close(fd);
    throwGError("g_socket_new_from_fd", error);
  }
  GSocketConnection *connection =
      g_socket_connection_factory_create_connection(socket);
  g_object_unref(socket);
  return connection;
}

wire::Bytes copyByteArray(GVariant *array) {
  gsize length = 0;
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

void returnInvalidArguments(GDBusMethodInvocation *invocation,
                            const char *message) {
  g_dbus_method_invocation_return_error_literal(
      invocation, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS, message);
}

} // namespace

QemuDbusClient::QemuDbusClient(UniqueFd graphicsFd, GCancellable *cancel) {
  try {
    GSocketConnection *mainStream = socketConnectionFromFd(graphicsFd.release());
    GError *error = nullptr;
    mainConnection_ = g_dbus_connection_new_sync(
        G_IO_STREAM(mainStream), nullptr,
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT, nullptr, cancel,
        &error);
    g_object_unref(mainStream);
    if (mainConnection_ == nullptr) {
      throwGError("Opening QEMU display D-Bus connection", error);
    }
    g_dbus_connection_set_exit_on_close(mainConnection_, FALSE);

    using VariantPtr = std::unique_ptr<GVariant, decltype(&g_variant_unref)>;
    VariantPtr ids(getProperty(mainConnection_, "/org/qemu/Display1/VM",
                               VmInterface, "ConsoleIDs", cancel),
                   &g_variant_unref);
    if (!g_variant_is_of_type(ids.get(), G_VARIANT_TYPE("au"))) {
      throw std::runtime_error(
          "QEMU ConsoleIDs property has an unexpected type");
    }

    gsize consoleCount = 0;
    const auto *consoleIds = static_cast<const guint32 *>(
        g_variant_get_fixed_array(ids.get(), &consoleCount, sizeof(guint32)));
    if (consoleCount == 0 || consoleIds == nullptr) {
      throw std::runtime_error("QEMU reports no display consoles");
    }
    std::vector<qemu::ConsoleInfo> consoles;
    consoles.reserve(consoleCount);
    for (gsize index = 0; index < consoleCount; ++index) {
      const std::string path =
          "/org/qemu/Display1/Console_" + std::to_string(consoleIds[index]);
      VariantPtr type(
          getProperty(mainConnection_, path.c_str(), ConsoleInterface, "Type",
                      cancel),
          &g_variant_unref);
      if (!g_variant_is_of_type(type.get(), G_VARIANT_TYPE_STRING)) {
        throw std::runtime_error(
            "QEMU console Type property has an unexpected type");
      }
      const gchar *typeName = nullptr;
      g_variant_get(type.get(), "&s", &typeName);
      consoles.push_back({consoleIds[index], typeName});
    }
    const std::optional<std::uint32_t> graphicConsole =
        qemu::firstGraphicConsole(consoles);
    if (!graphicConsole) {
      throw std::runtime_error("QEMU reports no graphic display console");
    }
    consolePath_ =
        "/org/qemu/Display1/Console_" + std::to_string(*graphicConsole);

    VariantPtr introspection(callSync(mainConnection_, consolePath_.c_str(),
                                      "org.freedesktop.DBus.Introspectable",
                                      "Introspect", nullptr,
                                      G_VARIANT_TYPE("(s)"), cancel),
                             &g_variant_unref);
    const gchar *introspectionXml = nullptr;
    g_variant_get(introspection.get(), "(&s)", &introspectionXml);
    if (!qemu::introspectionHasMethodSignature(
            introspectionXml, ConsoleInterface, "RegisterListener", "h", "") ||
        !qemu::introspectionHasMethodSignature(
            introspectionXml, ConsoleInterface, "SetUIInfo", "qqiiuu", "")) {
      throw std::runtime_error(
          "QEMU console does not advertise the expected "
          "RegisterListener(h) and SetUIInfo(qqiiuu) methods");
    }
    supportsScroll_ = qemu::introspectionHasMethodSignature(
        introspectionXml, "org.qemu.Display1.Mouse", "Scroll", "ii", "");
    g_message("Connected to QEMU display D-Bus console %s",
              consolePath_.c_str());

    int sockets[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) {
      throw std::runtime_error("socketpair(AF_UNIX) failed");
    }

    GUnixFDList *fdList = g_unix_fd_list_new();
    const gint handle = g_unix_fd_list_append(fdList, sockets[1], &error);
    close(sockets[1]);
    sockets[1] = -1;
    if (handle < 0) {
      close(sockets[0]);
      g_object_unref(fdList);
      throwGError("Adding listener FD to D-Bus FD list", error);
    }

    GUnixFDList *returnedFds = nullptr;
    GVariant *registration = g_dbus_connection_call_with_unix_fd_list_sync(
        mainConnection_, nullptr, consolePath_.c_str(), ConsoleInterface,
        "RegisterListener", g_variant_new("(h)", handle), G_VARIANT_TYPE_UNIT,
        G_DBUS_CALL_FLAGS_NONE, 5000, fdList, &returnedFds, cancel, &error);
    g_object_unref(fdList);
    if (returnedFds != nullptr) {
      g_object_unref(returnedFds);
    }
    if (registration == nullptr) {
      close(sockets[0]);
      throwGError("RegisterListener", error);
    }
    g_variant_unref(registration);

    GSocketConnection *listenerStream = socketConnectionFromFd(sockets[0]);
    listenerConnection_ = newQemuListenerPeerClient(
        G_IO_STREAM(listenerStream), &error, cancel);
    g_object_unref(listenerStream);
    if (listenerConnection_ == nullptr) {
      throwGError("Opening QEMU listener D-Bus connection", error);
    }
    g_dbus_connection_set_exit_on_close(listenerConnection_, FALSE);
  } catch (...) {
    release();
    throw;
  }
}

QemuDbusClient::QemuDbusClient(GDBusConnection *listenerConnection)
    : listenerConnection_(G_DBUS_CONNECTION(g_object_ref(listenerConnection))) {}

// GIO dispatches registered object callbacks on the registering thread's
// main context. Keep processing delayed until the GUI owns the listener.
void QemuDbusClient::startListening(QemuDisplayCallbacks callbacks) {
  callbacks_ = std::move(callbacks);
  GError *error = nullptr;
  listenerNode_ = g_dbus_node_info_new_for_xml(ListenerXml, &error);
  if (listenerNode_ == nullptr) {
    throwGError("Parsing listener D-Bus interface", error);
  }
  GDBusInterfaceInfo *listenerInterface =
      g_dbus_node_info_lookup_interface(listenerNode_, ListenerInterface);
  static const GDBusInterfaceVTable listenerVTable{
      &QemuDbusClient::handleMethodCall,
      nullptr,
      nullptr,
      {nullptr},
  };
  listenerRegistration_ = g_dbus_connection_register_object(
      listenerConnection_, ListenerPath, listenerInterface, &listenerVTable,
      this, nullptr, &error);
  if (listenerRegistration_ == 0) {
    throwGError("Registering listener D-Bus object", error);
  }
  g_dbus_connection_start_message_processing(listenerConnection_);
  g_message("Registered QEMU display listener on %s", ListenerPath);
}

QemuDbusClient::~QemuDbusClient() {
  g_message("QEMU listener calls: Scanout=%" G_GUINT64_FORMAT
            ", Update=%" G_GUINT64_FORMAT ", ScanoutDMABUF=%" G_GUINT64_FORMAT
            ", UpdateDMABUF=%" G_GUINT64_FORMAT ", Disable=%" G_GUINT64_FORMAT
            ", MouseSet=%" G_GUINT64_FORMAT ", CursorDefine=%" G_GUINT64_FORMAT,
            softwareScanoutCalls_, softwareUpdateCalls_, dmaBufScanoutCalls_,
            dmaBufUpdateCalls_, disableCalls_, mouseSetCalls_,
            cursorDefineCalls_);
  release();
}

void QemuDbusClient::replyAll(const Replies &replies, const char *error) {
  for (auto *reply : replies) {
    if (error) {
      g_dbus_method_invocation_return_error_literal(reply, G_DBUS_ERROR,
                                                    G_DBUS_ERROR_FAILED, error);
    } else {
      g_dbus_method_invocation_return_value(reply, nullptr);
    }
  }
}

void QemuDbusClient::discardQueuedUpdates(const char *error) {
  if (captureSource_) {
    g_source_remove(captureSource_);
    captureSource_ = 0;
  }
  replyAll(queuedUpdates_, error);
  queuedUpdates_.clear();
  damage_ = {};
}

bool QemuDbusClient::prepareClose(std::function<void()> ready) {
  closing_ = true;
  if (captureSource_) {
    g_source_remove(captureSource_);
    captureSource_ = 0;
  }
  if (pendingFence_) {
    closeReady_ = std::move(ready);
    return false;
  }
  discardQueuedUpdates();
  replyAll(deferredMethods_, nullptr);
  deferredMethods_.clear();
  return true;
}

void QemuDbusClient::finishFence(bool success) {
  completeRead(success);
  if (closing_) {
    discardQueuedUpdates();
    replyAll(deferredMethods_, nullptr);
    deferredMethods_.clear();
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
  if (!queuedUpdates_.empty() && !captureSource_ && !pendingFence_) {
    captureUpdates();
  }
}

void QemuDbusClient::captureUpdates() {
  if (captureSource_) {
    g_source_remove(captureSource_);
    captureSource_ = 0;
  }
  pendingReplies_.swap(queuedUpdates_);
  try {
    captureId_ = damage_.id;
    traceFrame(captureId_, "capture", damage_.count, damage_.full);
    pendingFence_ = callbacks_.updateDmaBuf(std::exchange(damage_, {}));
    if (!pendingFence_) {
      completeRead(true);
      return;
    }
    fenceSource_ = g_unix_fd_add(
        pendingFence_.get(), G_IO_IN,
        [](int, GIOCondition events, gpointer data) -> gboolean {
          auto *self = static_cast<QemuDbusClient *>(data);
          self->finishFence(events == G_IO_IN);
          return G_SOURCE_REMOVE;
        },
        this);
  } catch (const std::exception &error) {
    replyAll(pendingReplies_, error.what());
    pendingReplies_.clear();
  }
}

void QemuDbusClient::completeRead(bool success) {
  fenceSource_ = 0;
  traceFrame(captureId_, "reply", success, pendingReplies_.size());
  pendingFence_.reset();
  replyAll(pendingReplies_, success ? nullptr : "DMA-BUF GPU fence failed");
  pendingReplies_.clear();
}

void QemuDbusClient::drainRead() noexcept {
  if (!fenceSource_) {
    return;
  }
  g_source_remove(fenceSource_);
  pollfd pfd{pendingFence_.get(), POLLIN, 0};
  // Normal window close drains asynchronously. If the event loop exits
  // unexpectedly, retain ownership until the submitted GPU read finishes.
  for (;;) {
    const int result = poll(&pfd, 1, 1000);
    if (result > 0 || (result < 0 && errno != EINTR)) {
      break;
    }
    if (result == 0) {
      g_warning("Still waiting for the DMA-BUF GPU fence during teardown");
    }
  }
  completeRead(pfd.revents == POLLIN);
}

void QemuDbusClient::release() noexcept {
  if (captureSource_) {
    g_source_remove(captureSource_);
    captureSource_ = 0;
  }
  drainRead();
  discardQueuedUpdates("Viewer closing");
  replyAll(deferredMethods_, "Viewer closing");
  deferredMethods_.clear();
  if (listenerRegistration_ != 0 && listenerConnection_ != nullptr) {
    g_dbus_connection_unregister_object(listenerConnection_,
                                        listenerRegistration_);
    listenerRegistration_ = 0;
  }
  if (listenerNode_ != nullptr) {
    g_dbus_node_info_unref(listenerNode_);
    listenerNode_ = nullptr;
  }
  if (listenerConnection_ != nullptr) {
    g_object_unref(listenerConnection_);
    listenerConnection_ = nullptr;
  }
  if (mainConnection_ != nullptr) {
    g_object_unref(mainConnection_);
    mainConnection_ = nullptr;
  }
}

void QemuDbusClient::setUIInfo(std::uint32_t width, std::uint32_t height) {
  GVariant *reply = callSync(
      mainConnection_, consolePath_.c_str(), ConsoleInterface, "SetUIInfo",
      g_variant_new("(qqiiuu)", 0, 0, 0, 0, width, height),
      G_VARIANT_TYPE_UNIT);
  g_variant_unref(reply);
}

void QemuDbusClient::sendKey(QNumber qnumber, bool pressed) {
  callAsync("org.qemu.Display1.Keyboard", pressed ? "Press" : "Release",
            g_variant_new("(u)", static_cast<std::uint32_t>(qnumber)));
}

void QemuDbusClient::sendMouseAbsolute(std::uint32_t x, std::uint32_t y) {
  callAsync("org.qemu.Display1.Mouse", "SetAbsPosition",
            g_variant_new("(uu)", x, y));
}

void QemuDbusClient::sendMouseRelative(int dx, int dy) {
  callAsync("org.qemu.Display1.Mouse", "RelMotion",
            g_variant_new("(ii)", dx, dy));
}

void QemuDbusClient::sendMouseWheel(int x, int y, double gain) {
  const int dx = wheelX_.consume(x, gain, supportsScroll_);
  const int dy = wheelY_.consume(y, gain, supportsScroll_);
  if (!dx && !dy)
    return;

  static const bool trace = g_getenv("VQT_WHEEL_TRACE") != nullptr;
  if (trace) {
    const int unit = supportsScroll_ ? 1 : 120;
    std::fprintf(stderr, "sent %" G_GINT64_FORMAT " %d %d\n",
                 g_get_monotonic_time(), dx * unit, dy * unit);
  }
  if (supportsScroll_) {
    // Qt counts up as positive. QEMU counts down as positive.
    callAsync("org.qemu.Display1.Mouse", "Scroll", g_variant_new("(ii)", dx, -dy));
    return;
  }
  const auto detents = [this](int count, unsigned positive, unsigned negative) {
    const unsigned button = count > 0 ? positive : negative;
    for (int i = 0; i < std::abs(count); ++i) {
      sendMouseButton(button, true);
      sendMouseButton(button, false);
    }
  };
  detents(dy, 3, 4);
  detents(dx, 8, 7);
}

void QemuDbusClient::sendMouseButton(std::uint32_t button, bool pressed) {
  callAsync("org.qemu.Display1.Mouse", pressed ? "Press" : "Release",
            g_variant_new("(u)", button));
}

void QemuDbusClient::callAsync(const char *interfaceName,
                               const char *methodName, GVariant *parameters) {
  g_dbus_connection_call(mainConnection_, nullptr, consolePath_.c_str(),
                         interfaceName, methodName, parameters,
                         G_VARIANT_TYPE_UNIT, G_DBUS_CALL_FLAGS_NONE, -1,
                         nullptr, callFinished, nullptr);
}

void QemuDbusClient::handleMethodCall(GDBusConnection *, const gchar *,
                                       const gchar *, const gchar *,
                                       const gchar *, GVariant *,
                                       GDBusMethodInvocation *invocation,
                                       gpointer userData) {
  static_cast<QemuDbusClient *>(userData)->dispatchInvocation(invocation);
}

void QemuDbusClient::dispatchInvocation(GDBusMethodInvocation *invocation) {
  const char *methodName = g_dbus_method_invocation_get_method_name(invocation);
  GVariant *parameters = g_dbus_method_invocation_get_parameters(invocation);
  try {
    dispatchMethod(methodName, parameters, invocation);
  } catch (const std::exception &error) {
    g_warning("QEMU listener method %s failed: %s", methodName, error.what());
    g_dbus_method_invocation_return_error_literal(
        invocation, G_DBUS_ERROR, G_DBUS_ERROR_FAILED, error.what());
  }
}

void QemuDbusClient::dispatchMethod(const char *methodName,
                                    GVariant *parameters,
                                    GDBusMethodInvocation *invocation) {
  const bool transition = g_str_has_prefix(methodName, "Scanout") ||
                          g_str_equal(methodName, "Disable");
  if (closing_) {
    // No new GPU work during close. Keep replies behind the last read.
    if (pendingFence_) {
      deferredMethods_.push_back(invocation);
    } else {
      g_dbus_method_invocation_return_value(invocation, nullptr);
    }
    return;
  }
  if (!deferredMethods_.empty() || (transition && pendingFence_)) {
    deferredMethods_.push_back(invocation);
    return;
  }
  if (transition) {
    // The queued damage refers to an obsolete scanout. No GPU read was
    // submitted for it, so it can be acknowledged without a capture.
    discardQueuedUpdates();
    scanoutWidth_ = 0;
    scanoutHeight_ = 0;
  }
  if (g_str_equal(methodName, "Disable")) {
    if (++disableCalls_ == 1) {
      g_message("First QEMU listener Disable call");
    }
    if (callbacks_.disable) {
      callbacks_.disable();
    }
  } else if (g_str_equal(methodName, "Scanout")) {
    ++softwareScanoutCalls_;
    guint32 width = 0;
    guint32 height = 0;
    guint32 stride = 0;
    guint32 format = 0;
    GVariant *array = nullptr;
    g_variant_get(parameters, "(uuuu@ay)", &width, &height, &stride, &format,
                  &array);
    if (softwareScanoutCalls_ == 1) {
      g_message("First QEMU software Scanout: %ux%u stride=%u format=0x%08x "
                "bytes=%zu",
                width, height, stride, format, byteArraySize(array));
    }
    const auto bytesPerPixel = scanout::softwareBytesPerPixel(format);
    const std::size_t dataSize = byteArraySize(array);
    if (!bytesPerPixel
        || !scanout::packedBufferFits(width, height, stride, *bytesPerPixel,
                                      scanout::MaxBufferBytes, dataSize)) {
      g_variant_unref(array);
      returnInvalidArguments(invocation,
                             "Invalid software scanout dimensions, format, "
                             "stride, or data length");
      return;
    }
    wire::Bytes data = copyByteArray(array);
    g_variant_unref(array);
    if (callbacks_.scanoutSoftware) {
      callbacks_.scanoutSoftware(width, height, stride, format,
                                 std::move(data));
    }
  } else if (g_str_equal(methodName, "Update")) {
    ++softwareUpdateCalls_;
    gint32 x = 0;
    gint32 y = 0;
    gint32 width = 0;
    gint32 height = 0;
    guint32 stride = 0;
    guint32 format = 0;
    GVariant *array = nullptr;
    g_variant_get(parameters, "(iiiiuu@ay)", &x, &y, &width, &height, &stride,
                  &format, &array);
    if (softwareUpdateCalls_ == 1) {
      g_message("First QEMU software Update: x=%d y=%d %dx%d stride=%u "
                "format=0x%08x bytes=%zu",
                x, y, width, height, stride, format, byteArraySize(array));
    }
    const auto bytesPerPixel = scanout::softwareBytesPerPixel(format);
    const std::size_t dataSize = byteArraySize(array);
    if (!bytesPerPixel
        || !scanout::updateRegionFits(x, y, width, height,
                                      scanout::MaxDimension,
                                      scanout::MaxDimension)
        || !scanout::packedBufferFits(
            static_cast<std::uint32_t>(width),
            static_cast<std::uint32_t>(height), stride, *bytesPerPixel,
            scanout::MaxBufferBytes, dataSize)) {
      g_variant_unref(array);
      returnInvalidArguments(invocation,
                             "Invalid software update dimensions, format, "
                             "stride, or data length");
      return;
    }
    wire::Bytes data = copyByteArray(array);
    g_variant_unref(array);
    if (callbacks_.updateSoftware) {
      callbacks_.updateSoftware(x, y, width, height, stride, format,
                                std::move(data));
    }
  } else if (g_str_equal(methodName, "ScanoutDMABUF")) {
    ++dmaBufScanoutCalls_;
    gint handle = -1;
    guint32 width = 0;
    guint32 height = 0;
    guint32 stride = 0;
    guint32 fourcc = 0;
    guint64 modifier = 0;
    gboolean y0Top = FALSE;
    g_variant_get(parameters, "(huuuutb)", &handle, &width, &height, &stride,
                  &fourcc, &modifier, &y0Top);
    if (dmaBufScanoutCalls_ == 1) {
      g_message("First QEMU DMA-BUF Scanout: %ux%u stride=%u fourcc=0x%08x "
                "modifier=%" G_GUINT64_FORMAT " y0_top=%s",
                width, height, stride, fourcc, modifier,
                y0Top ? "true" : "false");
    }
    GDBusMessage *message = g_dbus_method_invocation_get_message(invocation);
    GUnixFDList *fdList = g_dbus_message_get_unix_fd_list(message);
    if (fdList == nullptr) {
      returnInvalidArguments(invocation,
                             "ScanoutDMABUF omitted its Unix FD list");
      return;
    }
    GError *error = nullptr;
    UniqueFd fd(g_unix_fd_list_get(fdList, handle, &error));
    if (!fd) {
      throwGError("Reading DMA-BUF FD from D-Bus", error);
    }
    const auto bytesPerPixel = scanout::drmBytesPerPixel(fourcc);
    if (!bytesPerPixel
        || !scanout::packedBufferSize(width, height, stride, *bytesPerPixel,
                                      scanout::MaxBufferBytes)) {
      returnInvalidArguments(invocation,
                             "Invalid DMA-BUF format, dimensions, or stride");
      return;
    }
    scanoutWidth_ = width;
    scanoutHeight_ = height;
    if (callbacks_.scanoutDmaBuf) {
      callbacks_.scanoutDmaBuf(std::move(fd), width, height, stride, fourcc,
                               modifier, y0Top);
    }
  } else if (g_str_equal(methodName, "UpdateDMABUF")) {
    ++dmaBufUpdateCalls_;
    gint32 x = 0;
    gint32 y = 0;
    gint32 width = 0;
    gint32 height = 0;
    g_variant_get(parameters, "(iiii)", &x, &y, &width, &height);
    if (dmaBufUpdateCalls_ == 1) {
      g_message("First QEMU DMA-BUF Update: x=%d y=%d %dx%d", x, y, width,
                height);
    }
    // QEMU may issue one call per damage rectangle in one refresh. Keep
    // every invocation until one snapshot covers the accumulated damage.
    if (queuedUpdates_.empty()) {
      damage_.id = ++batchId_;
      traceFrame(damage_.id, "arrival");
    }
    const bool wasFull = damage_.full;
    damage_.add(x, y, width, height, scanoutWidth_, scanoutHeight_);
    queuedUpdates_.push_back(invocation);
    if (!wasFull && damage_.full && captureSource_) {
      g_source_remove(captureSource_);
      captureSource_ = 0;
    }
    if (!captureSource_ && !fenceSource_) {
      // Partial rectangles can arrive in separate socket reads. Give them
      // one millisecond to gather, without delaying a full-screen update.
      captureSource_ = g_timeout_add_full(
          G_PRIORITY_DEFAULT, damage_.full ? 0 : 1,
          [](gpointer data) -> gboolean {
            auto *self = static_cast<QemuDbusClient *>(data);
            self->captureSource_ = 0;
            self->captureUpdates();
            return G_SOURCE_REMOVE;
          },
          this, nullptr);
    }
    return;
  } else if (g_str_equal(methodName, "MouseSet")) {
    ++mouseSetCalls_;
    gint32 x = 0;
    gint32 y = 0;
    gint32 on = 0;
    g_variant_get(parameters, "(iii)", &x, &y, &on);
    if (callbacks_.mouseSet) {
      callbacks_.mouseSet(x, y, on);
    }
  } else if (g_str_equal(methodName, "CursorDefine")) {
    ++cursorDefineCalls_;
    gint32 width = 0;
    gint32 height = 0;
    gint32 hotX = 0;
    gint32 hotY = 0;
    GVariant *array = nullptr;
    g_variant_get(parameters, "(iiii@ay)", &width, &height, &hotX, &hotY,
                  &array);
    wire::Bytes data = copyByteArray(array);
    g_variant_unref(array);
    const std::uint64_t required =
        width > 0 && height > 0 ? static_cast<std::uint64_t>(width) *
                                      static_cast<std::uint64_t>(height) * 4U
                                : 0;
    if (required == 0 || required > MaxCursorBuffer || required > data.size()) {
      returnInvalidArguments(invocation,
                             "Invalid cursor dimensions or data length");
      return;
    }
    if (callbacks_.cursorDefine) {
      callbacks_.cursorDefine(width, height, hotX, hotY, std::move(data));
    }
  } else {
    returnInvalidArguments(invocation, "Unsupported listener method");
    return;
  }

  g_dbus_method_invocation_return_value(invocation, g_variant_new("()"));
}

} // namespace vqt

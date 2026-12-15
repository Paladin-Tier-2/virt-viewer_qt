#include "qemu_dbus.hpp"

#include <gio/gunixfdlist.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace vqt {
namespace {

constexpr char ListenerPath[] = "/org/qemu/Display1/Listener";
constexpr char ConsoleInterface[] = "org.qemu.Display1.Console";
constexpr char ListenerInterface[] = "org.qemu.Display1.Listener";
constexpr std::uint64_t MaxSoftwareBuffer = 256ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t MaxCursorBuffer = 16ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t MaxDmaBufBytes = 256ULL * 1024ULL * 1024ULL;
constexpr std::uint32_t MaxDisplayDimension = 32768;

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
                   GVariant *parameters, const GVariantType *replyType) {
  GError *error = nullptr;
  GVariant *reply = g_dbus_connection_call_sync(
      connection, nullptr, objectPath, interfaceName, methodName, parameters,
      replyType, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &error);
  if (reply == nullptr) {
    throwGError(methodName, error);
  }
  return reply;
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

bool bufferFits(std::uint32_t stride, std::uint32_t height, std::uint64_t limit,
                std::size_t actualSize) {
  const std::uint64_t required = static_cast<std::uint64_t>(stride) * height;
  return required <= limit && required <= actualSize;
}

bool validDmaBufLayout(std::uint32_t width, std::uint32_t height,
                       std::uint32_t stride) {
  if (width == 0 || height == 0 || width > MaxDisplayDimension ||
      height > MaxDisplayDimension || stride < width ||
      stride > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) {
    return false;
  }
  return static_cast<std::uint64_t>(stride) * height <= MaxDmaBufBytes;
}

void returnInvalidArguments(GDBusMethodInvocation *invocation,
                            const char *message) {
  g_dbus_method_invocation_return_error_literal(
      invocation, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS, message);
}

} // namespace

QemuDbusClient::QemuDbusClient(int graphicsFd, QemuDisplayCallbacks callbacks)
    : callbacks_(std::move(callbacks)) {
  try {
    GSocketConnection *mainStream = socketConnectionFromFd(graphicsFd);
    GError *error = nullptr;
    mainConnection_ = g_dbus_connection_new_sync(
        G_IO_STREAM(mainStream), nullptr,
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT, nullptr, nullptr,
        &error);
    g_object_unref(mainStream);
    if (mainConnection_ == nullptr) {
      throwGError("Opening QEMU display D-Bus connection", error);
    }
    g_dbus_connection_set_exit_on_close(mainConnection_, FALSE);

    GVariant *properties =
        callSync(mainConnection_, "/org/qemu/Display1/VM",
                 "org.freedesktop.DBus.Properties", "Get",
                 g_variant_new("(ss)", "org.qemu.Display1.VM", "ConsoleIDs"),
                 G_VARIANT_TYPE("(v)"));
    GVariant *boxedIds = nullptr;
    g_variant_get(properties, "(@v)", &boxedIds);
    g_variant_unref(properties);
    GVariant *ids = g_variant_get_variant(boxedIds);
    g_variant_unref(boxedIds);
    if (!g_variant_is_of_type(ids, G_VARIANT_TYPE("au"))) {
      g_variant_unref(ids);
      throw std::runtime_error(
          "QEMU ConsoleIDs property has an unexpected type");
    }

    gsize consoleCount = 0;
    const auto *consoleIds = static_cast<const guint32 *>(
        g_variant_get_fixed_array(ids, &consoleCount, sizeof(guint32)));
    if (consoleCount == 0 || consoleIds == nullptr) {
      g_variant_unref(ids);
      throw std::runtime_error("QEMU reports no display consoles");
    }
    const guint32 consoleId = consoleIds[0];
    g_variant_unref(ids);
    consolePath_ = "/org/qemu/Display1/Console_" + std::to_string(consoleId);

    GVariant *introspection =
        callSync(mainConnection_, consolePath_.c_str(),
                 "org.freedesktop.DBus.Introspectable", "Introspect", nullptr,
                 G_VARIANT_TYPE("(s)"));
    const gchar *introspectionXml = nullptr;
    g_variant_get(introspection, "(&s)", &introspectionXml);
    const bool supportsSetUiInfo =
        introspectionXml != nullptr &&
        std::string(introspectionXml).find("SetUIInfo") != std::string::npos;
    g_variant_unref(introspection);
    if (!supportsSetUiInfo) {
      throw std::runtime_error("QEMU console does not advertise SetUIInfo");
    }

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
        G_DBUS_CALL_FLAGS_NONE, 5000, fdList, &returnedFds, nullptr, &error);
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
    gchar *guid = g_dbus_generate_guid();
    listenerConnection_ = g_dbus_connection_new_sync(
        G_IO_STREAM(listenerStream), guid,
        static_cast<GDBusConnectionFlags>(
            G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_SERVER |
            G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_ALLOW_ANONYMOUS |
            G_DBUS_CONNECTION_FLAGS_DELAY_MESSAGE_PROCESSING),
        nullptr, nullptr, &error);
    g_free(guid);
    g_object_unref(listenerStream);
    if (listenerConnection_ == nullptr) {
      throwGError("Opening QEMU listener D-Bus connection", error);
    }
    g_dbus_connection_set_exit_on_close(listenerConnection_, FALSE);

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
  } catch (...) {
    release();
    throw;
  }
}

QemuDbusClient::~QemuDbusClient() { release(); }

void QemuDbusClient::release() noexcept {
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
                                      const gchar *methodName,
                                      GVariant *parameters,
                                      GDBusMethodInvocation *invocation,
                                      gpointer userData) {
  auto *self = static_cast<QemuDbusClient *>(userData);
  try {
    self->dispatchMethod(methodName, parameters, invocation);
  } catch (const std::exception &error) {
    returnInvalidArguments(invocation, error.what());
  }
}

void QemuDbusClient::dispatchMethod(const char *methodName,
                                    GVariant *parameters,
                                    GDBusMethodInvocation *invocation) {
  if (g_str_equal(methodName, "Disable")) {
    if (callbacks_.disable) {
      callbacks_.disable();
    }
  } else if (g_str_equal(methodName, "Scanout")) {
    guint32 width = 0;
    guint32 height = 0;
    guint32 stride = 0;
    guint32 format = 0;
    GVariant *array = nullptr;
    g_variant_get(parameters, "(uuuu@ay)", &width, &height, &stride, &format,
                  &array);
    wire::Bytes data = copyByteArray(array);
    g_variant_unref(array);
    if (width == 0 || height == 0 ||
        !bufferFits(stride, height, MaxSoftwareBuffer, data.size())) {
      returnInvalidArguments(
          invocation, "Invalid software scanout dimensions or data length");
      return;
    }
    if (callbacks_.scanoutSoftware) {
      callbacks_.scanoutSoftware(width, height, stride, format,
                                 std::move(data));
    }
  } else if (g_str_equal(methodName, "Update")) {
    gint32 x = 0;
    gint32 y = 0;
    gint32 width = 0;
    gint32 height = 0;
    guint32 stride = 0;
    guint32 format = 0;
    GVariant *array = nullptr;
    g_variant_get(parameters, "(iiiiuu@ay)", &x, &y, &width, &height, &stride,
                  &format, &array);
    wire::Bytes data = copyByteArray(array);
    g_variant_unref(array);
    if (width <= 0 || height <= 0 ||
        !bufferFits(stride, static_cast<std::uint32_t>(height),
                    MaxSoftwareBuffer, data.size())) {
      returnInvalidArguments(
          invocation, "Invalid software update dimensions or data length");
      return;
    }
    if (callbacks_.updateSoftware) {
      callbacks_.updateSoftware(x, y, width, height, stride, format,
                                std::move(data));
    }
  } else if (g_str_equal(methodName, "ScanoutDMABUF")) {
    gint handle = -1;
    guint32 width = 0;
    guint32 height = 0;
    guint32 stride = 0;
    guint32 fourcc = 0;
    guint64 modifier = 0;
    gboolean y0Top = FALSE;
    g_variant_get(parameters, "(huuuutb)", &handle, &width, &height, &stride,
                  &fourcc, &modifier, &y0Top);
    GDBusMessage *message = g_dbus_method_invocation_get_message(invocation);
    GUnixFDList *fdList = g_dbus_message_get_unix_fd_list(message);
    if (fdList == nullptr) {
      returnInvalidArguments(invocation,
                             "ScanoutDMABUF omitted its Unix FD list");
      return;
    }
    GError *error = nullptr;
    const int fd = g_unix_fd_list_get(fdList, handle, &error);
    if (fd < 0) {
      throwGError("Reading DMA-BUF FD from D-Bus", error);
    }
    if (!validDmaBufLayout(width, height, stride)) {
      close(fd);
      returnInvalidArguments(invocation,
                             "Invalid DMA-BUF dimensions or stride");
      return;
    }
    if (callbacks_.scanoutDmaBuf) {
      callbacks_.scanoutDmaBuf(fd, width, height, stride, fourcc, modifier,
                               y0Top);
    } else {
      close(fd);
    }
  } else if (g_str_equal(methodName, "UpdateDMABUF")) {
    if (callbacks_.updateDmaBuf) {
      callbacks_.updateDmaBuf();
    }
  } else if (g_str_equal(methodName, "MouseSet")) {
    gint32 x = 0;
    gint32 y = 0;
    gint32 on = 0;
    g_variant_get(parameters, "(iii)", &x, &y, &on);
    if (callbacks_.mouseSet) {
      callbacks_.mouseSet(x, y, on);
    }
  } else if (g_str_equal(methodName, "CursorDefine")) {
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

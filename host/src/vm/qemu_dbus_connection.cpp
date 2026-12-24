#include "display/frame_trace.hpp"
#include "vm/dbus_peer.hpp"
#include "vm/qemu_dbus.hpp"

#include <gio/gunixfdlist.h>
#include <sys/socket.h>
#include <unistd.h>

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace vqt {

namespace {

constexpr int DbusCallTimeoutMs   = 5000;
constexpr char DisplayRootPath[]  = "/org/qemu/Display1";
constexpr char VmInterface[]      = "org.qemu.Display1.VM";
constexpr char ConsoleInterface[] = "org.qemu.Display1.Console";
constexpr char ChardevInterface[] = "org.qemu.Display1.Chardev";

GVariant *callSync(GDBusConnection *connection, const char *objectPath, const char *interfaceName,
                   const char *methodName, GVariant *parameters, const GVariantType *replyType,
                   GCancellable *cancel = nullptr) {
    GError *error   = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        connection, nullptr, objectPath, interfaceName, methodName, parameters, replyType,
        G_DBUS_CALL_FLAGS_NONE, DbusCallTimeoutMs, cancel, &error);
    if (reply == nullptr) {
        throwGError(methodName, error);
    }
    return reply;
}

GVariant *getProperty(GDBusConnection *connection, const char *objectPath,
                      const char *interfaceName, const char *propertyName, GCancellable *cancel) {
    GVariant *reply =
        callSync(connection, objectPath, "org.freedesktop.DBus.Properties", "Get",
                 g_variant_new("(ss)", interfaceName, propertyName), G_VARIANT_TYPE("(v)"), cancel);
    GVariant *boxedValue = nullptr;
    g_variant_get(reply, "(@v)", &boxedValue);
    g_variant_unref(reply);
    GVariant *value = g_variant_get_variant(boxedValue);
    g_variant_unref(boxedValue);
    return value;
}

GSocketConnection *socketConnectionFromFd(int fd) {
    GError *error   = nullptr;
    GSocket *socket = g_socket_new_from_fd(fd, &error);
    if (socket == nullptr) {
        close(fd);
        throwGError("g_socket_new_from_fd", error);
    }
    GSocketConnection *connection = g_socket_connection_factory_create_connection(socket);
    g_object_unref(socket);
    return connection;
}

} // namespace

QemuDbusClient::QemuDbusClient(UniqueFd graphicsFd, GCancellable *cancel) {
    try {
        GSocketConnection *mainStream = socketConnectionFromFd(graphicsFd.release());
        GError *error                 = nullptr;
        mainConnection_ = g_dbus_connection_new_sync(G_IO_STREAM(mainStream), nullptr,
                                                     G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT,
                                                     nullptr, cancel, &error);
        g_object_unref(mainStream);
        if (mainConnection_ == nullptr) {
            throwGError("Opening QEMU display D-Bus connection", error);
        }
        g_dbus_connection_set_exit_on_close(mainConnection_, FALSE);

        using VariantPtr = std::unique_ptr<GVariant, decltype(&g_variant_unref)>;
        VariantPtr ids(getProperty(mainConnection_, "/org/qemu/Display1/VM", VmInterface,
                                   "ConsoleIDs", cancel),
                       &g_variant_unref);
        if (!g_variant_is_of_type(ids.get(), G_VARIANT_TYPE("au"))) {
            throw std::runtime_error("QEMU ConsoleIDs property has an unexpected type");
        }

        gsize consoleCount     = 0;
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
                getProperty(mainConnection_, path.c_str(), ConsoleInterface, "Type", cancel),
                &g_variant_unref);
            if (!g_variant_is_of_type(type.get(), G_VARIANT_TYPE_STRING)) {
                throw std::runtime_error("QEMU console Type property has an unexpected type");
            }
            const gchar *typeName = nullptr;
            g_variant_get(type.get(), "&s", &typeName);
            consoles.push_back({consoleIds[index], typeName});
        }
        const std::optional<std::uint32_t> graphicConsole = qemu::firstGraphicConsole(consoles);
        if (!graphicConsole) {
            throw std::runtime_error("QEMU reports no graphic display console");
        }
        consolePath_ = "/org/qemu/Display1/Console_" + std::to_string(*graphicConsole);

        VariantPtr introspection(callSync(mainConnection_, consolePath_.c_str(),
                                          "org.freedesktop.DBus.Introspectable", "Introspect",
                                          nullptr, G_VARIANT_TYPE("(s)"), cancel),
                                 &g_variant_unref);
        const gchar *introspectionXml = nullptr;
        g_variant_get(introspection.get(), "(&s)", &introspectionXml);
        if (!qemu::introspectionHasMethodSignature(introspectionXml, ConsoleInterface,
                                                   "RegisterListener", "h", "") ||
            !qemu::introspectionHasMethodSignature(introspectionXml, ConsoleInterface, "SetUIInfo",
                                                   "qqiiuu", "")) {
            throw std::runtime_error("QEMU console does not advertise the expected "
                                     "RegisterListener(h) and SetUIInfo(qqiiuu) methods");
        }
        uiInfoApi_      = qemu::uiInfoApi(introspectionXml);
        if (uiInfoApi_ == qemu::UiInfoApi::Legacy)
            g_warning("QEMU lacks UIInfo.Apply and SetUIInfo2. Only size will be sent. "
                      "Guest refresh cannot follow the host and may revert to 60 Hz.");
        supportsScroll_ = qemu::introspectionHasMethodSignature(
            introspectionXml, "org.qemu.Display1.Mouse", "Scroll", "ii", "");
        g_message("Connected to QEMU display D-Bus console %s", consolePath_.c_str());
    } catch (...) {
        release();
        throw;
    }
}

UniqueFd QemuDbusClient::openChardev(const std::string &name, GCancellable *cancel) {
    if (mainConnection_ == nullptr || name.empty()) {
        return UniqueFd{};
    }

    GError *error   = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        mainConnection_, nullptr, DisplayRootPath, "org.freedesktop.DBus.ObjectManager",
        "GetManagedObjects", nullptr, G_VARIANT_TYPE("(a{oa{sa{sv}}})"), G_DBUS_CALL_FLAGS_NONE,
        DbusCallTimeoutMs, cancel, &error);
    if (reply == nullptr) {
        if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            throwGError("Querying QEMU D-Bus chardevs", error);
        }
        g_warning("Could not query QEMU D-Bus chardevs: %s",
                  error ? error->message : "unknown GIO error");
        g_clear_error(&error);
        return UniqueFd{};
    }

    using VariantPtr = std::unique_ptr<GVariant, decltype(&g_variant_unref)>;
    VariantPtr replyOwner(reply, &g_variant_unref);
    GVariant *objects = nullptr;
    g_variant_get(reply, "(@a{oa{sa{sv}}})", &objects);
    VariantPtr objectsOwner(objects, &g_variant_unref);

    std::string chardevPath;
    GVariantIter objectIter;
    g_variant_iter_init(&objectIter, objects);
    const gchar *objectPath = nullptr;
    GVariant *interfaces    = nullptr;
    while (g_variant_iter_next(&objectIter, "{&o@a{sa{sv}}}", &objectPath, &interfaces)) {
        VariantPtr ifacesOwner(interfaces, &g_variant_unref);
        GVariant *props =
            g_variant_lookup_value(interfaces, ChardevInterface, G_VARIANT_TYPE("a{sv}"));
        if (props == nullptr) {
            continue;
        }
        VariantPtr propsOwner(props, &g_variant_unref);
        const gchar *foundName = nullptr;
        if (g_variant_lookup(props, "Name", "&s", &foundName) && foundName != nullptr &&
            name == foundName) {
            chardevPath = objectPath;
            break;
        }
    }
    if (chardevPath.empty()) {
        return UniqueFd{};
    }

    int sockets[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) {
        throw std::runtime_error("socketpair(AF_UNIX) failed");
    }
    UniqueFd local(sockets[0]);
    UniqueFd remote(sockets[1]);

    GUnixFDList *fdList = g_unix_fd_list_new();
    const gint handle   = g_unix_fd_list_append(fdList, remote.get(), &error);
    remote.reset();
    if (handle < 0) {
        g_object_unref(fdList);
        throwGError("Adding chardev FD to D-Bus FD list", error);
    }

    GUnixFDList *returnedFds = nullptr;
    GVariant *registration   = g_dbus_connection_call_with_unix_fd_list_sync(
        mainConnection_, nullptr, chardevPath.c_str(), ChardevInterface, "Register",
        g_variant_new("(h)", handle), G_VARIANT_TYPE_UNIT, G_DBUS_CALL_FLAGS_NONE,
        DbusCallTimeoutMs, fdList, &returnedFds, cancel, &error);
    g_object_unref(fdList);
    if (returnedFds != nullptr) {
        g_object_unref(returnedFds);
    }
    if (registration == nullptr) {
        if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            throwGError("Registering QEMU D-Bus chardev", error);
        }
        g_warning("Could not register QEMU D-Bus chardev %s: %s", name.c_str(),
                  error ? error->message : "unknown GIO error");
        g_clear_error(&error);
        return UniqueFd{};
    }
    g_variant_unref(registration);
    g_message("Attached QEMU D-Bus chardev %s (%s)", name.c_str(), chardevPath.c_str());
    return local;
}

void QemuDbusClient::connectListener(GCancellable *cancel) {
    if (listenerConnection_ != nullptr) {
        return;
    }
    int sockets[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) {
        throw std::runtime_error("socketpair(AF_UNIX) failed");
    }

    GError *error       = nullptr;
    GUnixFDList *fdList = g_unix_fd_list_new();
    const gint handle   = g_unix_fd_list_append(fdList, sockets[1], &error);
    close(sockets[1]);
    sockets[1] = -1;
    if (handle < 0) {
        close(sockets[0]);
        g_object_unref(fdList);
        throwGError("Adding listener FD to D-Bus FD list", error);
    }

    GUnixFDList *returnedFds = nullptr;
    GVariant *registration   = g_dbus_connection_call_with_unix_fd_list_sync(
        mainConnection_, nullptr, consolePath_.c_str(), ConsoleInterface, "RegisterListener",
        g_variant_new("(h)", handle), G_VARIANT_TYPE_UNIT, G_DBUS_CALL_FLAGS_NONE,
        DbusCallTimeoutMs, fdList, &returnedFds, cancel, &error);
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
    listenerConnection_ = newQemuListenerPeerClient(G_IO_STREAM(listenerStream), &error, cancel);
    g_object_unref(listenerStream);
    if (listenerConnection_ == nullptr) {
        throwGError("Opening QEMU listener D-Bus connection", error);
    }
    g_dbus_connection_set_exit_on_close(listenerConnection_, FALSE);
}

QemuDbusClient::QemuDbusClient(GDBusConnection *listenerConnection)
    : listenerConnection_(listenerConnection ? G_DBUS_CONNECTION(g_object_ref(listenerConnection))
                                             : nullptr) {}

QemuDbusClient::~QemuDbusClient() {
    g_message("QEMU listener calls: Scanout=%" G_GUINT64_FORMAT ", Update=%" G_GUINT64_FORMAT
              ", ScanoutDMABUF=%" G_GUINT64_FORMAT ", UpdateDMABUF=%" G_GUINT64_FORMAT
              ", Disable=%" G_GUINT64_FORMAT ", MouseSet=%" G_GUINT64_FORMAT
              ", CursorDefine=%" G_GUINT64_FORMAT,
              softwareScanoutCalls_, softwareUpdateCalls_, dmaBufScanoutCalls_, dmaBufUpdateCalls_,
              disableCalls_, mouseSetCalls_, cursorDefineCalls_);
    if (registrations_ || presents_)
        g_message("DMABUF3 registrations=%" G_GUINT64_FORMAT " presents=%" G_GUINT64_FORMAT,
                  registrations_, presents_);
    release();
}

void QemuDbusClient::release() noexcept {
    cancelCapture();
    drainRead();
    discardOutstandingMethods("Viewer closing");
    if (poolRegistration_ && listenerConnection_) {
        g_dbus_connection_unregister_object(listenerConnection_, poolRegistration_);
        poolRegistration_ = 0;
    }
    if (listenerRegistration_ != 0 && listenerConnection_ != nullptr) {
        g_dbus_connection_unregister_object(listenerConnection_, listenerRegistration_);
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

void QemuDbusClient::setUIInfo(std::uint32_t width, std::uint32_t height,
                               std::uint32_t refreshMilliHz) {
    // QEMU may be synchronously registering a buffer on the listener
    // connection. Do not block the GUI thread waiting on the other connection.
    if (!refreshMilliHz) {
        g_warning("Refused UIInfo with an unknown refresh rate");
        return;
    }
    if (uiInfoApi_ == qemu::UiInfoApi::Apply) {
        GVariantDict info;
        g_variant_dict_init(&info, nullptr);
        g_variant_dict_insert(&info, "width", "u", width);
        g_variant_dict_insert(&info, "height", "u", height);
        g_variant_dict_insert(&info, "refresh_rate", "u", refreshMilliHz);
        traceFrame(0, "ui-apply", refreshMilliHz);
        callAsync("org.qemu.Display1.UIInfo", "Apply",
                  g_variant_new("(@a{sv})", g_variant_dict_end(&info)));
    } else if (uiInfoApi_ == qemu::UiInfoApi::SetUIInfo2) {
        traceFrame(0, "ui-info2", refreshMilliHz);
        callAsync(ConsoleInterface, "SetUIInfo2",
                  g_variant_new("(qqiiuuu)", 0, 0, 0, 0, width, height, refreshMilliHz));
    } else {
        traceFrame(0, "ui-legacy", width, height);
        callAsync(ConsoleInterface, "SetUIInfo",
                  g_variant_new("(qqiiuu)", 0, 0, 0, 0, width, height));
    }
}

} // namespace vqt

#include "dbus_peer.hpp"

namespace vqt {

GDBusConnection *newQemuListenerPeerClient(GIOStream *stream,
                                          GError **error)
{
    const auto flags = static_cast<GDBusConnectionFlags>(
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT
        | G_DBUS_CONNECTION_FLAGS_DELAY_MESSAGE_PROCESSING);
    return g_dbus_connection_new_sync(stream, nullptr, flags, nullptr, nullptr,
                                      error);
}

}

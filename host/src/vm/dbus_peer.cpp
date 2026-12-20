#include "vm/dbus_peer.hpp"

#include <stdexcept>
#include <string>

namespace vqt {

[[noreturn]] void throwGError(const char *operation, GError *error) {
  const std::string message =
      error == nullptr ? "unknown GIO error" : error->message;
  if (error != nullptr) {
    g_error_free(error);
  }
  throw std::runtime_error(std::string(operation) + ": " + message);
}


GDBusConnection *newQemuListenerPeerClient(GIOStream *stream,
                                          GError **error,
                                          GCancellable *cancel)
{
    const auto flags = static_cast<GDBusConnectionFlags>(
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT
        | G_DBUS_CONNECTION_FLAGS_DELAY_MESSAGE_PROCESSING);
    return g_dbus_connection_new_sync(stream, nullptr, flags, nullptr, cancel,
                                      error);
}

}

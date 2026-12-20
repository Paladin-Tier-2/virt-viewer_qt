#pragma once

#include <gio/gio.h>

namespace vqt {

[[noreturn]] void throwGError(const char *operation, GError *error);

GDBusConnection *newQemuListenerPeerClient(GIOStream *stream,
                                          GError **error,
                                          GCancellable *cancel = nullptr);

}

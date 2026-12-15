#pragma once

#include <gio/gio.h>

namespace vqt {

GDBusConnection *newQemuListenerPeerClient(GIOStream *stream,
                                          GError **error);

}

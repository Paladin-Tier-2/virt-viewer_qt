#pragma once

#include <QLocalServer>

namespace vqt {

// Keep server alive for the lifetime of the viewer. A connection is an
// activation request, with no command or configuration accepted from peers.
bool claimViewer(QLocalServer &server, const QString &uri,
                 const QString &domain);

} // namespace vqt

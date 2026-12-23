#include "clipboard/bridge_client.hpp"
#include "clipboard/wire.hpp"
#include "test_support.hpp"

#include <QClipboard>
#include <QCoreApplication>
#include <QGuiApplication>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

void writeAll(int fd, std::span<const std::uint8_t> data) {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t written = ::write(fd, data.data() + offset, data.size() - offset);
        CHECK(written > 0);
        offset += static_cast<std::size_t>(written);
    }
}

void setNonBlocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    CHECK(flags >= 0);
    CHECK(::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0);
}

bool waitFor(std::chrono::milliseconds timeout, const auto &predicate) {
    const auto deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        ::usleep(5000);
    }
    return predicate();
}

} // namespace

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    try {
        CHECK(!vqt::BridgeClient::fromFd(vqt::UniqueFd{}));

        int sockets[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
        vqt::UniqueFd peer(sockets[1]);
        setNonBlocking(peer.get());

        auto bridge = vqt::BridgeClient::fromFd(vqt::UniqueFd(sockets[0]));
        CHECK(bridge != nullptr);

        QClipboard *clipboard = QGuiApplication::clipboard();
        CHECK(clipboard != nullptr);

        const auto guestFrame = vqt::wire::encodeFrame(vqt::wire::ClipboardTextUtf8{"from-guest"});
        CHECK(std::holds_alternative<vqt::wire::Bytes>(guestFrame));
        writeAll(peer.get(), std::get<vqt::wire::Bytes>(guestFrame));

        CHECK(waitFor(std::chrono::seconds(2),
                      [&] { return clipboard->text() == QStringLiteral("from-guest"); }));

        // Guest-originated clipboard updates must not echo back over the socketpair.
        const auto quietDeadline = Clock::now() + std::chrono::milliseconds(80);
        while (Clock::now() < quietDeadline) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            pollfd pfd{peer.get(), POLLIN, 0};
            CHECK(::poll(&pfd, 1, 5) == 0);
        }

        clipboard->setText(QStringLiteral("from-host"), QClipboard::Clipboard);

        std::vector<std::uint8_t> received;
        std::string decodedText;
        CHECK(waitFor(std::chrono::seconds(2), [&] {
            std::uint8_t buf[256];
            for (;;) {
                const ssize_t n = ::read(peer.get(), buf, sizeof(buf));
                if (n <= 0) {
                    break;
                }
                received.insert(received.end(), buf, buf + n);
            }
            if (received.empty()) {
                return false;
            }
            const auto decoded = vqt::wire::decodeFrame(received);
            if (const auto *err = std::get_if<vqt::wire::FrameError>(&decoded)) {
                CHECK(*err == vqt::wire::FrameError::NeedMoreData);
                return false;
            }
            const auto &frame = std::get<vqt::wire::DecodedFrame>(decoded);
            const auto *text  = std::get_if<vqt::wire::ClipboardTextUtf8>(&frame.message);
            CHECK(text != nullptr);
            decodedText = text->text;
            return true;
        }));
        CHECK(decodedText == "from-host");

        // Peer disconnect must not trigger reconnect or fail on later host copies.
        peer.reset();
        const auto drainDeadline = Clock::now() + std::chrono::milliseconds(50);
        while (Clock::now() < drainDeadline) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            ::usleep(5000);
        }
        clipboard->setText(QStringLiteral("after-close"), QClipboard::Clipboard);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

        // Destroying a live BridgeClient while the peer is still connected must shut down cleanly.
        int liveSockets[2] = {-1, -1};
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, liveSockets) == 0);
        vqt::UniqueFd livePeer(liveSockets[1]);
        auto liveBridge = vqt::BridgeClient::fromFd(vqt::UniqueFd(liveSockets[0]));
        CHECK(liveBridge != nullptr);
        liveBridge.reset();
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

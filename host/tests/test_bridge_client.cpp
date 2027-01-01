#include "clipboard/bridge_client.hpp"
#include "clipboard/host_clipboard.hpp"
#include "clipboard/wire.hpp"
#include "test_support.hpp"

#include <QBuffer>
#include <QClipboard>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QImage>
#include <QMimeData>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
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

void sendFrame(int fd, const vqt::wire::Message &msg) {
    const auto encoded = vqt::wire::encodeFrame(msg);
    CHECK(std::holds_alternative<vqt::wire::Bytes>(encoded));
    writeAll(fd, std::get<vqt::wire::Bytes>(encoded));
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
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        ::usleep(2000);
    }
    return predicate();
}

struct PeerReader {
    int fd = -1;
    std::vector<std::uint8_t> buffer;

    std::optional<vqt::wire::Message> readMessage(std::chrono::milliseconds timeout) {
        std::optional<vqt::wire::Message> result;
        waitFor(timeout, [&] {
            std::uint8_t chunk[1024];
            for (;;) {
                const ssize_t n = ::read(fd, chunk, sizeof(chunk));
                if (n <= 0) {
                    break;
                }
                buffer.insert(buffer.end(), chunk, chunk + n);
            }
            if (buffer.empty()) {
                return false;
            }
            const auto decoded = vqt::wire::decodeFrame(buffer);
            if (const auto *err = std::get_if<vqt::wire::FrameError>(&decoded)) {
                CHECK(*err == vqt::wire::FrameError::NeedMoreData);
                return false;
            }
            const auto &frame = std::get<vqt::wire::DecodedFrame>(decoded);
            result            = frame.message;
            buffer.erase(buffer.begin(),
                         buffer.begin() + static_cast<std::ptrdiff_t>(frame.bytesConsumed));
            return true;
        });
        return result;
    }

    void assertQuiet(std::chrono::milliseconds duration) {
        const auto deadline = Clock::now() + duration;
        while (Clock::now() < deadline) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            pollfd pfd{fd, POLLIN, 0};
            CHECK(::poll(&pfd, 1, 5) == 0);
        }
    }
};

std::vector<std::uint8_t> makeValidPng() {
    QImage img(4, 3, QImage::Format_RGBA8888);
    img.fill(Qt::red);
    QByteArray out;
    QBuffer buf(&out);
    CHECK(buf.open(QIODevice::WriteOnly));
    CHECK(img.save(&buf, "PNG"));
    return std::vector<std::uint8_t>(out.begin(), out.end());
}

class FakeHostClipboard final : public vqt::HostClipboard {
  public:
    explicit FakeHostClipboard(bool lazy) : lazy_(lazy) {}

    ~FakeHostClipboard() override {
        if (invokeCallbacksOnDestroy) {
            if (auto done = std::move(pendingRead)) {
                done(std::nullopt);
            }
            if (callbacks_.onOfferCancelled) {
                callbacks_.onOfferCancelled();
            }
        }
    }

    void start(Callbacks callbacks) override { callbacks_ = std::move(callbacks); }

    bool supportsLazyOffer() const noexcept override { return lazy_; }

    void
    readSelection(std::uint8_t format,
                  std::function<void(std::optional<std::vector<std::uint8_t>>)> done) override {
        ++readCount;
        lastReadFormat = format;
        pendingRead    = std::move(done);
    }

    void setOffer(std::uint8_t formats) override {
        ++setOfferCount;
        lastOfferFormats = formats;
    }

    void completeTransfer(std::uint64_t transferId, std::vector<std::uint8_t> bytes) override {
        completedTransfers[transferId] = std::move(bytes);
    }

    void cancelTransfer(std::uint64_t transferId) override {
        cancelledTransfers.push_back(transferId);
    }

    void setData(std::uint8_t format, std::span<const std::uint8_t> bytes) override {
        lastSetFormat = format;
        lastSetData.assign(bytes.begin(), bytes.end());
    }

    Callbacks callbacks_;
    bool lazy_                    = true;
    bool invokeCallbacksOnDestroy = false;
    int readCount                 = 0;
    std::uint8_t lastReadFormat   = 0;
    std::function<void(std::optional<std::vector<std::uint8_t>>)> pendingRead;
    int setOfferCount             = 0;
    std::uint8_t lastOfferFormats = 0;
    std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> completedTransfers;
    std::vector<std::uint64_t> cancelledTransfers;
    std::uint8_t lastSetFormat = 0;
    std::vector<std::uint8_t> lastSetData;
};

void testLegacyQtClipboardPeer() {
    CHECK(!vqt::BridgeClient::fromFd(vqt::UniqueFd{}));

    int sockets[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
    vqt::UniqueFd peer(sockets[1]);
    setNonBlocking(peer.get());
    PeerReader reader{peer.get(), {}};

    auto bridge = vqt::BridgeClient::fromFd(vqt::UniqueFd(sockets[0]));
    CHECK(bridge != nullptr);

    // Host advertises lazy capability once on connect; a peer that does not
    // acknowledge stays in eager mode.
    const auto capsMsg = reader.readMessage(std::chrono::seconds(2));
    CHECK(capsMsg.has_value());
    CHECK((*capsMsg == vqt::wire::Message{vqt::wire::ClipboardCaps{vqt::wire::Features, false}}));

    QClipboard *clipboard = QGuiApplication::clipboard();
    CHECK(clipboard != nullptr);

    sendFrame(peer.get(), vqt::wire::ClipboardTextUtf8{"from-guest"});
    CHECK(waitFor(std::chrono::seconds(2),
                  [&] { return clipboard->text() == QStringLiteral("from-guest"); }));

    // Guest-originated clipboard updates must not echo back over the socketpair.
    reader.assertQuiet(std::chrono::milliseconds(80));

    clipboard->setText(QStringLiteral("from-host"), QClipboard::Clipboard);
    const auto hostMsg = reader.readMessage(std::chrono::seconds(2));
    CHECK(hostMsg.has_value());
    CHECK((*hostMsg == vqt::wire::Message{vqt::wire::ClipboardTextUtf8{"from-host"}}));

    // Direct PNG bytes on QClipboard pass through without re-encoding.
    const auto png = makeValidPng();
    auto *mime     = new QMimeData();
    mime->setData(
        QStringLiteral("image/png"),
        QByteArray(reinterpret_cast<const char *>(png.data()), static_cast<qsizetype>(png.size())));
    clipboard->setMimeData(mime, QClipboard::Clipboard);
    const auto imgMsg = reader.readMessage(std::chrono::seconds(2));
    CHECK(imgMsg.has_value());
    CHECK((*imgMsg == vqt::wire::Message{vqt::wire::ClipboardImagePng{png}}));

    // Non-PNG QImage on QClipboard encodes off-thread via AsyncPngEncoder.
    QImage rawImg(6, 5, QImage::Format_RGBA8888);
    rawImg.fill(Qt::blue);
    clipboard->setImage(rawImg, QClipboard::Clipboard);
    const auto encodedImgMsg = reader.readMessage(std::chrono::seconds(3));
    CHECK(encodedImgMsg.has_value());
    CHECK(std::holds_alternative<vqt::wire::ClipboardImagePng>(*encodedImgMsg));
    CHECK(vqt::validPngPayload(std::get<vqt::wire::ClipboardImagePng>(*encodedImgMsg).png));

    // Peer disconnect must not fail on later host copies.
    peer.reset();
    const auto drainDeadline = Clock::now() + std::chrono::milliseconds(50);
    while (Clock::now() < drainDeadline) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        ::usleep(2000);
    }
    clipboard->setText(QStringLiteral("after-close"), QClipboard::Clipboard);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

    // Destroying a live BridgeClient while connected shuts down cleanly.
    int liveSockets[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, liveSockets) == 0);
    vqt::UniqueFd livePeer(liveSockets[1]);
    auto liveBridge = vqt::BridgeClient::fromFd(vqt::UniqueFd(liveSockets[0]));
    CHECK(liveBridge != nullptr);
    liveBridge.reset();
}

void testLazyHostAndGuestClipboard() {
    int sockets[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
    vqt::UniqueFd peer(sockets[1]);
    setNonBlocking(peer.get());
    PeerReader reader{peer.get(), {}};

    auto fakePtr = std::make_unique<FakeHostClipboard>(true);
    auto *fake   = fakePtr.get();
    auto bridge = vqt::BridgeClient::fromFd(vqt::UniqueFd(sockets[0]), nullptr, std::move(fakePtr));
    CHECK(bridge != nullptr);

    // Complete capability handshake without ping-pong.
    const auto caps = reader.readMessage(std::chrono::seconds(2));
    CHECK(caps.has_value());
    CHECK((*caps == vqt::wire::Message{vqt::wire::ClipboardCaps{vqt::wire::Features, false}}));
    sendFrame(peer.get(), vqt::wire::ClipboardCaps{vqt::wire::FeatureLazy, true});
    reader.assertQuiet(std::chrono::milliseconds(40));

    // Host selection change sends only a 17-byte offer and never reads eagerly.
    fake->callbacks_.onSelectionChanged(vqt::wire::FormatMask);
    const auto hostOffer = reader.readMessage(std::chrono::seconds(2));
    CHECK(hostOffer.has_value());
    CHECK(
        (*hostOffer == vqt::wire::Message{vqt::wire::ClipboardOffer{1, vqt::wire::LegacyFormats}}));
    CHECK(fake->readCount == 0);

    // Guest requests image -> host reads asynchronously and replies with ClipboardData.
    const auto png = makeValidPng();
    sendFrame(peer.get(), vqt::wire::ClipboardRequest{1, vqt::wire::FormatImagePng});
    CHECK(waitFor(std::chrono::seconds(2), [&] { return fake->readCount == 1; }));
    CHECK(fake->lastReadFormat == vqt::wire::FormatImagePng);
    auto done = std::move(fake->pendingRead);
    done(png);
    const auto hostData = reader.readMessage(std::chrono::seconds(2));
    CHECK(hostData.has_value());
    CHECK((*hostData == vqt::wire::Message{vqt::wire::ClipboardData{
                            1, vqt::wire::FormatImagePng, vqt::wire::DataStatus::Ok, png}}));

    // Stale generation returns Unavailable immediately without reading host clipboard.
    sendFrame(peer.get(), vqt::wire::ClipboardRequest{99, vqt::wire::FormatText});
    const auto staleReply = reader.readMessage(std::chrono::seconds(2));
    CHECK(staleReply.has_value());
    CHECK((*staleReply == vqt::wire::Message{vqt::wire::ClipboardData{
                              99, vqt::wire::FormatText, vqt::wire::DataStatus::Unavailable, {}}}));
    CHECK(fake->readCount == 1);

    // Failed/timed-out host read replies Unavailable immediately so Windows never hangs.
    sendFrame(peer.get(), vqt::wire::ClipboardRequest{1, vqt::wire::FormatText});
    CHECK(waitFor(std::chrono::seconds(2), [&] { return fake->readCount == 2; }));
    std::move(fake->pendingRead)(std::nullopt);
    const auto failedReply = reader.readMessage(std::chrono::seconds(2));
    CHECK(failedReply.has_value());
    CHECK((*failedReply == vqt::wire::Message{vqt::wire::ClipboardData{
                               1, vqt::wire::FormatText, vqt::wire::DataStatus::Unavailable, {}}}));

    // Guest offer advertises formats on Wayland with zero eager fetch.
    sendFrame(peer.get(), vqt::wire::ClipboardOffer{7, vqt::wire::FormatImagePng});
    CHECK(waitFor(std::chrono::seconds(2), [&] { return fake->setOfferCount == 1; }));
    CHECK(fake->lastOfferFormats == vqt::wire::FormatImagePng);
    reader.assertQuiet(std::chrono::milliseconds(40));

    // Two concurrent host pastes coalesce into a single ClipboardRequest.
    fake->callbacks_.onTransferRequest(101, vqt::wire::FormatImagePng);
    fake->callbacks_.onTransferRequest(102, vqt::wire::FormatImagePng);
    const auto guestReq = reader.readMessage(std::chrono::seconds(2));
    CHECK(guestReq.has_value());
    CHECK((*guestReq ==
           vqt::wire::Message{vqt::wire::ClipboardRequest{7, vqt::wire::FormatImagePng}}));
    reader.assertQuiet(std::chrono::milliseconds(40));

    sendFrame(peer.get(), vqt::wire::ClipboardData{7, vqt::wire::FormatImagePng,
                                                   vqt::wire::DataStatus::Ok, png});
    CHECK(waitFor(std::chrono::seconds(2), [&] { return fake->completedTransfers.size() == 2; }));
    CHECK(fake->completedTransfers.at(101) == png);
    CHECK(fake->completedTransfers.at(102) == png);

    // Subsequent paste of the same guest generation hits the local cache with zero wire I/O.
    fake->callbacks_.onTransferRequest(103, vqt::wire::FormatImagePng);
    CHECK(fake->completedTransfers.at(103) == png);
    reader.assertQuiet(std::chrono::milliseconds(40));

    // Unavailable reply cancels pending transfer fd cleanly.
    sendFrame(peer.get(), vqt::wire::ClipboardOffer{8, vqt::wire::FormatText});
    CHECK(waitFor(std::chrono::seconds(2), [&] { return fake->setOfferCount == 2; }));
    fake->callbacks_.onTransferRequest(104, vqt::wire::FormatText);
    const auto textReq = reader.readMessage(std::chrono::seconds(2));
    CHECK(textReq.has_value());
    CHECK((*textReq == vqt::wire::Message{vqt::wire::ClipboardRequest{8, vqt::wire::FormatText}}));
    sendFrame(peer.get(), vqt::wire::ClipboardData{
                              8, vqt::wire::FormatText, vqt::wire::DataStatus::Unavailable, {}});
    CHECK(waitFor(std::chrono::seconds(2), [&] {
        return fake->cancelledTransfers.size() == 1 && fake->cancelledTransfers[0] == 104;
    }));

    // Transport disconnect cancels any in-flight host transfer so pasting apps never hang.
    fake->callbacks_.onTransferRequest(105, vqt::wire::FormatText);
    CHECK(reader.readMessage(std::chrono::seconds(2)).has_value());
    peer.reset();
    CHECK(waitFor(std::chrono::seconds(2), [&] {
        return fake->cancelledTransfers.size() == 2 && fake->cancelledTransfers[1] == 105;
    }));
}

void testLazyGuestWithNonLazyHostFallback() {
    int sockets[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
    vqt::UniqueFd peer(sockets[1]);
    setNonBlocking(peer.get());
    PeerReader reader{peer.get(), {}};

    auto fakePtr = std::make_unique<FakeHostClipboard>(false);
    auto *fake   = fakePtr.get();
    auto bridge = vqt::BridgeClient::fromFd(vqt::UniqueFd(sockets[0]), nullptr, std::move(fakePtr));
    CHECK(bridge != nullptr);
    CHECK(reader.readMessage(std::chrono::seconds(2)).has_value());

    sendFrame(peer.get(), vqt::wire::ClipboardOffer{3, vqt::wire::FormatText});
    const auto req = reader.readMessage(std::chrono::seconds(2));
    CHECK(req.has_value());
    CHECK((*req == vqt::wire::Message{vqt::wire::ClipboardRequest{3, vqt::wire::FormatText}}));

    // Even if supportsLazyOffer() flips true while the eager fetch is in flight,
    // the reply must still be delivered eagerly via setData().
    fake->lazy_ = true;

    const std::string payload = "lazy-to-qt";
    sendFrame(peer.get(),
              vqt::wire::ClipboardData{3, vqt::wire::FormatText, vqt::wire::DataStatus::Ok,
                                       vqt::wire::Bytes(payload.begin(), payload.end())});
    CHECK(waitFor(std::chrono::seconds(2),
                  [&] { return fake->lastSetFormat == vqt::wire::FormatText; }));
    CHECK(std::string(fake->lastSetData.begin(), fake->lastSetData.end()) == payload);
}

void testQtHtml() {
    using namespace vqt::wire;
    using namespace std::chrono_literals;
    int sockets[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
    vqt::UniqueFd peer(sockets[1]);
    setNonBlocking(peer.get());
    PeerReader reader{peer.get(), {}};
    auto bridge =
        vqt::BridgeClient::fromFd(vqt::UniqueFd(sockets[0]), nullptr, vqt::createQtClipboard());
    CHECK((reader.readMessage(2s) == Message{ClipboardCaps{Features, false}}));
    sendFrame(peer.get(), ClipboardCaps{Features, false});
    CHECK((reader.readMessage(2s) == Message{ClipboardCaps{Features, true}}));
    auto *clipboard = QGuiApplication::clipboard();
    auto *data      = new QMimeData();
    data->setHtml(QStringLiteral("<b>π</b>"));
    data->setText(QStringLiteral("π"));
    clipboard->setMimeData(data);
    CHECK((reader.readMessage(2s) == Message{ClipboardOffer{1, FormatHtml | FormatText}}));
    sendFrame(peer.get(), ClipboardRequest{1, FormatHtml});
    const Bytes html{'<', 'b', '>', 0xcf, 0x80, '<', '/', 'b', '>'};
    CHECK((reader.readMessage(2s) == Message{ClipboardData{1, FormatHtml, DataStatus::Ok, html}}));
    sendFrame(peer.get(), ClipboardOffer{11, FormatHtml});
    CHECK((reader.readMessage(2s) == Message{ClipboardRequest{11, FormatHtml}}));
    sendFrame(peer.get(), ClipboardData{11, FormatHtml, DataStatus::Ok, {'<', 'b', 'r', '>'}});
    CHECK(waitFor(2s, [&] { return clipboard->mimeData()->html() == QStringLiteral("<br>"); }));
    reader.assertQuiet(40ms);
    auto *newCopy = new QMimeData();
    newCopy->setHtml(QStringLiteral("<br>"));
    newCopy->setText(QStringLiteral("new plain fallback"));
    clipboard->setMimeData(newCopy);
    CHECK((reader.readMessage(2s) == Message{ClipboardOffer{3, FormatHtml | FormatText}}));
}

void testNegotiatedHtml() {
    using namespace vqt::wire;
    using namespace std::chrono_literals;
    int sockets[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
    vqt::UniqueFd peer(sockets[1]);
    setNonBlocking(peer.get());
    PeerReader reader{peer.get(), {}};
    auto fakePtr = std::make_unique<FakeHostClipboard>(true);
    auto *fake   = fakePtr.get();
    auto bridge = vqt::BridgeClient::fromFd(vqt::UniqueFd(sockets[0]), nullptr, std::move(fakePtr));
    CHECK((reader.readMessage(2s) == Message{ClipboardCaps{Features, false}}));
    sendFrame(peer.get(), ClipboardCaps{Features, false});
    CHECK((reader.readMessage(2s) == Message{ClipboardCaps{Features, true}}));
    fake->callbacks_.onSelectionChanged(FormatMask);
    CHECK((reader.readMessage(2s) == Message{ClipboardOffer{1, FormatMask}}));
    CHECK(fake->readCount == 0);
    const Bytes html{'<', 'b', '>', 0xcf, 0x80, '<', '/', 'b', '>'};
    sendFrame(peer.get(), ClipboardRequest{1, FormatHtml});
    CHECK(waitFor(2s, [&] { return fake->readCount == 1; }));
    CHECK(fake->lastReadFormat == FormatHtml);
    std::move(fake->pendingRead)(html);
    CHECK((reader.readMessage(2s) == Message{ClipboardData{1, FormatHtml, DataStatus::Ok, html}}));
    sendFrame(peer.get(), ClipboardRequest{1, FormatHtml});
    CHECK(waitFor(2s, [&] { return fake->readCount == 2; }));
    fake->callbacks_.onSelectionChanged(FormatText);
    std::move(fake->pendingRead)(html);
    CHECK((reader.readMessage(2s) == Message{ClipboardOffer{2, FormatText}}));
    CHECK((reader.readMessage(2s) ==
           Message{ClipboardData{1, FormatHtml, DataStatus::Unavailable, {}}}));

    sendFrame(peer.get(), ClipboardOffer{12, FormatMask});
    CHECK(waitFor(2s, [&] { return fake->lastOfferFormats == FormatMask; }));
    fake->callbacks_.onTransferRequest(1, FormatHtml);
    CHECK((reader.readMessage(2s) == Message{ClipboardRequest{12, FormatHtml}}));
    sendFrame(peer.get(), ClipboardData{12, FormatHtml, DataStatus::Ok, html});
    CHECK(waitFor(2s, [&] { return fake->completedTransfers[1] == html; }));
    fake->callbacks_.onTransferRequest(2, FormatHtml);
    CHECK(fake->completedTransfers[2] == html);
    fake->callbacks_.onTransferRequest(3, FormatImagePng);
    CHECK((reader.readMessage(2s) == Message{ClipboardRequest{12, FormatImagePng}}));
    sendFrame(peer.get(), ClipboardCaps{FeatureLazy, false});
    CHECK((reader.readMessage(2s) == Message{ClipboardCaps{Features, true}}));
    fake->callbacks_.onSelectionChanged(FormatMask);
    const auto legacy = reader.readMessage(2s);
    CHECK(legacy && std::get<ClipboardOffer>(*legacy).formats == LegacyFormats);
}

void testLazyEdgeCasesAndLifecycle() {
    int sockets[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == 0);
    vqt::UniqueFd peer(sockets[1]);
    setNonBlocking(peer.get());
    PeerReader reader{peer.get(), {}};

    auto fakePtr = std::make_unique<FakeHostClipboard>(true);
    auto *fake   = fakePtr.get();
    auto bridge = vqt::BridgeClient::fromFd(vqt::UniqueFd(sockets[0]), nullptr, std::move(fakePtr));
    CHECK(bridge != nullptr);
    CHECK(reader.readMessage(std::chrono::seconds(2)).has_value());
    sendFrame(peer.get(), vqt::wire::ClipboardCaps{vqt::wire::FeatureLazy, true});
    reader.assertQuiet(std::chrono::milliseconds(30));

    // Host publishes an offer, then guest takes over with generation 0:
    // a racing ClipboardRequest for the old host generation must immediately
    // receive Unavailable without reading back from the host clipboard.
    fake->callbacks_.onSelectionChanged(vqt::wire::FormatText);
    const auto hostOffer = reader.readMessage(std::chrono::seconds(2));
    CHECK(hostOffer.has_value());
    CHECK((*hostOffer == vqt::wire::Message{vqt::wire::ClipboardOffer{1, vqt::wire::FormatText}}));

    sendFrame(peer.get(), vqt::wire::ClipboardOffer{0, vqt::wire::FormatImagePng});
    CHECK(waitFor(std::chrono::seconds(2), [&] { return fake->setOfferCount == 1; }));
    CHECK(fake->lastOfferFormats == vqt::wire::FormatImagePng);

    sendFrame(peer.get(), vqt::wire::ClipboardRequest{1, vqt::wire::FormatText});
    const auto racingReply = reader.readMessage(std::chrono::seconds(2));
    CHECK(racingReply.has_value());
    CHECK((*racingReply == vqt::wire::Message{vqt::wire::ClipboardData{
                               1, vqt::wire::FormatText, vqt::wire::DataStatus::Unavailable, {}}}));
    CHECK(fake->readCount == 0);

    // Invalid PNG bytes (valid signature, missing IHDR) cancel pending host transfers.
    fake->callbacks_.onTransferRequest(201, vqt::wire::FormatImagePng);
    const auto imgReq = reader.readMessage(std::chrono::seconds(2));
    CHECK(imgReq.has_value());
    CHECK(
        (*imgReq == vqt::wire::Message{vqt::wire::ClipboardRequest{0, vqt::wire::FormatImagePng}}));
    const vqt::wire::Bytes truncatedPng{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00};
    sendFrame(peer.get(), vqt::wire::ClipboardData{0, vqt::wire::FormatImagePng,
                                                   vqt::wire::DataStatus::Ok, truncatedPng});
    CHECK(waitFor(std::chrono::seconds(2), [&] {
        return fake->cancelledTransfers.size() == 1 && fake->cancelledTransfers[0] == 201;
    }));

    // onOfferCancelled clears guest offer state and cancels pending transfers.
    fake->callbacks_.onTransferRequest(202, vqt::wire::FormatImagePng);
    CHECK(reader.readMessage(std::chrono::seconds(2)).has_value());
    fake->callbacks_.onOfferCancelled();
    CHECK(fake->cancelledTransfers.size() == 2 && fake->cancelledTransfers[1] == 202);
    fake->callbacks_.onTransferRequest(203, vqt::wire::FormatImagePng);
    CHECK(fake->cancelledTransfers.size() == 3 && fake->cancelledTransfers[2] == 203);
    reader.assertQuiet(std::chrono::milliseconds(30));

    // Guest restart (unacknowledged ClipboardCaps) clears host offer & pending transfers
    // and sends an acknowledgement back.
    sendFrame(peer.get(), vqt::wire::ClipboardOffer{5, vqt::wire::FormatText});
    CHECK(waitFor(std::chrono::seconds(2), [&] { return fake->setOfferCount == 2; }));
    fake->callbacks_.onTransferRequest(204, vqt::wire::FormatText);
    CHECK(reader.readMessage(std::chrono::seconds(2)).has_value());
    sendFrame(peer.get(), vqt::wire::ClipboardCaps{vqt::wire::FeatureLazy, false});
    const auto ackMsg = reader.readMessage(std::chrono::seconds(2));
    CHECK(ackMsg.has_value());
    CHECK((*ackMsg == vqt::wire::Message{vqt::wire::ClipboardCaps{vqt::wire::Features, true}}));
    CHECK(fake->setOfferCount == 3 && fake->lastOfferFormats == 0);
    CHECK(fake->cancelledTransfers.size() == 4 && fake->cancelledTransfers[3] == 204);

    // Destroying BridgeClient while a readSelection callback is pending and while
    // HostClipboard fires callbacks in its destructor must tear down safely.
    fake->callbacks_.onSelectionChanged(vqt::wire::FormatText);
    const auto finalOffer = reader.readMessage(std::chrono::seconds(2));
    CHECK(finalOffer.has_value());
    CHECK(std::holds_alternative<vqt::wire::ClipboardOffer>(*finalOffer));
    const auto finalGen = std::get<vqt::wire::ClipboardOffer>(*finalOffer).generation;
    sendFrame(peer.get(), vqt::wire::ClipboardRequest{finalGen, vqt::wire::FormatText});
    CHECK(waitFor(std::chrono::seconds(2), [&] { return fake->readCount == 1; }));
    fake->invokeCallbacksOnDestroy = true;
    bridge.reset();
}

} // namespace

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    try {
        testLegacyQtClipboardPeer();
        testLazyHostAndGuestClipboard();
        testLazyGuestWithNonLazyHostFallback();
        testQtHtml();
        testNegotiatedHtml();
        testLazyEdgeCasesAndLifecycle();
        std::cout << "test_bridge_client: OK\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

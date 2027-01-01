#include "clipboard/host_clipboard.hpp"
#include "clipboard/wire.hpp"
#include "ext-data-control-client.h"
#include "test_support.hpp"
#include "unique_fd.hpp"

#include <QBuffer>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QImage>
#include <QTimer>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <wayland-client.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

std::vector<std::uint8_t> encodeImage(int w, int h, const char *format) {
    QImage img(w, h, QImage::Format_RGBA8888);
    std::uint32_t state = 0x12345678U;
    for (int y = 0; y < h; ++y) {
        auto *line = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            line[x * 4 + 0] = static_cast<std::uint8_t>(state & 0xffU);
            line[x * 4 + 1] = static_cast<std::uint8_t>((state >> 8) & 0xffU);
            line[x * 4 + 2] = static_cast<std::uint8_t>((state >> 16) & 0xffU);
            line[x * 4 + 3] = 255;
        }
    }
    QByteArray out;
    QBuffer buf(&out);
    CHECK(buf.open(QIODevice::WriteOnly));
    CHECK(img.save(&buf, format));
    return std::vector<std::uint8_t>(out.begin(), out.end());
}

// Second independent Wayland client used to act as another desktop application
// inside a real Wayland compositor (such as headless kwin_wayland --virtual).
struct PeerClient {
    wl_display *display                  = nullptr;
    wl_registry *registry                = nullptr;
    wl_seat *seat                        = nullptr;
    ext_data_control_manager_v1 *manager = nullptr;
    ext_data_control_device_v1 *device   = nullptr;

    struct AsyncWriter {
        vqt::UniqueFd fd;
        std::vector<std::uint8_t> bytes;
        std::size_t offset = 0;
    };

    ext_data_control_source_v1 *source = nullptr;
    bool hangOnSend                    = false;
    std::vector<vqt::UniqueFd> heldFds;
    std::vector<AsyncWriter> writers;
    std::unordered_map<std::string, std::vector<std::uint8_t>> offerPayloads;

    ext_data_control_offer_v1 *currentOffer = nullptr;
    std::vector<std::string> currentMimes;
    std::unordered_map<ext_data_control_offer_v1 *, std::vector<std::string>> pendingOffers;
    int selectionCount = 0;

    ~PeerClient() {
        heldFds.clear();
        writers.clear();
        if (source) ext_data_control_source_v1_destroy(source);
        if (currentOffer) ext_data_control_offer_v1_destroy(currentOffer);
        for (auto &[o, _] : pendingOffers)
            ext_data_control_offer_v1_destroy(o);
        if (device) ext_data_control_device_v1_destroy(device);
        if (manager) ext_data_control_manager_v1_destroy(manager);
        if (seat) wl_seat_destroy(seat);
        if (registry) wl_registry_destroy(registry);
        if (display) wl_display_disconnect(display);
    }

    bool connect() {
        display = wl_display_connect(nullptr);
        if (!display) return false;
        static const wl_registry_listener regListener{
            [](void *data, wl_registry *reg, uint32_t name, const char *iface, uint32_t) {
            auto &self = *static_cast<PeerClient *>(data);
            if (!self.seat && std::strcmp(iface, wl_seat_interface.name) == 0) {
                self.seat =
                    static_cast<wl_seat *>(wl_registry_bind(reg, name, &wl_seat_interface, 1));
            } else if (!self.manager &&
                       std::strcmp(iface, ext_data_control_manager_v1_interface.name) == 0) {
                self.manager = static_cast<ext_data_control_manager_v1 *>(
                    wl_registry_bind(reg, name, &ext_data_control_manager_v1_interface, 1));
            }
        }, [](void *, wl_registry *, uint32_t) {}};
        registry = wl_display_get_registry(display);
        wl_registry_add_listener(registry, &regListener, this);
        wl_display_roundtrip(display);
        if (!seat || !manager) return false;

        device = ext_data_control_manager_v1_get_data_device(manager, seat);
        static const ext_data_control_offer_v1_listener offerListener{
            [](void *data, ext_data_control_offer_v1 *offer, const char *mime) {
            auto &self = *static_cast<PeerClient *>(data);
            if (auto it = self.pendingOffers.find(offer); it != self.pendingOffers.end() && mime) {
                it->second.emplace_back(mime);
            }
        }};
        static const ext_data_control_device_v1_listener devListener{
            [](void *data, ext_data_control_device_v1 *, ext_data_control_offer_v1 *offer) {
            auto &self = *static_cast<PeerClient *>(data);
            if (!offer) return;
            self.pendingOffers.emplace(offer, std::vector<std::string>{});
            ext_data_control_offer_v1_add_listener(offer, &offerListener, data);
        }, [](void *data, ext_data_control_device_v1 *, ext_data_control_offer_v1 *offer) {
            auto &self = *static_cast<PeerClient *>(data);
            if (self.currentOffer) ext_data_control_offer_v1_destroy(self.currentOffer);
            self.currentOffer = offer;
            self.currentMimes.clear();
            if (offer) {
                if (auto it = self.pendingOffers.find(offer); it != self.pendingOffers.end()) {
                    self.currentMimes = std::move(it->second);
                    self.pendingOffers.erase(it);
                }
            }
            ++self.selectionCount;
        }, [](void *, ext_data_control_device_v1 *) {
        }, [](void *data, ext_data_control_device_v1 *, ext_data_control_offer_v1 *offer) {
            auto &self = *static_cast<PeerClient *>(data);
            if (offer) {
                self.pendingOffers.erase(offer);
                ext_data_control_offer_v1_destroy(offer);
            }
        }};
        ext_data_control_device_v1_add_listener(device, &devListener, this);
        wl_display_roundtrip(display);
        return true;
    }

    void pumpWriters() {
        for (std::size_t i = 0; i < writers.size();) {
            auto &w = writers[i];
            while (w.offset < w.bytes.size()) {
                const ssize_t n =
                    ::write(w.fd.get(), w.bytes.data() + w.offset, w.bytes.size() - w.offset);
                if (n > 0) {
                    w.offset += static_cast<std::size_t>(n);
                    continue;
                }
                if (n < 0 && errno == EINTR) {
                    continue;
                }
                if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    break;
                }
                w.offset = w.bytes.size();
                break;
            }
            if (w.offset >= w.bytes.size()) {
                writers.erase(writers.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
    }

    void pump() {
        pumpWriters();
        wl_display_flush(display);
        if (wl_display_prepare_read(display) == 0) {
            pollfd pfd{wl_display_get_fd(display), POLLIN, 0};
            if (::poll(&pfd, 1, 0) > 0) {
                wl_display_read_events(display);
            } else {
                wl_display_cancel_read(display);
            }
        }
        wl_display_dispatch_pending(display);
        pumpWriters();
    }

    void publish(std::unordered_map<std::string, std::vector<std::uint8_t>> payloads,
                 bool hang = false) {
        heldFds.clear();
        writers.clear();
        ext_data_control_source_v1 *oldSource = source;
        offerPayloads                         = std::move(payloads);
        hangOnSend                            = hang;
        source = ext_data_control_manager_v1_create_data_source(manager);
        static const ext_data_control_source_v1_listener srcListener{
            [](void *data, ext_data_control_source_v1 *, const char *mime, int32_t fd) {
            auto &self = *static_cast<PeerClient *>(data);
            if (self.hangOnSend) {
                self.heldFds.emplace_back(fd);
                return;
            }
            vqt::UniqueFd out(fd);
            auto it = self.offerPayloads.find(mime ? mime : "");
            if (it == self.offerPayloads.end()) return;
            const int flags = ::fcntl(out.get(), F_GETFL, 0);
            if (flags >= 0) {
                ::fcntl(out.get(), F_SETFL, flags | O_NONBLOCK);
            }
            self.writers.push_back(AsyncWriter{std::move(out), it->second, 0});
            self.pumpWriters();
        }, [](void *data, ext_data_control_source_v1 *src) {
            auto &self = *static_cast<PeerClient *>(data);
            if (self.source == src) {
                ext_data_control_source_v1_destroy(src);
                self.source = nullptr;
            }
        }};
        ext_data_control_source_v1_add_listener(source, &srcListener, this);
        for (const auto &[mime, _] : offerPayloads) {
            ext_data_control_source_v1_offer(source, mime.c_str());
        }
        ext_data_control_device_v1_set_selection(device, source);
        if (oldSource) {
            ext_data_control_source_v1_destroy(oldSource);
        }
        wl_display_flush(display);
    }

    vqt::UniqueFd startReceive(const char *mime) {
        CHECK(currentOffer != nullptr);
        int fds[2] = {-1, -1};
        CHECK(::pipe2(fds, O_NONBLOCK | O_CLOEXEC) == 0);
        ext_data_control_offer_v1_receive(currentOffer, mime, fds[1]);
        wl_display_flush(display);
        ::close(fds[1]);
        return vqt::UniqueFd(fds[0]);
    }
};

void pumpBoth(PeerClient &peer, std::chrono::milliseconds timeout, const auto &predicate) {
    const auto deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        peer.pump();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        if (predicate()) return;
        ::usleep(2000);
    }
    peer.pump();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
}

} // namespace

int main(int argc, char **argv) {
    std::signal(SIGPIPE, SIG_IGN);
    if (!qEnvironmentVariableIsSet("WAYLAND_DISPLAY") ||
        !qEnvironmentVariableIsSet("VQT_TEST_WAYLAND_CLIPBOARD")) {
        return 77;
    }
    qputenv("QT_QPA_PLATFORM", "wayland");
    QGuiApplication app(argc, argv);

    PeerClient peer;
    if (!peer.connect()) {
        return 77;
    }

    try {
        auto clip = vqt::createHostClipboard();
        CHECK(clip != nullptr);

        int selectionEvents      = 0;
        std::uint8_t lastFormats = 0;
        std::vector<std::pair<std::uint64_t, std::uint8_t>> transferRequests;
        int cancelEvents = 0;

        vqt::HostClipboard::Callbacks cb;
        cb.onSelectionChanged = [&](std::uint8_t formats) {
            ++selectionEvents;
            lastFormats = formats;
        };
        cb.onTransferRequest = [&](std::uint64_t id, std::uint8_t fmt) {
            transferRequests.emplace_back(id, fmt);
        };
        cb.onOfferCancelled = [&] { ++cancelEvents; };
        clip->start(std::move(cb));

        // Let initial wl_registry + wl_display_sync + initial selection settle.
        const auto settleEnd = Clock::now() + std::chrono::milliseconds(150);
        pumpBoth(peer, std::chrono::milliseconds(200), [&] { return Clock::now() >= settleEnd; });
        CHECK(clip->supportsLazyOffer());
        CHECK(selectionEvents == 0);

        // 1. Peer publishes UTF-8 text (including RFC parameter whitespace after ';') ->
        //    WaylandClipboard notifies and reads asynchronously.
        const std::string text = "wayland-async-π";
        int prevSelections     = selectionEvents;
        peer.publish(
            {{"text/plain; charset=utf-8", std::vector<std::uint8_t>(text.begin(), text.end())}});
        pumpBoth(peer, std::chrono::seconds(2), [&] {
            return selectionEvents > prevSelections && lastFormats == vqt::wire::FormatText;
        });
        CHECK(selectionEvents > prevSelections && lastFormats == vqt::wire::FormatText);

        std::optional<std::vector<std::uint8_t>> readOut;
        bool readDone = false;
        clip->readSelection(vqt::wire::FormatText, [&](auto data) {
            readOut  = std::move(data);
            readDone = true;
        });
        pumpBoth(peer, std::chrono::seconds(2), [&] { return readDone; });
        CHECK(readDone && readOut.has_value());
        CHECK(std::string(readOut->begin(), readOut->end()) == text);

        const vqt::wire::Bytes html{'<', 'b', '>', 0xcf, 0x80, '<', '/', 'b', '>'};
        auto terminated = html;
        terminated.push_back(0);
        prevSelections = selectionEvents;
        peer.publish({{"text/html; charset=\"UTF-8\"", terminated}, {"text/plain", {'p'}}});
        pumpBoth(peer, std::chrono::seconds(2), [&] { return selectionEvents > prevSelections; });
        CHECK(lastFormats == (vqt::wire::FormatText | vqt::wire::FormatHtml));
        readDone = false;
        clip->readSelection(vqt::wire::FormatHtml, [&](auto data) {
            readOut  = std::move(data);
            readDone = true;
        });
        pumpBoth(peer, std::chrono::seconds(2), [&] { return readDone; });
        CHECK(readDone && readOut == html);

        // Don't satisfy an old request from a newer rich selection.
        prevSelections = selectionEvents;
        peer.publish({{"text/html", html}, {"text/plain", {'p'}}}, /*hang=*/true);
        pumpBoth(peer, std::chrono::seconds(2), [&] { return selectionEvents > prevSelections; });
        CHECK(selectionEvents > prevSelections);
        readDone = false;
        clip->readSelection(vqt::wire::FormatHtml, [&](auto data) {
            readOut  = std::move(data);
            readDone = true;
        });
        prevSelections = selectionEvents;
        peer.publish({{"text/html", {'z'}}, {"text/plain", {'z'}}});
        pumpBoth(peer, std::chrono::seconds(2),
                 [&] { return readDone && selectionEvents > prevSelections; });
        CHECK(readDone && !readOut.has_value() && selectionEvents > prevSelections);

        // 2. Peer publishes large (>64 KiB) PNG -> direct zero-reencode async passthrough.
        const auto largePng = encodeImage(320, 240, "PNG");
        CHECK(largePng.size() > 65536);
        const auto png = encodeImage(16, 12, "PNG");
        prevSelections = selectionEvents;
        peer.publish({{"image/png", largePng}});
        pumpBoth(peer, std::chrono::seconds(2), [&] {
            return selectionEvents > prevSelections && lastFormats == vqt::wire::FormatImagePng;
        });
        CHECK(selectionEvents > prevSelections && lastFormats == vqt::wire::FormatImagePng);

        readOut.reset();
        readDone = false;
        clip->readSelection(vqt::wire::FormatImagePng, [&](auto data) {
            readOut  = std::move(data);
            readDone = true;
        });
        pumpBoth(peer, std::chrono::seconds(3), [&] { return readDone; });
        CHECK(readDone && readOut.has_value() && *readOut == largePng);

        // 3. Peer publishes non-PNG BMP -> converted off-thread to valid PNG.
        const auto bmp = encodeImage(10, 8, "BMP");
        prevSelections = selectionEvents;
        peer.publish({{"image/bmp", bmp}});
        pumpBoth(peer, std::chrono::seconds(2), [&] {
            return selectionEvents > prevSelections && lastFormats == vqt::wire::FormatImagePng;
        });
        CHECK(selectionEvents > prevSelections && lastFormats == vqt::wire::FormatImagePng);

        readOut.reset();
        readDone = false;
        clip->readSelection(vqt::wire::FormatImagePng, [&](auto data) {
            readOut  = std::move(data);
            readDone = true;
        });
        pumpBoth(peer, std::chrono::seconds(3), [&] { return readDone; });
        CHECK(readDone && readOut.has_value() && vqt::validPngPayload(*readOut));

        // 4. Stalled peer holds pipe open -> UI timer keeps ticking smoothly and read times out.
        prevSelections = selectionEvents;
        peer.publish({{"image/png", png}}, /*hang=*/true);
        pumpBoth(peer, std::chrono::seconds(2), [&] { return selectionEvents > prevSelections; });
        CHECK(selectionEvents > prevSelections);

        QTimer uiPulse;
        uiPulse.setInterval(10);
        int ticks     = 0;
        auto lastTick = Clock::now();
        long maxGapMs = 0;
        QObject::connect(&uiPulse, &QTimer::timeout, &app, [&] {
            const auto now = Clock::now();
            const long gap =
                std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTick).count();
            if (ticks > 0 && gap > maxGapMs) {
                maxGapMs = gap;
            }
            lastTick = now;
            ++ticks;
        });
        uiPulse.start();

        readOut.reset();
        readDone = false;
        clip->readSelection(vqt::wire::FormatImagePng, [&](auto data) {
            readOut  = std::move(data);
            readDone = true;
        });
        pumpBoth(peer, std::chrono::seconds(4), [&] { return readDone; });
        uiPulse.stop();
        CHECK(readDone && !readOut.has_value());
        CHECK(ticks >= 40);
        CHECK(maxGapMs < 150);

        // 5. Lazy guest offer -> host receives large (>64 KiB) PNG via non-blocking async write,
        //    and our own selection does not echo back as onSelectionChanged.
        const int selectionsBeforeOffer = selectionEvents;
        const int peerSelectionsBefore  = peer.selectionCount;
        clip->setOffer(vqt::wire::FormatMask);
        pumpBoth(peer, std::chrono::seconds(2),
                 [&] { return peer.selectionCount > peerSelectionsBefore; });
        CHECK(selectionEvents == selectionsBeforeOffer); // No self-echo!

        const std::size_t reqsBeforePng = transferRequests.size();
        auto recvFd                     = peer.startReceive("image/png");
        pumpBoth(peer, std::chrono::seconds(2),
                 [&] { return transferRequests.size() > reqsBeforePng; });
        for (std::size_t i = reqsBeforePng; i < transferRequests.size(); ++i) {
            if (transferRequests[i].second == vqt::wire::FormatImagePng) {
                clip->completeTransfer(transferRequests[i].first, largePng);
            } else {
                clip->completeTransfer(transferRequests[i].first, {'t', 'x', 't'});
            }
        }

        std::vector<std::uint8_t> received;
        bool eof = false;
        pumpBoth(peer, std::chrono::seconds(3), [&] {
            std::uint8_t buf[8192];
            for (;;) {
                const ssize_t n = ::read(recvFd.get(), buf, sizeof(buf));
                if (n > 0) {
                    received.insert(received.end(), buf, buf + n);
                    continue;
                }
                if (n == 0) {
                    eof = true;
                }
                break;
            }
            return eof;
        });
        CHECK(eof && received == largePng);

        const auto beforeHtml = transferRequests.size();
        auto htmlFd           = peer.startReceive("text/html");
        pumpBoth(peer, std::chrono::seconds(2),
                 [&] { return transferRequests.size() > beforeHtml; });
        CHECK(transferRequests.size() > beforeHtml);
        CHECK(transferRequests.back().second == vqt::wire::FormatHtml);
        clip->completeTransfer(transferRequests.back().first, html);
        std::uint8_t fragment[64];
        ssize_t size = -1;
        pumpBoth(peer, std::chrono::seconds(2), [&] {
            size = ::read(htmlFd.get(), fragment, sizeof(fragment));
            return size >= 0;
        });
        CHECK(size == static_cast<ssize_t>(html.size()));
        CHECK(vqt::wire::Bytes(fragment, fragment + size) == html);

        // 6. Cancelled transfer closes peer pipe immediately with 0 bytes.
        const std::size_t reqsBeforeCancel = transferRequests.size();
        auto cancelFd                      = peer.startReceive("text/plain;charset=utf-8");
        pumpBoth(peer, std::chrono::seconds(2),
                 [&] { return transferRequests.size() > reqsBeforeCancel; });
        for (std::size_t i = reqsBeforeCancel; i < transferRequests.size(); ++i) {
            clip->cancelTransfer(transferRequests[i].first);
        }
        eof                     = false;
        std::size_t cancelBytes = 0;
        pumpBoth(peer, std::chrono::seconds(2), [&] {
            std::uint8_t buf[64];
            const ssize_t n = ::read(cancelFd.get(), buf, sizeof(buf));
            if (n > 0) cancelBytes += static_cast<std::size_t>(n);
            if (n == 0) eof = true;
            return eof;
        });
        CHECK(eof && cancelBytes == 0);

        // 7. Peer taking over selection cancels our lazy offer cleanly.
        const int selectionsBeforeTakeover = selectionEvents;
        const int cancelsBeforeTakeover    = cancelEvents;
        peer.publish({{"text/plain;charset=utf-8", {'o', 'k'}}});
        pumpBoth(peer, std::chrono::seconds(2), [&] {
            return cancelEvents > cancelsBeforeTakeover &&
                   selectionEvents > selectionsBeforeTakeover;
        });
        CHECK(cancelEvents > cancelsBeforeTakeover && selectionEvents > selectionsBeforeTakeover);
        // Let any clipboard manager (e.g. wl-clip-persist) finish cloning Step 7's peer selection.
        const auto settleTakeover = Clock::now() + std::chrono::milliseconds(80);
        pumpBoth(peer, std::chrono::milliseconds(120),
                 [&] { return Clock::now() >= settleTakeover; });

        // 8. setData() delivers eager bytes without self-echo, and setOffer(0) clears
        //    our own active offer without emitting onSelectionChanged(0).
        const std::vector<std::uint8_t> eagerBytes{'e', 'a', 'g', 'e', 'r'};
        const int selectionsBeforeEager     = selectionEvents;
        const int peerSelectionsBeforeEager = peer.selectionCount;
        clip->setData(vqt::wire::FormatText, eagerBytes);
        pumpBoth(peer, std::chrono::seconds(2),
                 [&] { return peer.selectionCount > peerSelectionsBeforeEager; });
        const auto settleEager = Clock::now() + std::chrono::milliseconds(80);
        pumpBoth(peer, std::chrono::milliseconds(120), [&] { return Clock::now() >= settleEager; });
        CHECK(selectionEvents == selectionsBeforeEager);

        auto eagerFd = peer.startReceive("text/plain;charset=utf-8");
        std::vector<std::uint8_t> eagerReceived;
        eof = false;
        pumpBoth(peer, std::chrono::seconds(2), [&] {
            std::uint8_t buf[64];
            for (;;) {
                const ssize_t n = ::read(eagerFd.get(), buf, sizeof(buf));
                if (n > 0) {
                    eagerReceived.insert(eagerReceived.end(), buf, buf + n);
                    continue;
                }
                if (n == 0) eof = true;
                break;
            }
            return eof;
        });
        CHECK(eof && eagerReceived == eagerBytes);

        const int peerSelectionsBeforeClearOffer = peer.selectionCount;
        clip->setOffer(vqt::wire::FormatText);
        pumpBoth(peer, std::chrono::seconds(2),
                 [&] { return peer.selectionCount > peerSelectionsBeforeClearOffer; });
        const int peerSelectionsBeforeClear = peer.selectionCount;
        clip->setOffer(0);
        pumpBoth(peer, std::chrono::seconds(2),
                 [&] { return peer.selectionCount > peerSelectionsBeforeClear; });
        const auto settleClear = Clock::now() + std::chrono::milliseconds(100);
        pumpBoth(peer, std::chrono::milliseconds(150), [&] { return Clock::now() >= settleClear; });
        CHECK(selectionEvents == selectionsBeforeEager);

        // 9. Destroying WaylandClipboard mid-read tears down silently without firing callbacks.
        prevSelections = selectionEvents;
        peer.publish({{"image/png", png}}, /*hang=*/true);
        pumpBoth(peer, std::chrono::seconds(2), [&] { return selectionEvents > prevSelections; });
        CHECK(selectionEvents > prevSelections);

        bool callbackAfterDestroy = false;
        clip->readSelection(vqt::wire::FormatImagePng, [&](auto) { callbackAfterDestroy = true; });
        clip.reset();
        const auto settleDestroy = Clock::now() + std::chrono::milliseconds(100);
        pumpBoth(peer, std::chrono::milliseconds(150),
                 [&] { return Clock::now() >= settleDestroy; });
        CHECK(!callbackAfterDestroy);

        std::cout << "test_wayland_clipboard: OK (stalled-source UI ticks=" << ticks
                  << ", maxGapMs=" << maxGapMs << ", largePng=" << largePng.size() << " B)\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

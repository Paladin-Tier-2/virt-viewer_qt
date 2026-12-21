#include "input/ptp_input.hpp"
#include "input/ptp_wire.hpp"
#include "test_support.hpp"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointingDevice>
#include <QTemporaryDir>
#include <QTimer>
#include <QWheelEvent>

#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

struct RecordedFrame {
    qint64 elapsedMs;
    vqt::ptp::Frame frame;
};

struct MockSink {
    QTemporaryDir dir;
    QLocalServer server;
    QString configPath;
    int serverFd = -1;
    std::jthread reader;
    std::vector<RecordedFrame> frames;
    QElapsedTimer clock;

    MockSink() {
        CHECK(dir.isValid());
        CHECK(server.listen(dir.filePath(QStringLiteral("ptp"))));
        configPath = dir.filePath(QStringLiteral("touchpad.ini"));
        QFile config(configPath);
        CHECK(config.open(QIODevice::WriteOnly));
        config.write("[native]\nsocket=" + server.fullServerName().toUtf8() + "\n");
        config.close();
        serverFd = static_cast<int>(server.socketDescriptor());
        clock.start();
        reader = std::jthread([this](std::stop_token stop) {
            pollfd ready{serverFd, POLLIN, 0};
            if (poll(&ready, 1, 2000) != 1) {
                return;
            }
            const int fd = accept(serverFd, nullptr, nullptr);
            if (fd < 0) {
                return;
            }
            const char hello[12] = {'P', 'T', 'P', 'C', 1, 0,
                                    static_cast<char>(0x90), 1,
                                    0x2c, 1,
                                    0x14, 0};
            CHECK(write(fd, hello, sizeof(hello)) == static_cast<ssize_t>(sizeof(hello)));
            std::uint8_t buf[vqt::ptp::FrameSize];
            std::size_t have = 0;
            while (!stop.stop_requested()) {
                pollfd pfd{fd, POLLIN, 0};
                if (poll(&pfd, 1, 20) <= 0) {
                    continue;
                }
                const ssize_t n = read(fd, buf + have, sizeof(buf) - have);
                if (n <= 0) {
                    break;
                }
                have += static_cast<std::size_t>(n);
                if (have == sizeof(buf)) {
                    const auto decoded = vqt::ptp::decodeFrame(buf);
                    if (const auto *frame = std::get_if<vqt::ptp::Frame>(&decoded)) {
                        frames.push_back({clock.elapsed(), *frame});
                    }
                    have = 0;
                }
            }
            close(fd);
        });
    }

    void stop() {
        reader.request_stop();
        if (reader.joinable()) {
            reader.join();
        }
    }
};

void spinFor(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
}

QWheelEvent makeWheel(const QPointingDevice *pad, QPoint pixelDelta,
                      Qt::ScrollPhase phase) {
    return QWheelEvent({100, 100}, {100, 100}, pixelDelta, pixelDelta * 8,
                       Qt::NoButton, Qt::NoModifier, phase, false,
                       Qt::MouseEventNotSynthesized, pad);
}

void testContinuousScrollHasNoMidScrollKeepalive(const QPointingDevice *pad) {
    MockSink sink;
    {
        vqt::PtpInput input(false, false, sink.configPath);
        for (int i = 0; i < 16; ++i) {
            auto ev = makeWheel(pad, {0, -6}, i == 0 ? Qt::ScrollBegin : Qt::ScrollUpdate);
            CHECK(input.wheel(&ev));
            spinFor(10);
        }
        auto end = makeWheel(pad, {0, 0}, Qt::ScrollEnd);
        CHECK(input.wheel(&end));
        spinFor(35);
    }
    sink.stop();

    // 1 touchdown + 16 moves + 1 lift = 18 frames; zero mid-scroll stationary frames.
    CHECK(sink.frames.size() == 18);
    for (std::size_t i = 1; i + 1 < sink.frames.size(); ++i) {
        CHECK(sink.frames[i].frame.contacts[0].tipSwitch);
        CHECK(sink.frames[i].frame.contacts[0].y != sink.frames[i - 1].frame.contacts[0].y);
    }
    CHECK(!sink.frames.back().frame.contacts[0].tipSwitch);
}

void testPauseEmitsStationaryFramesAndStopsOnLift(const QPointingDevice *pad) {
    MockSink sink;
    {
        vqt::PtpInput input(false, false, sink.configPath);
        for (int i = 0; i < 6; ++i) {
            auto ev = makeWheel(pad, {0, -6}, i == 0 ? Qt::ScrollBegin : Qt::ScrollUpdate);
            CHECK(input.wheel(&ev));
            spinFor(8);
        }
        // Hold contacts stationary for 65 ms before lifting.
        spinFor(65);
        auto end = makeWheel(pad, {0, 0}, Qt::ScrollEnd);
        CHECK(input.wheel(&end));
        spinFor(40);
    }
    sink.stop();

    // Touchdown (1) + 6 moves (6) + stationary heartbeat during 65 ms pause (>= 4) + lift (1).
    CHECK(sink.frames.size() >= 12);
    const std::size_t liftIdx = sink.frames.size() - 1;
    CHECK(!sink.frames[liftIdx].frame.contacts[0].tipSwitch);
    const auto finalY = sink.frames[6].frame.contacts[0].y;
    std::size_t stationaryCount = 0;
    for (std::size_t i = 7; i < liftIdx; ++i) {
        CHECK(sink.frames[i].frame.contacts[0].tipSwitch);
        CHECK(sink.frames[i].frame.contacts[0].confidence);
        CHECK(sink.frames[i].frame.contacts[0].y == finalY);
        ++stationaryCount;
    }
    CHECK(stationaryCount >= 4);
}

void testFastFlickEmitsNoStationaryFrames(const QPointingDevice *pad) {
    MockSink sink;
    {
        vqt::PtpInput input(false, false, sink.configPath);
        for (int i = 0; i < 6; ++i) {
            auto ev = makeWheel(pad, {0, -8}, i == 0 ? Qt::ScrollBegin : Qt::ScrollUpdate);
            CHECK(input.wheel(&ev));
            spinFor(8);
        }
        auto end = makeWheel(pad, {0, 0}, Qt::ScrollEnd);
        CHECK(input.wheel(&end));
        spinFor(40);
    }
    sink.stop();

    CHECK(sink.frames.size() == 8);
    CHECK(!sink.frames.back().frame.contacts[0].tipSwitch);
}

void testStationaryHoldPast750MsResumesPanning(const QPointingDevice *pad) {
    MockSink sink;
    {
        vqt::PtpInput input(false, false, sink.configPath);
        for (int i = 0; i < 4; ++i) {
            auto ev = makeWheel(pad, {0, -6}, i == 0 ? Qt::ScrollBegin : Qt::ScrollUpdate);
            CHECK(input.wheel(&ev));
            spinFor(8);
        }
        // Hold stationary past the old 750 ms inactivity cutoff, then resume panning.
        spinFor(900);
        for (int i = 0; i < 4; ++i) {
            auto ev = makeWheel(pad, {0, -6}, Qt::ScrollUpdate);
            CHECK(input.wheel(&ev));
            spinFor(8);
        }
        auto end = makeWheel(pad, {0, 0}, Qt::ScrollEnd);
        CHECK(input.wheel(&end));
        spinFor(40);
    }
    sink.stop();

    CHECK(sink.frames.size() >= 10);
    const std::uint8_t id0 = sink.frames.front().frame.contacts[0].id;
    const std::uint8_t id1 = sink.frames.front().frame.contacts[1].id;
    for (std::size_t i = 0; i + 1 < sink.frames.size(); ++i) {
        const auto &f = sink.frames[i].frame;
        CHECK(f.contacts[0].id == id0);
        CHECK(f.contacts[1].id == id1);
        CHECK(f.contacts[0].confidence);
        CHECK(f.contacts[0].tipSwitch);
    }
    const auto &lift = sink.frames.back().frame;
    CHECK(lift.contacts[0].id == id0);
    CHECK(lift.contacts[0].confidence);
    CHECK(!lift.contacts[0].tipSwitch);
}

} // namespace

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    QPointingDevice pad(QStringLiteral("TestPad"), 1, QInputDevice::DeviceType::TouchPad,
                        QPointingDevice::PointerType::Finger,
                        QInputDevice::Capability::Scroll, 2, 0);
    testContinuousScrollHasNoMidScrollKeepalive(&pad);
    testPauseEmitsStationaryFramesAndStopsOnLift(&pad);
    testFastFlickEmitsNoStationaryFrames(&pad);
    testStationaryHoldPast750MsResumesPanning(&pad);
    return 0;
}

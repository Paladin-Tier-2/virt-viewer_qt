#include "display/frame_log.hpp"
#include "display/frame_trace.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTextStream>
#include <utility>

namespace vqt {

FrameLog::FrameLog() {
    writer_.setMaxThreadCount(1);
    const auto cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    const QDir dir(cache + "/frames");
    const auto stamp = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz");
    QTemporaryFile file(dir.filePath(stamp + "-XXXXXX.csv"));
    if (cache.isEmpty() || !dir.mkpath(".") || !file.open()) {
        qWarning() << "Cannot create presentation log in" << dir.path();
        return;
    }
    const QByteArray header = "frame,presented_us,refresh_us,discarded,vsync\n";
    if (file.write(header) != header.size() || !file.flush()) {
        qWarning() << "Cannot initialize presentation log" << file.errorString();
        return;
    }
    QFile trace(file.fileName() + ".trace");
    if (!trace.open(QIODevice::WriteOnly | QIODevice::NewOnly,
                    QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        qWarning() << "Cannot create stage trace" << trace.errorString();
        return;
    }
    file.setAutoRemove(false);
    path_ = file.fileName();
    frameEvents.start();
    // Input and fence events can continue during a presentation stall.
    QObject::connect(&timer_, &QTimer::timeout, &timer_, [this] { flush(); });
    timer_.start(250);
    qInfo() << "Presentation log:" << path_;
}

FrameLog::~FrameLog() {
    timer_.stop();
    flush(true);
    writer_.waitForDone();
}

void FrameLog::append(Presentation sample) {
    if (!path_.isEmpty()) pending_.push_back(sample);
}

static void appendBatch(const QString &path, const QByteArray &data) {
    if (data.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append) ||
        file.write(data) != data.size() || !file.flush())
        qWarning() << "Cannot append frame log" << path << file.errorString();
}

void FrameLog::flush(bool stop) {
    if (path_.isEmpty()) return;
    auto events = frameEvents.take(stop);
    if (events.empty() && pending_.empty()) return;
    writer_.start([path = path_, samples = std::exchange(pending_, {}),
                   events = std::move(events)] {
        QByteArray csv, trace;
        QTextStream rows(&csv, QIODevice::WriteOnly);
        for (const auto &s : samples)
            rows << s.frame << ',' << s.time << ',' << s.refresh << ','
                 << int(s.discarded) << ',' << int(s.vsync) << '\n';
        rows.flush();
        QTextStream lines(&trace, QIODevice::WriteOnly);
        for (const auto &e : events)
            lines << "vqt-frame " << e.time << ' ' << e.frame << ' ' << e.name
                  << ' ' << e.value << ' ' << e.extra << '\n';
        lines.flush();
        appendBatch(path, csv);
        appendBatch(path + ".trace", trace);
    });
}

} // namespace vqt

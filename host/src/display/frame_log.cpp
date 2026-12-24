#include "display/frame_log.hpp"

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
    file.setAutoRemove(false);
    path_ = file.fileName();
    qInfo() << "Presentation log:" << path_;
}

FrameLog::~FrameLog() {
    flush();
    writer_.waitForDone();
}

void FrameLog::append(Presentation sample) {
    if (!path_.isEmpty()) pending_.push_back(sample);
}

void FrameLog::flush() {
    if (pending_.empty()) return;
    writer_.start([path = path_, samples = std::exchange(pending_, {})] {
        QByteArray data;
        QTextStream stream(&data, QIODevice::WriteOnly);
        for (const auto &s : samples)
            stream << s.frame << ',' << s.time << ',' << s.refresh << ','
                   << int(s.discarded) << ',' << int(s.vsync) << '\n';
        stream.flush();
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Append) ||
            file.write(data) != data.size() || !file.flush())
            qWarning() << "Cannot append presentation log" << path << file.errorString();
    });
}

} // namespace vqt

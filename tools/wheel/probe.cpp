#include "display/display_widget.hpp"
#include "input/ptp_input.hpp"
#include <QApplication>
#include <QLabel>
#include <QPointingDevice>
#include <QTimer>
#include <QWheelEvent>
#include <cstdio>
#include <fstream>
#include <memory>

class WheelTarget final : public QLabel {
public:
  vqt::DisplayWidget display;
  void wheelEvent(QWheelEvent *event) override {
    QApplication::sendEvent(&display, event);
    setText(QStringLiteral("Wheel  %1, %2").arg(event->angleDelta().x())
                                             .arg(event->angleDelta().y()));
  }
};

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  if (argc != 4)
    return 2;
  std::unique_ptr<vqt::PtpInput> ptp;
  if (QString(argv[3]) == "replay") {
    const auto config = qEnvironmentVariable("VQT_PROBE_INI");
    if (config.isEmpty())
      return 2;
    ptp = std::make_unique<vqt::PtpInput>(false, false, config);
  }
  vqt::QemuDbusClient client(vqt::UniqueFd(std::stoi(argv[1])), nullptr);
  client.startListening({});
  WheelTarget target;
  target.display.setMouseScrollGain(std::stod(argv[2]));
  target.display.setQemuClient(&client);
  std::fprintf(stderr, "route %s\n", client.supportsScroll() ? "scroll" : "buttons");
  if (QString(argv[3]) == "replay") {
    target.display.setPtpInput(ptp.get());
    const auto *seat = QPointingDevice::primaryPointingDevice();
    std::fprintf(stderr, "seat %s %s\n", qPrintable(app.platformName()),
                 qPrintable(seat->name()));
    if (seat->type() != QInputDevice::DeviceType::TouchPad)
      return 3;
    client.sendMouseAbsolute(300, 180);
    client.sendMouseButton(0, true);
    client.sendMouseButton(0, false);
    std::ifstream input(qgetenv("VQT_PROBE_REPLAY").constData());
    int ms, dy, end = -1;
    while (input >> ms >> dy) {
      if (ms < end || ms > 90000 || dy < -7680 || dy > 7680)
        return 4;
      end = ms;
      QTimer::singleShot(ms, Qt::PreciseTimer, &app, [&, dy, seat] {
        QWheelEvent event({10, 10}, {10, 10}, {}, {0, dy}, Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false,
                          Qt::MouseEventNotSynthesized, seat);
        event.setTimestamp(g_get_monotonic_time() / 1000);
        std::fprintf(stderr, "input %" G_GINT64_FORMAT " %d\n",
                     g_get_monotonic_time(), dy);
        QApplication::sendEvent(&target.display, &event);
      });
    }
    if (end < 0 || !input.eof())
      return 5;
    QTimer::singleShot(end + 500, &app, &QApplication::quit);
    return app.exec();
  }
  if (QString(argv[3]) == "live") {
    target.resize(460, 260);
    target.setAlignment(Qt::AlignCenter);
    target.setWindowTitle("Wheel probe");
    target.setText("Wheel");
    target.show();
    QTimer::singleShot(90000, &app, &QApplication::quit);
  } else {
    client.sendMouseAbsolute(300, 180);
    client.sendMouseButton(0, true);
    client.sendMouseButton(0, false);
    const bool detents = qEnvironmentVariableIsSet("VQT_PROBE_DETENTS");
    int index = 0;
    QTimer timer;
    timer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&timer, &QTimer::timeout, &app, [&] {
      const auto step = index++;
      if (step == 48) {
        timer.stop();
        QTimer::singleShot(500, &app, &QApplication::quit);
        return;
      }
      const QPoint delta = detents ? QPoint(0, step < 32 ? 120 : -120) :
                           step < 16 ? QPoint(0, 15) :
                           step < 32 ? QPoint(0, -15) :
                           step < 40 ? QPoint(15, 15) : QPoint(-15, 120);
      QWheelEvent event({10,10}, {10,10}, {}, delta, Qt::NoButton,
                        Qt::NoModifier, Qt::NoScrollPhase, false);
      event.setTimestamp(g_get_monotonic_time() / 1000);
      QApplication::sendEvent(&target.display, &event);
    });
    timer.start(std::stoi(argv[3]));
    return app.exec();
  }
  return app.exec();
}

#include "display_widget.hpp"
#include <QApplication>
#include <QLabel>
#include <QTimer>
#include <QWheelEvent>
#include <cstdio>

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
  vqt::QemuDbusClient client(vqt::UniqueFd(std::stoi(argv[1])), nullptr);
  client.startListening({});
  WheelTarget target;
  target.display.setMouseScrollGain(std::stod(argv[2]));
  target.display.setQemuClient(&client);
  std::fprintf(stderr, "route %s\n", client.supportsScroll() ? "scroll" : "buttons");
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
                           step < 40 ? QPoint(15, 15) : QPoint(0, 120);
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

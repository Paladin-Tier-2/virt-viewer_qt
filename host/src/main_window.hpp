#pragma once

#include <QMainWindow>

namespace vqt {

class DisplayWidget;

class MainWindow final : public QMainWindow {
public:
    explicit MainWindow(DisplayWidget* display, QWidget* parent = nullptr);

private:
    void toggleFullscreen();

    DisplayWidget* display_;
    bool fullscreen_ = false;
};

}

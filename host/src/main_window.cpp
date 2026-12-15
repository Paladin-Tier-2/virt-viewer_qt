#include "main_window.hpp"

#include "display_widget.hpp"

#include <QApplication>

namespace vqt {

MainWindow::MainWindow(DisplayWidget* display, QWidget* parent)
    : QMainWindow(parent)
    , display_(display)
{
    setWindowTitle(QStringLiteral("win10 — virt-viewer-qt"));
    setCentralWidget(display_);
    resize(1280, 720);
    display_->setFullscreenToggleHandler([this] { toggleFullscreen(); });
}

void MainWindow::toggleFullscreen()
{
    fullscreen_ = !fullscreen_;
    if (fullscreen_) {
        showFullScreen();
    } else {
        showNormal();
    }
}

}

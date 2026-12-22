#include "app/main_window.hpp"

#include "display/display_widget.hpp"

#include <QApplication>
#include <QCloseEvent>
#include <utility>

namespace vqt {

MainWindow::MainWindow(DisplayWidget *display, QWidget *parent)
    : QMainWindow(parent), display_(display) {
    setCentralWidget(display_);
    resize(1280, 720);
    display_->setFullscreenToggleHandler([this] { toggleFullscreen(); });
}

void MainWindow::setCloseHandler(std::function<bool()> handler) {
    closeHandler_ = std::move(handler);
}

void MainWindow::closeEvent(QCloseEvent *event) {
    if (closeHandler_ && !closeHandler_()) {
        event->ignore();
        return;
    }
    QMainWindow::closeEvent(event);
}

void MainWindow::toggleFullscreen() {
    fullscreen_ = !fullscreen_;
    if (fullscreen_) {
        showFullScreen();
    } else {
        showNormal();
    }
}

} // namespace vqt

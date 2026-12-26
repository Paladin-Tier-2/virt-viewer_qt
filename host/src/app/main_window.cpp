#include "app/main_window.hpp"

#include "display/display_widget.hpp"
#include "input/pointer_confinement.hpp"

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

MainWindow::~MainWindow() = default;

bool MainWindow::event(QEvent *event) {
    const bool handled = QMainWindow::event(event);
    switch (event->type()) {
    case QEvent::WindowDeactivate:
    case QEvent::Hide:
        confinement_.reset();
        break;
    case QEvent::WindowActivate:
    case QEvent::WindowStateChange:
    case QEvent::Show:
        if (!isFullScreen() || isMinimized() || !isVisible() || !isActiveWindow()) {
            confinement_.reset();
        } else if (!confinement_ && windowHandle()) {
            confinement_ = std::make_unique<PointerConfinement>(*windowHandle());
        }
        break;
    default:
        break;
    }
    return handled;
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
    if (!isFullScreen()) {
        showFullScreen();
    } else {
        showNormal();
    }
}

} // namespace vqt

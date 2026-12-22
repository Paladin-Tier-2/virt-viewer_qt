#pragma once

#include <QMainWindow>
#include <functional>

namespace vqt {

class DisplayWidget;

class MainWindow final : public QMainWindow {
  public:
    explicit MainWindow(DisplayWidget *display, QWidget *parent = nullptr);
    void setCloseHandler(std::function<bool()> handler);

  protected:
    void closeEvent(QCloseEvent *event) override;

  private:
    void toggleFullscreen();

    DisplayWidget *display_;
    std::function<bool()> closeHandler_;
    bool fullscreen_ = false;
};

} // namespace vqt

#pragma once

#include <QMainWindow>
#include <functional>
#include <memory>

namespace vqt {

class DisplayWidget;
class PointerConfinement;

class MainWindow final : public QMainWindow {
  public:
    explicit MainWindow(DisplayWidget *display, QWidget *parent = nullptr);
    ~MainWindow() override;
    void setCloseHandler(std::function<bool()> handler);

  protected:
    bool event(QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

  private:
    void toggleFullscreen();

    DisplayWidget *display_;
    std::function<bool()> closeHandler_;
    std::unique_ptr<PointerConfinement> confinement_;
};

} // namespace vqt

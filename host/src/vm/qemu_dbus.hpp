#pragma once

#include "clipboard/wire.hpp"
#include "display/dmabuf_pool.hpp"
#include "display/frame_damage.hpp"
#include "input/keymap.hpp"
#include "input/mouse_wheel.hpp"
#include "unique_fd.hpp"
#include "vm/qemu_protocol.hpp"

#include <gio/gio.h>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace vqt {

inline constexpr char DmaBuf3Interface[] = "org.qemu.Display1.Listener.Unix.DMABUF3";

struct QemuDisplayCallbacks {
    std::function<void(UniqueFd, const DmaBufLayout &)> scanoutDmaBuf;
    // An empty fence means the GPU has already finished sampling.
    std::function<UniqueFd(const FrameDamage &)> updateDmaBuf;
    std::function<void(std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, wire::Bytes)>
        scanoutSoftware;
    std::function<void(int, int, int, int, std::uint32_t, std::uint32_t, wire::Bytes)>
        updateSoftware;
    std::function<void()> disable;
    std::function<void(int, int, int)> mouseSet;
    std::function<void(int, int, int, int, wire::Bytes)> cursorDefine;
    DmaBufPool pool{};
};

class QemuDbusClient {
  public:
    QemuDbusClient(UniqueFd graphicsFd, GCancellable *cancel);
    // Call openChardev() before connectListener() while QEMU's main loop is
    // not blocked negotiating the display listener connection.
    UniqueFd openChardev(const std::string &name, GCancellable *cancel = nullptr);
    void connectListener(GCancellable *cancel = nullptr);
    void startListening(QemuDisplayCallbacks callbacks);
    ~QemuDbusClient();
    // Stop accepting captures; return false while a GPU read is in flight.
    bool prepareClose(std::function<void()> ready);

    QemuDbusClient(const QemuDbusClient &)            = delete;
    QemuDbusClient &operator=(const QemuDbusClient &) = delete;

    void setUIInfo(std::uint32_t width, std::uint32_t height, std::uint32_t refreshMilliHz = 0);
    void sendKey(QNumber qnumber, bool pressed);
    void sendMouseAbsolute(std::uint32_t x, std::uint32_t y);

    // D-Bus capability only. The guest negotiates HID resolution separately.
    bool supportsScroll() const noexcept { return supportsScroll_; }

    void sendMouseWheel(int x, int y, double gain);
    void sendMouseButton(std::uint32_t button, bool pressed);

  private:
    friend struct QemuDbusClientTestAccess;
    using Replies = std::vector<GDBusMethodInvocation *>;

    explicit QemuDbusClient(GDBusConnection *listenerConnection);
    static void handleMethodCall(GDBusConnection *connection, const gchar *sender,
                                 const gchar *objectPath, const gchar *interfaceName,
                                 const gchar *methodName, GVariant *parameters,
                                 GDBusMethodInvocation *invocation, gpointer userData);
    static void replyAll(const Replies &replies, const char *error);
    static void releaseBuffer(GDBusMethodInvocation *invocation);

    void dispatchInvocation(GDBusMethodInvocation *invocation);
    void dispatchMethod(const char *methodName, GVariant *parameters,
                        GDBusMethodInvocation *invocation);
    void handleDisable(GDBusMethodInvocation *invocation);
    void handleScanout(GVariant *parameters, GDBusMethodInvocation *invocation);
    void handleUpdate(GVariant *parameters, GDBusMethodInvocation *invocation);
    void handleScanoutDmaBuf(GVariant *parameters, GDBusMethodInvocation *invocation);
    void handleUpdateDmaBuf(GVariant *parameters, GDBusMethodInvocation *invocation);
    void handleMouseSet(GVariant *parameters, GDBusMethodInvocation *invocation);
    void handleCursorDefine(GVariant *parameters, GDBusMethodInvocation *invocation);

    void dispatchDmaBuf3(const char *method, GVariant *parameters,
                         GDBusMethodInvocation *invocation);
    void replyDmaBuf3Capabilities(GDBusMethodInvocation *invocation);
    void registerBuffer(GVariant *parameters, GDBusMethodInvocation *invocation);

    void captureUpdates();

    void cancelCapture() noexcept {
        if (captureSource_) {
            g_source_remove(captureSource_);
            captureSource_ = 0;
        }
    }

    void discardQueuedUpdates(const char *error = nullptr);
    void discardOutstandingMethods(const char *error = nullptr);
    void finishFence(bool success);
    void completeRead(bool success);
    void drainRead() noexcept;
    void callAsync(const char *interfaceName, const char *methodName, GVariant *parameters);
    void release() noexcept;

    GDBusConnection *mainConnection_     = nullptr;
    GDBusConnection *listenerConnection_ = nullptr;
    GDBusNodeInfo *listenerNode_         = nullptr;
    guint listenerRegistration_          = 0;
    guint poolRegistration_              = 0;
    std::string consolePath_;
    QemuDisplayCallbacks callbacks_;

    bool supportsScroll_       = false;
    qemu::UiInfoApi uiInfoApi_ = qemu::UiInfoApi::Legacy;
    MouseWheelAccumulator wheelX_, wheelY_;

    guint32 scanoutWidth_  = 0;
    guint32 scanoutHeight_ = 0;
    FrameDamage damage_;
    std::uint64_t batchId_   = 0;
    std::uint64_t captureId_ = 0;
    Replies queuedUpdates_;
    guint captureSource_ = 0;

    Replies pendingReplies_;
    UniqueFd pendingFence_;
    guint fenceSource_ = 0;
    Replies deferredMethods_;
    bool closing_ = false;
    std::function<void()> closeReady_;

    std::vector<DmaBufFormat> formats_;
    std::map<std::uint64_t, DmaBufLayout> layouts_;

    std::uint64_t registrations_        = 0;
    std::uint64_t presents_             = 0;
    std::uint64_t disableCalls_         = 0;
    std::uint64_t softwareScanoutCalls_ = 0;
    std::uint64_t softwareUpdateCalls_  = 0;
    std::uint64_t dmaBufScanoutCalls_   = 0;
    std::uint64_t dmaBufUpdateCalls_    = 0;
    std::uint64_t mouseSetCalls_        = 0;
    std::uint64_t cursorDefineCalls_    = 0;
};

} // namespace vqt

#include "vm/qemu_dbus.hpp"

#include "display/frame_trace.hpp"
#include "display/scanout.hpp"

#include <gio/gunixfdlist.h>

#include <algorithm>
#include <memory>
#include <utility>

namespace vqt {
namespace {

// Version 1 of Christian Hergert's org.qemu.Display1.Listener.Unix.DMABUF3.
// Restrict negotiation to layouts supported by the GL_TEXTURE_2D renderer.
constexpr guint MaxBuffers = 8;
constexpr guint MaxDamage  = 256;

enum Status : guint {
    Ok,
    Invalid,
    Unsupported,
    LimitExceeded,
    Duplicate,
    ImportFailed
};

using Variant = std::unique_ptr<GVariant, decltype(&g_variant_unref)>;

Variant child(GVariant *tuple, gsize index) {
    return {g_variant_get_child_value(tuple, index), &g_variant_unref};
}

void invalid(GDBusMethodInvocation *call, const char *why) {
    g_dbus_method_invocation_return_error_literal(call, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS,
                                                  why);
}

} // namespace

void QemuDbusClient::registerBuffer(GVariant *args, GDBusMethodInvocation *call) {
    const auto reply = [call](Status status, const char *message) {
        g_dbus_method_invocation_return_value(
            call, g_variant_new("(us)", static_cast<guint>(status), message));
    };
    guint64 id;
    g_variant_get_child(args, 0, "t", &id);
    if (!id) return reply(Invalid, "Zero buffer ID");
    if (layouts_.contains(id)) return reply(Duplicate, "Duplicate buffer ID");
    if (layouts_.size() >= MaxBuffers) return reply(LimitExceeded, "Buffer limit exceeded");

    const auto planes  = child(args, 1);
    const auto offsets = child(args, 2);
    const auto strides = child(args, 3);
    if (g_variant_n_children(planes.get()) != 1 || g_variant_n_children(offsets.get()) != 1 ||
        g_variant_n_children(strides.get()) != 1)
        return reply(Unsupported, "Expected a single plane");

    DmaBufLayout layout{};
    auto &[format, width, height, stride, offset, y0Top] = layout;
    g_variant_get_child(offsets.get(), 0, "u", &offset);
    g_variant_get_child(strides.get(), 0, "u", &stride);
    g_variant_get_child(args, 4, "u", &format.fourcc);
    g_variant_get_child(args, 5, "t", &format.modifier);
    g_variant_get_child(args, 6, "u", &width);
    g_variant_get_child(args, 7, "u", &height);
    if (std::find(formats_.begin(), formats_.end(), format) == formats_.end())
        return reply(Unsupported, "Unsupported DMA-BUF format or modifier");
    const auto bpp = scanout::drmBytesPerPixel(format.fourcc);
    if (!bpp || offset > scanout::MaxBufferBytes ||
        !scanout::packedBufferSize(width, height, stride, *bpp, scanout::MaxBufferBytes - offset))
        return reply(Invalid, "Invalid DMA-BUF dimensions or layout");

    const auto meta = child(args, 8);
    guint32 x = 0, y = 0, w = width, h = height;
    gboolean top = FALSE;
    g_variant_lookup(meta.get(), "source-x", "u", &x);
    g_variant_lookup(meta.get(), "source-y", "u", &y);
    g_variant_lookup(meta.get(), "source-width", "u", &w);
    g_variant_lookup(meta.get(), "source-height", "u", &h);
    g_variant_lookup(meta.get(), "y0-top", "b", &top);
    if (x || y || w != width || h != height)
        return reply(Unsupported, "Cropped DMA-BUF scanouts are unsupported");
    y0Top = top;

    auto *message = g_dbus_method_invocation_get_message(call);
    auto *fds     = g_dbus_message_get_unix_fd_list(message);
    gint handle;
    g_variant_get_child(planes.get(), 0, "h", &handle);
    if (!fds || handle < 0 || handle >= g_unix_fd_list_get_length(fds))
        return reply(Invalid, "Invalid DMA-BUF file descriptor index");
    UniqueFd fd(g_unix_fd_list_get(fds, handle, nullptr));
    if (!fd || !callbacks_.pool.add(id, std::move(fd), layout))
        return reply(ImportFailed, "Could not import the DMA-BUF into EGL");
    layouts_.emplace(id, layout);
    ++registrations_;
    traceFrame(0, "register", id, layouts_.size());
    reply(Ok, "");
}

void QemuDbusClient::replyDmaBuf3Capabilities(GDBusMethodInvocation *call) {
    GVariantBuilder formats;
    g_variant_builder_init(&formats, G_VARIANT_TYPE("a(utu)"));
    formats_ = callbacks_.pool.formats();
    for (auto format : formats_)
        g_variant_builder_add(&formats, "(utu)", format.fourcc, format.modifier, 1u);
    GVariantDict limits;
    g_variant_dict_init(&limits, nullptr);
    g_variant_dict_insert(&limits, "max-buffers", "u", MaxBuffers);
    g_variant_dict_insert(&limits, "max-planes", "u", 1u);
    g_variant_dict_insert(&limits, "max-damage-rects", "u", MaxDamage);
    g_variant_dict_insert(&limits, "max-width", "u", scanout::MaxDimension);
    g_variant_dict_insert(&limits, "max-height", "u", scanout::MaxDimension);
    g_dbus_method_invocation_return_value(
        call, g_variant_new("(uua(utu)@a{sv})", 1u, 1u, &formats, g_variant_dict_end(&limits)));
}

void QemuDbusClient::dispatchDmaBuf3(const char *method, GVariant *args,
                                     GDBusMethodInvocation *call) {
    if (g_str_equal(method, "GetCapabilities")) return replyDmaBuf3Capabilities(call);
    if (g_str_equal(method, "RegisterBuffer")) return registerBuffer(args, call);

    guint64 id;
    g_variant_get_child(args, 0, "t", &id);
    if (g_str_equal(method, "UnregisterBuffer")) {
        if (layouts_.erase(id)) callbacks_.pool.remove(id);
        traceFrame(0, "unregister", id, layouts_.size());
        g_dbus_method_invocation_return_value(call, nullptr);
        return;
    }

    guint64 serial;
    g_variant_get_child(args, 1, "t", &serial);
    auto it = layouts_.find(id);
    if (it == layouts_.end() || !serial)
        return invalid(call, "Unknown buffer ID or invalid frame serial");
    // The prototype uses implicit synchronization. Refuse an explicit acquire
    // fence until we can wait on it before sampling the image.
    if (g_variant_n_children(child(args, 3).get()) != 0)
        return invalid(call, "Explicit acquire fences are unsupported");

    discardQueuedUpdates();
    const auto &layout = it->second;
    scanoutWidth_      = layout.width;
    scanoutHeight_     = layout.height;
    damage_.id         = ++batchId_;
    damage_.bufferId   = id;
    traceFrame(damage_.id, "arrival");
    traceFrame(damage_.id, "present", id, serial);
    const auto rects = child(args, 2);
    const auto count = g_variant_n_children(rects.get());
    if (!count || count > MaxDamage) {
        damage_.add(0, 0, layout.width, layout.height, layout.width, layout.height);
    } else {
        for (gsize i = 0; i < count; ++i) {
            guint32 x, y, w, h;
            g_variant_get_child(rects.get(), i, "(uuuu)", &x, &y, &w, &h);
            if (std::max({x, y, w, h}) > scanout::MaxDimension) {
                damage_.full = true;
                break;
            }
            damage_.add(x, y, w, h, layout.width, layout.height);
        }
    }
    ++presents_;
    queuedUpdates_.push_back(call);
    captureUpdates();
}

void QemuDbusClient::releaseBuffer(GDBusMethodInvocation *call) {
    auto *args = g_dbus_method_invocation_get_parameters(call);
    guint64 id, serial;
    g_variant_get_child(args, 0, "t", &id);
    g_variant_get_child(args, 1, "t", &serial);
    // This QEMU resumes the guest on the method reply. Both that reply and
    // Release must stay behind the GPU read fence. No work remains to fence.
    g_dbus_connection_emit_signal(
        g_dbus_method_invocation_get_connection(call), nullptr,
        g_dbus_method_invocation_get_object_path(call), DmaBuf3Interface, "Release",
        g_variant_new("(tt@ah)", id, serial,
                      g_variant_new_array(G_VARIANT_TYPE_HANDLE, nullptr, 0)),
        nullptr);
}

} // namespace vqt

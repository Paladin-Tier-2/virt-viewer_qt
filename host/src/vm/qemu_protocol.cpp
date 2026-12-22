#include "vm/qemu_protocol.hpp"

#include <gio/gio.h>

#include <cstddef>
#include <string>

namespace vqt::qemu {
namespace {

std::string argumentSignature(GDBusArgInfo **arguments) {
    std::string result;
    if (arguments != nullptr) {
        for (std::size_t i = 0; arguments[i] != nullptr; ++i) {
            result += arguments[i]->signature;
        }
    }
    return result;
}

} // namespace

std::optional<std::uint32_t> firstGraphicConsole(std::span<const ConsoleInfo> consoles) noexcept {
    for (const ConsoleInfo &console : consoles) {
        if (console.type == "Graphic") {
            return console.id;
        }
    }
    return std::nullopt;
}

bool introspectionHasMethodSignature(const char *xml, const char *interfaceName,
                                     const char *methodName, const char *inputSignature,
                                     const char *outputSignature) {
    if (xml == nullptr) {
        return false;
    }

    GError *error       = nullptr;
    GDBusNodeInfo *node = g_dbus_node_info_new_for_xml(xml, &error);
    if (node == nullptr) {
        g_clear_error(&error);
        return false;
    }

    GDBusInterfaceInfo *interfaceInfo = g_dbus_node_info_lookup_interface(node, interfaceName);
    GDBusMethodInfo *method = interfaceInfo == nullptr
                                  ? nullptr
                                  : g_dbus_interface_info_lookup_method(interfaceInfo, methodName);
    const bool matches      = method != nullptr &&
                              argumentSignature(method->in_args) == inputSignature &&
                              argumentSignature(method->out_args) == outputSignature;
    g_dbus_node_info_unref(node);
    return matches;
}

UiInfoApi uiInfoApi(const char *xml) {
    if (introspectionHasMethodSignature(xml, "org.qemu.Display1.UIInfo", "Apply", "a{sv}", ""))
        return UiInfoApi::Apply;
    if (introspectionHasMethodSignature(xml, "org.qemu.Display1.Console", "SetUIInfo2", "qqiiuuu",
                                        ""))
        return UiInfoApi::SetUIInfo2;
    return UiInfoApi::Legacy;
}

} // namespace vqt::qemu

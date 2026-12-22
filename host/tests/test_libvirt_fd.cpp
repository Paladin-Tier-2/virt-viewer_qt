#include "vm/libvirt_fd.hpp"

#include <iostream>
#include <stdexcept>
#include <string_view>

extern "C" const char *mockCalls();

namespace {
void check(const char *name, std::string_view expected, std::string_view error = "",
           std::stop_token stop = {}) {
    const char *uri = std::string_view(name) == "offline" ? "mock:///offline" : "mock:///test";
    std::string message;
    char byte = 0;
    try {
        auto fd = vqt::openLibvirtGraphicsFd(uri, name, stop);
        if (read(fd.get(), &byte, 1) != 1 || byte != 'Q') {
            throw std::logic_error("Invalid graphics FD");
        }
    } catch (const std::runtime_error &failure) {
        message = failure.what();
    }
    if (mockCalls() != expected || message.empty() != error.empty() ||
        message.find(error) == std::string::npos) {
        std::cerr << name << ": " << mockCalls() << " (" << message << ")\n";
        throw std::logic_error("Unexpected lifecycle");
    }
}
} // namespace

int main() {
    check("1", "connect lookup state graphics free close");
    check("2", "connect lookup state graphics free close");
    check("3", "connect lookup state resume graphics free close");
    check("5", "connect lookup state start graphics free close");
    check("5-disabled", "connect lookup state start graphics free close");
    check("5-invalid", "connect lookup state free close", "Invalid Venus");
    check("5-delay", "connect lookup state start graphics graphics free close");
    check("offline", "connect", "fixture failure");
    check("missing", "connect lookup close", "Looking up");
    check("-1", "connect lookup state free close", "Reading state");
    check("3-fail", "connect lookup state resume free close", "Resuming");
    check("5-fail", "connect lookup state start free close", "Starting");
    check("1-fail", "connect lookup state graphics free close", "Opening D-Bus");
    std::stop_source closed;
    closed.request_stop();
    check("5", "connect lookup state free close", "Viewer closed", closed.get_token());
    for (auto unsupported : {"0", "4", "6", "7", "99"}) {
        check(unsupported, "connect lookup state free close", "cannot be opened");
    }
}

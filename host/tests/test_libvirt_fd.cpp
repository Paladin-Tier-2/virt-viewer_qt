#include "test_support.hpp"
#include "vm/gpu_xml.hpp"
#include "vm/libvirt_fd.hpp"
#include "vm/venus.hpp"

#include <dlfcn.h>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>

extern "C" const char *mockCalls();

static bool serverExited = false;

// Exercise the real paused boot and FD handoff without starting a GPU server.
vqt::UniqueFd vqt::startVenusRenderer(const GpuConfig &config) {
    CHECK(config.fdset == 718 && config.driver == "vk.json");
    if (!config.bootXml.isEmpty()) {
        const auto boot = gpuConfig(config.bootXml);
        CHECK(boot.renderNode == config.renderNode && boot.driver == config.driver);
        CHECK(boot.eglVendor == "egl.json");
    }
    static UniqueFd peer;
    int pair[2];
    CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) == 0);
    peer = UniqueFd(pair[1]);
    if (serverExited) peer = UniqueFd{};
    return UniqueFd(pair[0]);
}

namespace {
void check(const char *name, std::string_view expected, std::string_view error = "",
           std::stop_token stop = {}, const vqt::Gpu &gpu = {}) {
    const char *uri = std::string_view(name) == "offline" ? "mock:///offline" : "qemu:///session";
    std::string message;
    char byte = 0;
    try {
        auto fd = vqt::openLibvirtGraphicsFd(uri, name, stop, gpu);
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
    // Load both library names from the executable's fixture directory before Qt resolves QMP.
    auto *qemu = dlopen("libvirt-qemu.so.0", RTLD_NOW);
    CHECK(qemu && dlsym(qemu, "mockCalls"));
    check("1", "connect lookup state graphics free close");
    check("2", "connect lookup state graphics free close");
    check("3", "connect lookup state resume graphics free close");
    check("5", "connect lookup state start graphics free close");
    check("5-disabled", "connect lookup state start graphics free close");
    const auto unset = vqt::domainGpu("qemu:///session", "1", {});
    CHECK(unset.name.isEmpty() && unset.source == vqt::GpuSource::Unmanaged);
    check("5", "connect lookup state start graphics free close", "", {}, unset);
    const auto saved = vqt::domainGpu("qemu:///session", "5", {});
    CHECK(saved.name.isEmpty() && saved.source == vqt::GpuSource::Unmanaged);
    check("1", "connect lookup state graphics free close", "", {}, saved);
    check("3-venus", "connect lookup state free close", "Venus configuration changed", {}, saved);
    // Both initial startup and reconnect must resolve the domain's Venus node.
    for (const char *vm : {"1-venus", "5-venus"}) {
        try {
            vqt::domainGpu("qemu:///session", vm, {});
            CHECK(false);
        } catch (const std::runtime_error &error) {
            CHECK(std::string_view(error.what()).find("/dev/dri/old") != std::string_view::npos);
        }
    }
    for (const char *vm : {"1-gpu", "5"}) {
        try {
            vqt::domainGpu("qemu:///session", vm, "amd");
            CHECK(false);
        } catch (const std::runtime_error &error) {
            CHECK(std::string_view(error.what()).find("viewer-managed Venus") !=
                  std::string_view::npos);
        }
    }
    try {
        vqt::domainGpu("qemu+ssh://server/system", "1-venus", "nvidia");
        CHECK(false);
    } catch (const std::invalid_argument &) {
    }
    const vqt::Gpu attached{
        "amd", "/dev/dri/old", "vk.json", "egl.json", vqt::GpuSource::RunningDomain, 718};
    check("5", "connect lookup state free close", "VM stopped during reconnect", {}, attached);
    check("1-gpu", "connect lookup state free close", "Venus configuration changed", {}, attached);
    check("1-venus", "connect lookup state graphics free close", "", {}, attached);
    check("3-venus", "connect lookup state resume graphics free close", "", {}, attached);
    auto switched       = attached;
    switched.renderNode = "/dev/dri/other";
    check("3-venus", "connect lookup state free close", "VM GPU changed", {}, switched);
    switched.source = vqt::GpuSource::SavedDomain;
    check("5-venus", "connect lookup state free close", "VM GPU changed", {}, switched);
    switched.renderNode = "/dev/dri/old";
    check("3-venus", "connect lookup state free close", "VM started during GPU selection", {},
          switched);
    check("5-venus-conflict", "connect lookup state free close", "conflicts", {}, switched);
    check("5-venus", "connect lookup state saved start-paused attach resume graphics free close",
          "", {}, switched);
    switched.renderNode = "/dev/dri/other";
    switched.source     = vqt::GpuSource::Preference;
    check("3-venus", "connect lookup state free close", "VM started during GPU selection", {},
          switched);
    check("5", "connect lookup state free close", "GPU selection requires", {}, switched);
    check("5-venus", "connect lookup state saved create free attach resume graphics free close", "",
          {}, switched);
    check("5-venus-saved", "connect lookup state saved free close", "managed save", {}, switched);
    serverExited = true;
    check("5-venus", "connect lookup state saved create free attach state destroy free close",
          "renderer exited", {}, switched);
    serverExited = false;
    check("5-venus-resume",
          "connect lookup state saved create free attach resume state destroy free close",
          "Resuming", {}, switched);
    check("5-venus-create", "connect lookup state saved create free close", "fixture failure", {},
          switched);
    check("5-venus-attach",
          "connect lookup state saved create free attach state destroy free close", "Attaching", {},
          switched);
    check("5-venus-running", "connect lookup state saved create free attach state free close",
          "Attaching", {}, switched);
    check("5-venus-cleanup",
          "connect lookup state saved create free attach state destroy free close",
          "Check the VM state", {}, switched);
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
    dlclose(qemu);
}

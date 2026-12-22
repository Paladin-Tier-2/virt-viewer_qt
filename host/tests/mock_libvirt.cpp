#include <cstring>
#include <string>
#include <unistd.h>

namespace {
std::string calls;
std::string scenario;
int attempts;
} // namespace

extern "C" {

const char *mockCalls() {
    return calls.c_str();
}

const char *virGetLastErrorMessage() {
    return "fixture failure";
}

void *virConnectOpen(const char *uri) {
    calls = "connect";
    return std::string(uri) == "mock:///test" ? &calls : nullptr;
}

void *virDomainLookupByName(void *, const char *name) {
    calls += " lookup";
    scenario = name;
    attempts = 0;
    return scenario == "missing" ? nullptr : &scenario;
}

int virDomainGetState(void *, int *state, int *, unsigned) {
    calls += " state";
    *state = std::stoi(scenario);
    return *state < 0 ? -1 : 0;
}

char *virDomainGetXMLDesc(void *, unsigned) {
    if (scenario == "5-invalid")
        return strdup("<domain xmlns:q='http://libvirt.org/schemas/domain/qemu/1.0'>"
                      "<q:property name='x-venus-server-fdset' value='bad'/></domain>");
    if (scenario == "5-disabled")
        return strdup("<domain xmlns:q='http://libvirt.org/schemas/domain/qemu/1.0'>"
                      "<q:property name='x-venus-server-fdset' value='-1'/></domain>");
    return strdup("<domain/>");
}

int virDomainCreate(void *) {
    calls += " start";
    return scenario == "5-fail" ? -1 : 0;
}

int virDomainResume(void *) {
    calls += " resume";
    return scenario == "3-fail" ? -1 : 0;
}

int virDomainOpenGraphics(void *, unsigned index, int fd, unsigned flags) {
    calls += " graphics";
    if (index != 0 || flags != 1 || scenario == "1-fail" ||
        (scenario == "5-delay" && attempts++ == 0)) {
        return -1;
    }
    return write(fd, "Q", 1) == 1 ? 0 : -1;
}

int virDomainFree(void *) {
    calls += " free";
    return 0;
}

int virConnectClose(void *) {
    calls += " close";
    return 0;
}
}

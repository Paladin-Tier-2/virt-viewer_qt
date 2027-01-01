#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>

namespace {
std::string calls;
std::string scenario;
int attempts;
int live;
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
    const std::string address(uri);
    return address == "mock:///test" || address == "qemu:///session" ? &calls : nullptr;
}

void *virDomainLookupByName(void *, const char *name) {
    calls += " lookup";
    scenario = name;
    attempts = 0;
    return scenario == "missing" ? nullptr : &scenario;
}

int virDomainGetState(void *domain, int *state, int *, unsigned) {
    calls += " state";
    if (domain == &live)
        *state = scenario == "5-venus-running" ? 1 : 3;
    else
        *state = std::stoi(scenario);
    return *state < 0 ? -1 : 0;
}

char *virDomainGetXMLDesc(void *, unsigned flags) {
    if ((scenario.starts_with("5-venus") && flags == 3) || scenario == "1-venus" ||
        scenario == "3-venus" || scenario == "5-venus" || scenario == "5-venus-conflict") {
        std::string xml = R"(<domain xmlns:q="http://libvirt.org/schemas/domain/qemu/1.0">
            <uuid>test-id</uuid>
            <devices><graphics type="dbus"><gl enable="yes" rendernode="/dev/dri/old"/></graphics></devices>
            <q:override><q:device><q:frontend>
            <q:property name="x-venus-server-fdset" value="718"/>
            </q:frontend></q:device></q:override>)";
        if (scenario == "5-venus-conflict")
            xml +=
                "<q:commandline><q:env name='VK_DRIVER_FILES' value='other.json'/></q:commandline>";
        return strdup((xml + "</domain>").c_str());
    }
    if (scenario == "1-gpu" || scenario == "3-gpu")
        return strdup("<domain><devices><graphics type='dbus'><gl enable='yes' "
                      "rendernode='/dev/dri/old'/></graphics></devices></domain>");
    if (scenario == "5-invalid")
        return strdup("<domain xmlns:q='http://libvirt.org/schemas/domain/qemu/1.0'>"
                      "<q:override><q:device><q:frontend>"
                      "<q:property name='x-venus-server-fdset' value='bad'/>"
                      "</q:frontend></q:device></q:override></domain>");
    if (scenario == "5-disabled")
        return strdup("<domain xmlns:q='http://libvirt.org/schemas/domain/qemu/1.0'>"
                      "<q:override><q:device><q:frontend>"
                      "<q:property name='x-venus-server-fdset' value='-1'/>"
                      "</q:frontend></q:device></q:override></domain>");
    return strdup("<domain/>");
}

int virDomainCreate(void *) {
    calls += " start";
    return scenario == "5-fail" ? -1 : 0;
}

int virDomainHasManagedSaveImage(void *, unsigned) {
    calls += " saved";
    return scenario == "5-venus-saved";
}

int virDomainCreateWithFlags(void *domain, unsigned flags) {
    calls += " start-paused";
    return domain == &scenario && scenario == "5-venus" && flags == 1 ? 0 : -1;
}

void *virDomainCreateXML(void *connection, const char *xml, unsigned flags) {
    calls += " create";
    if (connection != &calls || flags != 17 || !strstr(xml, "<uuid>test-id</uuid>") ||
        !strstr(xml, "rendernode=\"/dev/dri/other\"") || scenario == "5-venus-create")
        return nullptr;
    return &live;
}

int virDomainQemuMonitorCommandWithFiles(void *domain, const char *cmd, unsigned count, int *fds,
                                         unsigned *, int **, char **reply, unsigned) {
    calls += " attach";
    if ((domain != &live && !(domain == &scenario && scenario == "5-venus")) || count != 1 ||
        fcntl(*fds, F_GETFD) < 0 || !strstr(cmd, "\"add-fd\"") || !strstr(cmd, "\"fdset-id\":718"))
        return -1;
    const bool success = scenario == "5-venus" || scenario == "5-venus-resume";
    *reply = strdup(success ? R"({"return":{"fdset-id":718}})" : R"({"return":{"fdset-id":719}})");
    return 0;
}

int virDomainDestroy(void *domain) {
    calls += domain == &live ? " destroy" : " wrong-domain";
    return scenario == "5-venus-cleanup" ? -1 : 0;
}

int virDomainResume(void *) {
    calls += " resume";
    return scenario == "3-fail" || scenario == "5-venus-resume" ? -1 : 0;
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

#include "vm/qemu_protocol.hpp"

#include "test_support.hpp"

#include <cstdlib>
#include <iostream>
#include <vector>

namespace {

void testSelectsFirstGraphicConsole() {
    const std::vector<vqt::qemu::ConsoleInfo> consoles{{0, "Text"}, {2, "Graphic"}, {3, "Graphic"}};
    CHECK(vqt::qemu::firstGraphicConsole(consoles) == 2);
}

void testDoesNotSelectWhenNoGraphicConsoleExists() {
    const std::vector<vqt::qemu::ConsoleInfo> consoles{{0, "Text"}, {1, "Other"}};
    CHECK(!vqt::qemu::firstGraphicConsole(consoles));
}

void testUiInfoNegotiation() {
    using namespace vqt::qemu;
    const std::string prototype = R"xml(
    <interface name="org.qemu.Display1.Console">
      <method name="SetUIInfo2">
        <arg type="q"/><arg type="q"/><arg type="i"/><arg type="i"/>
        <arg type="u"/><arg type="u"/><arg type="u"/>
      </method>
    </interface>)xml";
    const std::string apply     = R"xml(
    <interface name="org.qemu.Display1.UIInfo">
      <method name="Apply"><arg type="a{sv}"/></method>
    </interface>)xml";
    CHECK(uiInfoApi("<node/>") == UiInfoApi::Legacy);
    CHECK(uiInfoApi(("<node>" + prototype + "</node>").c_str()) == UiInfoApi::SetUIInfo2);
    CHECK(uiInfoApi(("<node>" + prototype + apply + "</node>").c_str()) == UiInfoApi::Apply);
    CHECK(uiInfoApi("<node><interface name='org.qemu.Display1.UIInfo'>"
                    "<method name='Apply'><arg type='u'/></method>"
                    "</interface></node>") == UiInfoApi::Legacy);
}

void testChecksCompleteMethodSignatures() {
    constexpr char introspection[] = R"xml(
<node>
  <interface name='org.qemu.Display1.Console'>
    <method name='RegisterListener'>
      <arg type='h' direction='in'/>
    </method>
    <method name='SetUIInfo'>
      <arg type='q' direction='in'/><arg type='q' direction='in'/>
      <arg type='i' direction='in'/><arg type='i' direction='in'/>
      <arg type='u' direction='in'/><arg type='u' direction='in'/>
    </method>
  </interface>
  <interface name='org.qemu.Display1.Mouse'>
    <method name='Scroll'>
      <arg type='i' direction='in'/><arg type='i' direction='in'/>
    </method>
  </interface>
</node>
)xml";
    using vqt::qemu::introspectionHasMethodSignature;
    CHECK(introspectionHasMethodSignature(introspection, "org.qemu.Display1.Mouse", "Scroll", "ii",
                                          ""));
    CHECK(!introspectionHasMethodSignature(introspection, "org.qemu.Display1.Mouse", "Scroll", "uu",
                                           ""));
    CHECK(!introspectionHasMethodSignature(introspection, "org.qemu.Display1.Mouse", "Scroll", "ii",
                                           "b"));
    CHECK(introspectionHasMethodSignature(introspection, "org.qemu.Display1.Console",
                                          "RegisterListener", "h", ""));
    CHECK(introspectionHasMethodSignature(introspection, "org.qemu.Display1.Console", "SetUIInfo",
                                          "qqiiuu", ""));
    CHECK(!introspectionHasMethodSignature(introspection, "org.qemu.Display1.Console",
                                           "RegisterListener", "u", ""));
    CHECK(!introspectionHasMethodSignature(introspection, "org.qemu.Display1.Console",
                                           "RegisterListener", "h", "u"));
    CHECK(!introspectionHasMethodSignature(introspection, "org.qemu.Display1.Console", "Missing",
                                           "", ""));
    CHECK(!introspectionHasMethodSignature(nullptr, "org.qemu.Display1.Console", "RegisterListener",
                                           "h", ""));
}

} // namespace

int main() {
    try {
        testSelectsFirstGraphicConsole();
        testDoesNotSelectWhenNoGraphicConsoleExists();
        testChecksCompleteMethodSignatures();
        testUiInfoNegotiation();
        return EXIT_SUCCESS;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}

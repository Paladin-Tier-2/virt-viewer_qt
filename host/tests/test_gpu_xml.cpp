#include "test_support.hpp"
#include "vm/gpu_xml.hpp"

#include <QXmlStreamReader>

namespace {
const QByteArray domain = R"(<domain xmlns:q="http://libvirt.org/schemas/domain/qemu/1.0">
  <metadata><m:data xmlns:m="urn:test" m:id="42">a &amp; b</m:data>
    <env xmlns="urn:other" name="VK_DRIVER_FILES" value="metadata.json"/>
  </metadata>
  <devices>
    <graphics type="dbus" p2p="yes" address="unix:path=/run/test">
      <gl enable="yes" rendernode="/dev/dri/old"/>
    </graphics>
    <graphics type="spice"><gl enable="yes" rendernode="other"/></graphics>
  </devices>
  <q:commandline>
    <q:arg value="-some-option"/>
    <q:env name="OTHER" value="keep"/>
    <q:env name="VK_DRIVER_FILES" value="old.json"/>
  </q:commandline>
  <q:override><q:device alias="ua-venus"><q:frontend>
    <q:property name="x-venus-server-fdset" type="signed" value="718"/>
  </q:frontend></q:device></q:override>
</domain>)";

const vqt::Gpu amd{"amd", "/dev/dri/new", "vk&test.json", "egl.json"};

QByteArray selectGpu(const QByteArray &xml) {
    const auto config = vqt::gpuConfig(xml, amd);
    CHECK(config.driver == "vk&test.json" && config.fdset == 718);
    return config.bootXml;
}

void checkSelection(const QByteArray &xml) {
    const auto selected = selectGpu(xml);
    const auto config   = vqt::gpuConfig(selected);
    CHECK(config.renderNode == "/dev/dri/new" && config.eglVendor == "egl.json");
    CHECK(selected.contains("rendernode=\"other\""));
    CHECK(selected.contains("<m:data xmlns:m=\"urn:test\" m:id=\"42\">a &amp; b</m:data>"));
    CHECK(selected.contains("value=\"metadata.json\""));
    CHECK(selected.contains("value=\"718\""));

    QXmlStreamReader reader(selected);
    int vulkan = 0, egl = 0;
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement() || reader.name() != u"env" ||
            reader.namespaceUri() != u"http://libvirt.org/schemas/domain/qemu/1.0")
            continue;
        const auto attrs = reader.attributes();
        if (attrs.value("name") == u"VK_DRIVER_FILES") {
            CHECK(attrs.value("value") == u"vk&test.json");
            ++vulkan;
        } else if (attrs.value("name") == u"__EGL_VENDOR_LIBRARY_FILENAMES") {
            CHECK(attrs.value("value") == u"egl.json");
            ++egl;
        }
    }
    CHECK(!reader.hasError() && vulkan == 1 && egl == 1);
}

void reject(const QByteArray &xml, bool inspect = false) {
    try {
        vqt::gpuConfig(xml, inspect ? vqt::Gpu{} : amd);
    } catch (const std::runtime_error &) {
        return;
    }
    CHECK(false);
}
} // namespace

int main() {
    const auto original = vqt::gpuConfig(domain);
    CHECK(original.renderNode == "/dev/dri/old" && original.driver == "old.json");
    CHECK(original.bootXml.isEmpty() && original.fdset == 718);
    const auto metadata = QByteArray(domain).replace(
        "</domain>", "<metadata><q:property name='x-venus-server-fdset' value='12'/>"
                     "<q:env name='VK_DRIVER_FILES' value='unrelated.json'/></metadata></domain>");
    const auto inspected = vqt::gpuConfig(metadata);
    CHECK(inspected.driver == original.driver && inspected.fdset == original.fdset);
    CHECK(inspected.bootXml.isEmpty());
    const auto rewritten = selectGpu(metadata);
    CHECK(rewritten.contains("value=\"unrelated.json\""));
    CHECK(rewritten.contains("value=\"12\""));
    CHECK(vqt::gpuConfig(rewritten).fdset == 718);
    checkSelection(QByteArray(domain)
                       .replace("xmlns:q=", "xmlns:emu=")
                       .replace("<q:", "<emu:")
                       .replace("</q:", "</emu:"));
    checkSelection(QByteArray(domain)
                       .replace("<q:commandline>",
                                "<commandline xmlns='http://libvirt.org/schemas/domain/qemu/1.0'>")
                       .replace("</q:commandline>", "</commandline>")
                       .replace("<q:env ", "<env "));
    const auto selected = selectGpu(domain);
    CHECK(selected.contains("value=\"-some-option\"") && selected.contains("value=\"keep\""));
    const auto stale = QByteArray(domain).replace(
        "<q:commandline>", "<q:commandline><q:env name='DRI_PRIME' value='1'/>"
                           "<q:env name='VK_ICD_FILENAMES' value='stale.json'/>"
                           "<q:env name='GBM_BACKEND' value='nvidia-drm'/>");
    const auto clean = selectGpu(stale);
    CHECK(!clean.contains("DRI_PRIME") && !clean.contains("VK_ICD_FILENAMES") &&
          !clean.contains("GBM_BACKEND"));
    CHECK(clean == selected);
    CHECK(vqt::gpuConfig(stale).bootXml.isEmpty());
    checkSelection(domain);
    checkSelection(QByteArray(selected).replace("egl.json", "old-egl.json"));
    auto missing = domain;
    missing.remove(missing.indexOf("<q:commandline>"),
                   missing.indexOf("<q:override>") - missing.indexOf("<q:commandline>"));
    checkSelection(
        missing
            .replace("<domain xmlns:q=\"http://libvirt.org/schemas/domain/qemu/1.0\">", "<domain>")
            .replace("<q:override>",
                     "<q:override xmlns:q=\"http://libvirt.org/schemas/domain/qemu/1.0\">"));

    const auto duplicate = QByteArray(domain).replace("spice", "dbus");
    CHECK(vqt::gpuConfig("<domain/>").renderNode.isEmpty());
    for (bool inspect : {true, false}) {
        reject(duplicate, inspect);
        reject(QByteArray(domain).replace("<devices>", "<devices><graphics type='vnc'/>"), inspect);
        reject(QByteArray(domain).replace("enable=\"yes\"", "enable=\"no\""), inspect);
    }
    reject(QByteArray(domain).replace("dbus", "spice"));
    reject(QByteArray(domain).replace("<gl ", "<gl enable='yes'/><gl "));
    reject(QByteArray(domain).replace("718", "-1"));
    reject(QByteArray(domain).replace("OTHER", "VK_DRIVER_FILES"));
    reject(QByteArray(domain).replace("</q:commandline>", "</q:commandline><q:commandline/>"));
    reject(QByteArray(domain).replace("domain/qemu/1.0", "domain/other/1.0"));
    reject(domain.chopped(1));
}

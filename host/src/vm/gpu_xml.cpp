#include "vm/gpu_xml.hpp"

#include <QSet>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <algorithm>
#include <stdexcept>

namespace vqt {
namespace {
const QString Qemu = QStringLiteral("http://libvirt.org/schemas/domain/qemu/1.0");

constexpr auto CommandLine = u"/domain/q:commandline";
constexpr auto Environment = u"/domain/q:commandline/q:env";
constexpr auto Property    = u"/domain/q:override/q:device/q:frontend/q:property";

// Match the namespace URI, regardless of the prefix chosen by libvirt.
void enterElement(QString &path, const QXmlStreamReader &reader) {
    path += '/';
    if (reader.namespaceUri() == Qemu)
        path += "q:";
    else if (!reader.namespaceUri().isEmpty())
        path += "other:";
    path += reader.name();
}

int readFdset(QStringView value) {
    bool ok;
    const int fdset = value.toInt(&ok);
    if (!ok || fdset < -1) throw std::runtime_error("Invalid Venus renderer fd set");
    return fdset;
}

void writeGl(QXmlStreamWriter &writer, const QXmlStreamReader &reader, const Gpu &gpu) {
    writer.writeStartElement("gl");
    for (const auto &ns : reader.namespaceDeclarations())
        writer.writeNamespace(ns.namespaceUri().toString(), ns.prefix().toString());
    for (const auto &attr : reader.attributes()) {
        if (attr.qualifiedName() != u"rendernode") writer.writeAttribute(attr);
    }
    writer.writeAttribute("rendernode", QString::fromUtf8(gpu.renderNode));
}

void writeEnvironment(QXmlStreamWriter &writer, const Gpu &gpu) {
    auto write = [&](const QString &name, const QByteArray &value) {
        writer.writeEmptyElement(Qemu, "env");
        writer.writeAttribute("name", name);
        writer.writeAttribute("value", QString::fromUtf8(value));
    };
    write("VK_DRIVER_FILES", gpu.vulkanDriver);
    write("__EGL_VENDOR_LIBRARY_FILENAMES", gpu.eglVendor);
}

struct EnvironmentSettings {
    QSet<QByteArray> seen;

    // Keep unrelated variables in place. The two selected values are emitted
    // together at the end of the QEMU command line.
    bool readVariable(const QXmlStreamAttributes &attrs, GpuConfig &config) {
        const auto name = attrs.value("name").toUtf8();
        if (name != "VK_DRIVER_FILES" && name != "__EGL_VENDOR_LIBRARY_FILENAMES")
            return std::find(std::begin(GpuOverrides), std::end(GpuOverrides), name) !=
                   std::end(GpuOverrides);
        if (seen.contains(name)) throw std::runtime_error("Duplicate QEMU GPU environment");
        seen.insert(name);
        auto &value = name == "VK_DRIVER_FILES" ? config.driver : config.eglVendor;
        value       = attrs.value("value").toUtf8();
        return true;
    }
};

} // namespace

GpuConfig gpuConfig(const QByteArray &xml, const Gpu &gpu) {
    const bool apply = !gpu.name.isEmpty();
    if (apply &&
        (gpu.renderNode.isEmpty() || gpu.vulkanDriver.isEmpty() || gpu.eglVendor.isEmpty()))
        throw std::runtime_error("Incomplete GPU selection");

    GpuConfig result;
    QXmlStreamReader reader(xml);
    QXmlStreamWriter writer(&result.bootXml);
    QString path;
    bool seenGraphics = false, dbus = false, gl = false, invalidDisplay = false;
    bool commandLine = false, seenFdset = false;
    EnvironmentSettings environment;

    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.hasError()) break;
        if (reader.isStartElement()) {
            enterElement(path, reader);
            const auto attrs = reader.attributes();
            if (path == u"/domain/devices/graphics") {
                // virDomainOpenGraphics opens index zero.
                dbus = attrs.value("type") == u"dbus";
                if (dbus && seenGraphics) invalidDisplay = true;
                seenGraphics = true;
            } else if (dbus && path == u"/domain/devices/graphics/gl") {
                if (gl || attrs.value("enable") != u"yes") invalidDisplay = true;
                gl                = true;
                result.renderNode = attrs.value("rendernode").toUtf8();
                if (apply) {
                    writeGl(writer, reader, gpu);
                    continue;
                }
            } else if (path == CommandLine) {
                if (commandLine) throw std::runtime_error("Multiple QEMU command lines");
                commandLine = true;
            } else if (path == Property && attrs.value("name") == u"x-venus-server-fdset") {
                if (seenFdset) throw std::runtime_error("Duplicate Venus renderer fd set");
                seenFdset    = true;
                result.fdset = readFdset(attrs.value("value"));
            } else if (path == Environment) {
                const bool gpuVariable = environment.readVariable(attrs, result);
                if (apply && gpuVariable) {
                    reader.skipCurrentElement();
                    path.truncate(path.lastIndexOf('/'));
                    continue;
                }
            }
        } else if (reader.isEndElement()) {
            if (apply && path == CommandLine) writeEnvironment(writer, gpu);
            if (apply && path == u"/domain" && !commandLine) {
                writer.writeStartElement(Qemu, "commandline");
                writeEnvironment(writer, gpu);
                writer.writeEndElement();
            }
            path.truncate(path.lastIndexOf('/'));
        }
        if (apply) writer.writeCurrentToken(reader);
    }
    if (reader.hasError() || writer.hasError())
        throw std::runtime_error("Invalid libvirt domain XML");
    if (result.fdset >= 0 && (!gl || invalidDisplay))
        throw std::runtime_error(
            "Viewer-managed Venus requires one enabled D-Bus GL display at index zero");
    if (apply) {
        if (result.fdset < 0)
            throw std::runtime_error("GPU selection requires D-Bus GL and viewer-managed Venus");
        result.driver     = gpu.vulkanDriver;
        result.eglVendor  = gpu.eglVendor;
        result.renderNode = gpu.renderNode;
    }
    return result;
}

} // namespace vqt

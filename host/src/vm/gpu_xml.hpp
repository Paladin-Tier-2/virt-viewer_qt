#pragma once

#include "app/gpu.hpp"

namespace vqt {

struct GpuConfig {
    int fdset = -1;
    QByteArray driver;
    QByteArray eglVendor;
    QByteArray renderNode;
    QByteArray bootXml; // Empty unless the user selected a GPU for this cold boot.

    QByteArray rendererPath() const;
};

GpuConfig gpuConfig(const QByteArray &xml, const Gpu &gpu = {});

} // namespace vqt

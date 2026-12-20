#pragma once

namespace vqt {
// Returns false for domains that use QEMU's ordinary renderer startup.
bool startWithVenus(void *domain, const char *xml);
} // namespace vqt

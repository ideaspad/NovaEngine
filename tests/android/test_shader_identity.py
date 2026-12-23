"""Host check of the Vulkan Open path with real startup and RHI identity types."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


HOST = r"""
#include <assert.h>
#include <stdio.h>
#include "device/rhi_types.hpp"
#include "backends/vulkan/vulkan_requirements.hpp"

namespace nova::rhi {
struct Diagnostics { vulkan::Startup startup{}; };
struct Device {
    bool lost = false;
    bool IsLost() const { return lost; }
    // FIELDS
    // GETTER
    void Open(const Diagnostics& diagnostics) {
        // CAPTURE
    }
};
void Exercise() {
    Diagnostics discovery{};
    auto& start = discovery.startup;
    start.selected = 1;
    start.examined = 2;
    start.adapters[0].driverVersion = 812;
    start.adapters[0].vendorId = 1;
    start.adapters[0].deviceId = 5;
    auto& chosen = start.adapters[1];
    chosen.vendorId = 11;
    chosen.deviceId = 22;
    Device unknown;
    unknown.Open(discovery);
    assert(!unknown.GetShaderCacheIdentity().IsAvailable());
    chosen.driverVersion = UINT32_MAX;
    Device full;
    full.Open(discovery);
    const auto key = full.GetShaderCacheIdentity();
    assert(key.IsAvailable() && key.vendorId == 11 && key.deviceId == 22);
    assert(key.driverVersion == StringView("4294967295"));
    chosen.deviceId = 0;
    Device incomplete;
    incomplete.Open(discovery);
    assert(!incomplete.GetShaderCacheIdentity().IsAvailable());
    start.selected = 0;
    Device replacement;
    replacement.Open(discovery);
    assert(replacement.GetShaderCacheIdentity().driverVersion == StringView("812"));
    discovery = {};
    assert(full.GetShaderCacheIdentity().driverVersion == StringView("4294967295"));
    Device invalid;
    invalid.Open(discovery);
    assert(!invalid.GetShaderCacheIdentity().IsAvailable());
    full.lost = true;
    assert(!full.GetShaderCacheIdentity().IsAvailable());
}
}
int main() { nova::rhi::Exercise(); }
"""


class ShaderIdentityTests(unittest.TestCase):
    def test_only_selected_adapter_and_device_owned_driver(self):
        compiler = next((p for name in ("cl", "g++", "clang++")
                         if (p := shutil.which(name)) and "emsdk" not in p.lower()), None)
        if not compiler:
            self.skipTest("Host C++ compiler unavailable")
        engine = Path(__file__).resolve().parents[2] / "engine"
        rhi = engine / "rendering/rhi"
        source = (rhi / "backends/vulkan/vulkan_device.cpp").read_text(encoding="utf8")
        header = (rhi / "backends/vulkan/vulkan_device.hpp").read_text(encoding="utf8")
        start = source.index("const auto& startup = diagnostics.startup;", source.index("VulkanDevice::Open("))
        capture = source[start:source.index("\n    }\n    return result;", start)]
        start = header.index("[[nodiscard]] ShaderCacheIdentity GetShaderCacheIdentity(")
        getter = header[start:header.index("\n    }", start) + 6].replace(" override", "")
        fields = header[header.index("char m_driverVersion"):header.index("Impl* m_impl")]
        unit = HOST.replace("// FIELDS", fields).replace("// GETTER", getter).replace("// CAPTURE", capture)
        with tempfile.TemporaryDirectory() as work:
            path = Path(work, "identity.cpp")
            path.write_text(unit, encoding="utf8")
            exe = path.with_name("identity.exe" if os.name == "nt" else "identity")
            if Path(compiler).stem.lower() == "cl":
                args = ["/nologo", "/std:c++20", "/W4", "/WX", "/GR-", "/utf-8",
                        f"/I{rhi}", f"/I{engine / 'foundation'}", str(path), f"/Fe:{exe}"]
            else:
                args = ["-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                        f"-I{rhi}", f"-I{engine / 'foundation'}", str(path), "-o", str(exe)]
            subprocess.run([compiler, *args], cwd=work, check=True)
            subprocess.run([str(exe)], cwd=work, check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()

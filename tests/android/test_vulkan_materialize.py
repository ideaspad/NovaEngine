"""Run the Vulkan native-object rollback path without an Android GPU."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


HOST = r"""
#include <assert.h>
#include "device/handles.hpp"
#include "sequence/error.hpp"

namespace nova::rhi {
using u64 = uint64_t;
template <class T> Result<T> Fail(const char* msg, ErrorCode code) {
    return Result<T>::Failure({code, StringView("RHI.Vulkan"), StringView(msg), 42});
}
struct Object { ResourceKind kind{}; u64 raw = 0; };
struct Backend {
    Object objects[1]{};
    int releases = 0;
    Object* Find(ResourceKind kind, u64 raw) {
        auto& o = objects[0];
        return o.raw == raw && o.kind == kind ? &o : nullptr;
    }
    void Release(Object& o) {
        assert(o.raw == 17);
        ++releases;
        o = {};
    }
};
struct VulkanDevice {
    Backend backend;
    Backend* m_impl = &backend;
    int discards = 0;
    bool lost = false;
    bool IsLost() const { return lost; }
    // No deferred-destruction queue is available to a failed creation.
    void DiscardUnpublished(BufferHandle handle) {
        assert(!lost && handle.value == 17);
        assert(!backend.Find(ResourceKind::Buffer, handle.value));
        ++discards;
    }
    template <class H, class Build> Result<H> Materialize(ResourceKind, Result<H>, Build);
};
// MATERIALIZE

void Exercise() {
    VulkanDevice d;
    int calls = 0;
    constexpr auto kind = ResourceKind::Buffer;
    auto fresh = [] { return Result<BufferHandle>::Success(BufferHandle(17)); };
    auto succeed = [&](Object& o) {
        ++calls;
        assert(o.raw == 17 && o.kind == kind);
        return Result<void>::Success();
    };
    auto prior = d.Materialize(kind, Fail<BufferHandle>("slot", ErrorCode::OutOfMemory), succeed);
    assert(prior.Code() == ErrorCode::OutOfMemory && !calls && !d.discards && !d.backend.releases);

    d.backend.objects[0] = {kind, 99};
    auto full = d.Materialize(kind, fresh(), succeed);
    assert(full.Code() == ErrorCode::OutOfCapacity && !calls && d.discards == 1);
    assert(d.backend.Find(kind, 99) && !d.backend.releases);
    d.backend.objects[0] = {};

    auto failed = d.Materialize(kind, fresh(), [](Object&) {
        return Fail<void>("buffer", ErrorCode::OutOfMemory);
    });
    assert(failed.Code() == ErrorCode::OutOfMemory && failed.GetError().position == 42);
    assert(d.backend.releases == 1 && d.discards == 2 && !d.backend.objects[0].raw);
    assert(d.Materialize(kind, fresh(), succeed).Value().value == 17);
    assert(d.Materialize(kind, fresh(), succeed).Value().value == 17);
    assert(calls == 1 && d.backend.releases == 1 && d.discards == 2);

    VulkanDevice lost;
    auto error = lost.Materialize(kind, fresh(), [&](Object&) {
        lost.lost = true; // Vulkan has already invalidated the logical handle table.
        return Fail<void>("device", ErrorCode::DeviceLost);
    });
    assert(error.Code() == ErrorCode::DeviceLost && error.GetError().position == 42);
    assert(lost.backend.releases == 1 && !lost.discards && !lost.backend.objects[0].raw);
}
}
int main() { nova::rhi::Exercise(); }
"""


class VulkanMaterializeTests(unittest.TestCase):
    def test_unpublished_handle_rollback_and_device_loss(self):
        compiler = next((p for name in ("cl", "g++", "clang++")
                         if (p := shutil.which(name)) and "emsdk" not in p.lower()), None)
        if not compiler:
            self.skipTest("Host C++ compiler unavailable")
        engine = Path(__file__).resolve().parents[2] / "engine"
        rhi = engine / "rendering/rhi"
        source = (rhi / "backends/vulkan/vulkan_device.cpp").read_text(encoding="utf8")
        start = source.index("template <class H, class Build> Result<H> VulkanDevice::Materialize")
        method = source[start:source.index("void VulkanDevice::OnBackendDestroy", start)]
        with tempfile.TemporaryDirectory() as work:
            path = Path(work, "materialize.cpp")
            path.write_text(HOST.replace("// MATERIALIZE", method), encoding="utf8")
            exe = path.with_name("materialize.exe" if os.name == "nt" else "materialize")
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

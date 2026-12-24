#include <emscripten/emscripten.h>

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bud02_suite.hpp"
#include "runtime2d_shaders.hpp"
#include "webgl2_device.hpp"

EM_JS(double, bud02_js_wasm_linear_memory_bytes, (), {
    if (typeof HEAPU8 !== 'undefined' && HEAPU8.buffer) {
        const v = HEAPU8.buffer.byteLength;
        if (typeof v === 'number' && Number.isFinite(v) && v >= 1 && v < 18446744073709551616 && Math.floor(v) === v) {
            return v;
        }
    }
    return -1.0;
});

EM_JS(double, bud02_js_heap_used_bytes, (), {
    if (typeof performance !== 'undefined' && performance.memory) {
        const v = performance.memory.usedJSHeapSize;
        if (typeof v === 'number' && Number.isFinite(v) && v >= 1 && v < 18446744073709551616 && Math.floor(v) === v) {
            return v;
        }
    }
    return -1.0;
});

EM_JS(double, bud02_js_heap_total_bytes, (), {
    if (typeof performance !== 'undefined' && performance.memory) {
        const v = performance.memory.totalJSHeapSize;
        if (typeof v === 'number' && Number.isFinite(v) && v >= 1 && v < 18446744073709551616 && Math.floor(v) === v) {
            return v;
        }
    }
    return -1.0;
});

EM_JS(double, bud02_js_heap_limit_bytes, (), {
    if (typeof performance !== 'undefined' && performance.memory) {
        const v = performance.memory.jsHeapSizeLimit;
        if (typeof v === 'number' && Number.isFinite(v) && v >= 1 && v < 18446744073709551616 && Math.floor(v) === v) {
            return v;
        }
    }
    return -1.0;
});

namespace {

using namespace nova;
using namespace nova::bud02;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;

struct WebGL2HostState {
    Unique<WebGL2Device> device{};
};

double GlNowUs(void*) noexcept {
    const double ms = emscripten_get_now();
    if (!isfinite(ms) || ms < 0.0) {
        return 0.0;
    }
    const double us = ms * 1000.0;
    return isfinite(us) ? us : 0.0;
}

OptionalU64 PositiveDoubleToU64(double raw, const char* unavailableReason) noexcept {
    // Reject NaN, Inf, negative, fractional (<1.0 truncates to 0!), non-integer,
    // and >= 2^64 (UB on double-to-uint64_t conversion).
    if (!isfinite(raw) || raw < 1.0 || raw >= 18446744073709551616.0 || floor(raw) != raw) {
        return OptionalU64::Unavailable(unavailableReason);
    }
    const uint64_t val = static_cast<uint64_t>(raw);
    if (val == 0u) {
        return OptionalU64::Unavailable(unavailableReason);
    }
    return OptionalU64::Some(val);
}

Result<DeviceBase*> GlOpenDevice(void* user, AllocatorContext renderAlloc, uint32_t sessionIndex) noexcept {
    if (user == nullptr) {
        return Result<DeviceBase*>::Failure(Error{ErrorCode::InvalidArgument, "Bud02.Gl", "null host state"});
    }
    auto* st = static_cast<WebGL2HostState*>(user);
    st->device.Reset();
    WebGL2DeviceDesc desc{};
    desc.canvasSelector = StringView(sessionIndex == 0u ? "#nova-bud02-timeline" : "#nova-bud02-negative");
    desc.width = kTargetWidth;
    desc.height = kTargetHeight;
    desc.highPerformance = true;
    desc.failIfMajorPerformanceCaveat = true;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    desc.enableValidation = true;
    Result<Unique<WebGL2Device>> created = WebGL2Device::Create(renderAlloc, desc);
    if (created.IsErr()) {
        return Result<DeviceBase*>::Failure(created.GetError());
    }
    st->device = static_cast<Unique<WebGL2Device>&&>(created.Value());
    return Result<DeviceBase*>::Success(st->device.Get());
}

Result<void> GlCloseDevice(void* user, uint32_t sessionIndex, bool* outClean) noexcept {
    if (user == nullptr) {
        if (outClean != nullptr) {
            *outClean = false;
        }
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, "Bud02.Gl", "null host state"});
    }
    auto* st = static_cast<WebGL2HostState*>(user);
    bool clean = false;
    if (st->device.Get() != nullptr) {
        WebGL2Device& gl = *st->device.Get();
        const u32 err = gl.PollGlError();
        clean = (err == 0u && gl.GetContextInfo().isWebGL2 && !gl.IsContextLost());
        printf("gl_diag session=%u glErrors=%u epoch=%u generation=%u\n", sessionIndex, err,
               static_cast<unsigned>(gl.GetEpoch()), gl.GetContextInfo().contextGeneration);
        st->device.Reset();
    }
    if (outClean != nullptr) {
        *outClean = clean;
    }
    return Result<void>::Success();
}

void GlSamplePlatform(void*, const char*, uint32_t, bool, PlatformSample& out) noexcept {
    // 1) OS process WorkingSet/PrivateUsage is NEVER readable inside browser sandbox -> explicit null!
    const char* sandboxReason =
        "Browser sandbox does not expose OS process WorkingSetSize/PrivateUsage to WebAssembly/JS";
    out.workingSetBytes = OptionalU64::Unavailable(sandboxReason);
    out.privateUsageBytes = OptionalU64::Unavailable(sandboxReason);
    out.peakWorkingSetBytes = OptionalU64::Unavailable(sandboxReason);

    // 2) WASM linear memory bytes (real HEAPU8.buffer.byteLength)
    out.wasmLinearMemoryBytes =
        PositiveDoubleToU64(bud02_js_wasm_linear_memory_bytes(), "HEAPU8.buffer unavailable");

    // 3) Chrome JS Heap (performance.memory, or explicit null if unavailable - NEVER 0!)
    const char* jsHeapReason = "performance.memory API not exposed in this browser context";
    out.jsHeapUsedBytes = PositiveDoubleToU64(bud02_js_heap_used_bytes(), jsHeapReason);
    out.jsHeapTotalBytes = PositiveDoubleToU64(bud02_js_heap_total_bytes(), jsHeapReason);
    out.jsHeapLimitBytes = PositiveDoubleToU64(bud02_js_heap_limit_bytes(), jsHeapReason);

    // 4) Driver-private VRAM & VMA are NEVER readable in WebGL2 -> explicit null + reason (NEVER 0!)
    const char* vmaReason = "WebGL2 backend does not use Vulkan VMA";
    const char* vramReason =
        "WebGL2 specification does not expose driver-private device-local VRAM usage or budget; "
        "tracked RHI buffer/texture bytes are reported separately in rhi_tracked_total_bytes";
    out.vmaAllocationCount = OptionalU64::Unavailable(vmaReason);
    out.vmaMemoryBlockCount = OptionalU64::Unavailable(vmaReason);
    out.vmaInternalAlignedBytes = OptionalU64::Unavailable(vmaReason);
    out.deviceLocalVramUsageBytes = OptionalU64::Unavailable(vramReason);
    out.deviceLocalVramBudgetBytes = OptionalU64::Unavailable(vramReason);
    out.deviceLocalVramCapacityBytes = OptionalU64::Unavailable(vramReason);
    out.hostVisibleHeapUsageBytes = OptionalU64::Unavailable(vramReason);
}

Result<void> GlReadback(void* user, TextureHandle target, Span<uint8_t> outRgba) noexcept {
    if (user == nullptr || outRgba.Data() == nullptr || outRgba.Size() == 0u) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, "Bud02.Gl", "invalid readback arguments"});
    }
    auto* st = static_cast<WebGL2HostState*>(user);
    if (st->device.Get() == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::InvalidState, "Bud02.Gl", "no active WebGL2Device"});
    }
    return st->device.Get()->ReadTextureRGBA8TopLeft(target, 0u, outRgba);
}

} // namespace

extern "C" int bud02_run() {
    WebGL2HostState host{};

    BackendHostHooks hooks{};
    hooks.backendName = "webgl2";
    hooks.platformName = "web_wasm32";
    hooks.user = &host;
    hooks.shaders.quadVs = Span<const uint8_t>(reinterpret_cast<const uint8_t*>(nova::runtime2d::shaders::kQuadVsGlsl),
                                               strlen(nova::runtime2d::shaders::kQuadVsGlsl));
    hooks.shaders.quadFs = Span<const uint8_t>(reinterpret_cast<const uint8_t*>(nova::runtime2d::shaders::kQuadFsGlsl),
                                               strlen(nova::runtime2d::shaders::kQuadFsGlsl));
    hooks.shaders.meshVs = Span<const uint8_t>(reinterpret_cast<const uint8_t*>(nova::runtime2d::shaders::kMeshVsGlsl),
                                               strlen(nova::runtime2d::shaders::kMeshVsGlsl));
    hooks.shaders.meshFs = Span<const uint8_t>(reinterpret_cast<const uint8_t*>(nova::runtime2d::shaders::kMeshFsGlsl),
                                               strlen(nova::runtime2d::shaders::kMeshFsGlsl));
    hooks.shaders.entryVs = "main";
    hooks.shaders.entryFs = "main";
    hooks.nowUs = &GlNowUs;
    hooks.openDevice = &GlOpenDevice;
    hooks.closeDevice = &GlCloseDevice;
    hooks.samplePlatform = &GlSamplePlatform;
    hooks.readback = &GlReadback;

    const bool ok = RunBud02Suite(hooks);
    printf("BUD02_WEBGL2 status=%s json_bytes=%zu\n", ok ? "PASS" : "FAIL", gReportJson.Size());
    return ok ? 0 : 1;
}

extern "C" const unsigned char* bud02_image(unsigned index) {
    return index < kCaptureCount ? gImages[index] : nullptr;
}

extern "C" const char* bud02_json_ptr() {
    if (gReportJson.Failed() || gReportJson.Size() > 0xFFFFFFFFu) {
        return "";
    }
    return gReportJson.Data();
}

extern "C" unsigned bud02_json_len() {
    if (gReportJson.Failed() || gReportJson.Size() > 0xFFFFFFFFu) {
        return 0u;
    }
    return static_cast<unsigned>(gReportJson.Size());
}

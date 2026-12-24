#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "d3d12_device.hpp"
#include "memory/allocator.hpp"
#include "parity_scenes.hpp"
#include "parity_shaders_generated.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::parity;

struct D3D12BackendCtx {
    D3D12Device* device = nullptr;
    D3D12Diagnostics* diag = nullptr;
    AllocatorContext alloc{};
    double qpcFreqMs = 1.0;
};

constexpr wchar_t kParityWindowClass[] = L"NovaGpuPixelParityHiddenWnd";

double D3D12NowMs(void* userCtx) noexcept {
    const auto* c = static_cast<const D3D12BackendCtx*>(userCtx);
    if (c == nullptr || c->qpcFreqMs <= 0.0) return 0.0;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) / c->qpcFreqMs;
}

uint32_t D3D12CheckBackendErrors(void* userCtx) noexcept {
    auto* c = static_cast<D3D12BackendCtx*>(userCtx);
    if (c == nullptr || c->device == nullptr || c->diag == nullptr) return 1u;
    c->device->Poll();
    uint32_t errCount = c->diag->errors + c->diag->warnings;
    if (c->device->IsLost()) errCount += 1u;
    if (c->diag->removedReason != 0) errCount += 1u;
    return errCount;
}

Result<void> D3D12UploadTextureRGBA8(void* userCtx, TextureHandle tex, uint32_t w, uint32_t h,
                                     Span<const uint8_t> rgba) noexcept {
    auto* c = static_cast<D3D12BackendCtx*>(userCtx);
    if (c == nullptr || c->device == nullptr || w == 0u || h == 0u) {
        return Error{ErrorCode::InvalidArgument, StringView("Parity.D3D12"), StringView("invalid upload args"), 0u};
    }
    const uint64_t rowBytes = static_cast<uint64_t>(w) * 4u;
    if (rowBytes > UINT64_MAX / h || rgba.Size() != static_cast<size_t>(rowBytes * h)) {
        return Error{ErrorCode::InvalidArgument, StringView("Parity.D3D12"), StringView("upload size mismatch"), 0u};
    }
    D3D12Device& dev = *c->device;
    const uint64_t pitch = (rowBytes + 255u) & ~UINT64_C(255);
    if (pitch > UINT32_MAX || pitch > UINT64_MAX / h) {
        return Error{ErrorCode::InvalidArgument, StringView("Parity.D3D12"), StringView("upload pitch overflow"), 0u};
    }
    const uint64_t totalBytes = pitch * h;
    if (totalBytes > static_cast<uint64_t>(SIZE_MAX)) {
        return Error{ErrorCode::OutOfMemory, StringView("Parity.D3D12"), StringView("staging size overflow"), 0u};
    }

    BufferDesc bd{};
    bd.label = StringView("parity_tex_stage");
    bd.size = totalBytes;
    bd.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
    bd.memory = MemoryType::CPUToGPU;
    auto bufRes = dev.CreateBuffer(bd);
    if (bufRes.IsErr()) return bufRes.GetError();
    const BufferHandle stageBuf = bufRes.Value();

    Array<uint8_t> padded(c->alloc);
    if (!padded.Reserve(static_cast<size_t>(totalBytes))) {
        (void)dev.DestroyBuffer(stageBuf);
        (void)dev.WaitIdle();
        dev.CollectGarbage();
        return Error{ErrorCode::OutOfMemory, StringView("Parity.D3D12"), StringView("staging alloc failed"), 0u};
    }
    for (size_t i = 0u; i < static_cast<size_t>(totalBytes); ++i) {
        if (!padded.TryPushBack(0u)) {
            (void)dev.DestroyBuffer(stageBuf);
            (void)dev.WaitIdle();
            dev.CollectGarbage();
            return Error{ErrorCode::OutOfMemory, StringView("Parity.D3D12"), StringView("staging push failed"), 0u};
        }
    }
    for (uint32_t y = 0u; y < h; ++y) {
        memcpy(padded.Data() + static_cast<size_t>(y) * static_cast<size_t>(pitch),
               rgba.Data() + static_cast<size_t>(y) * static_cast<size_t>(rowBytes), static_cast<size_t>(rowBytes));
    }

    Result<void> res = dev.WriteBuffer(stageBuf, 0u, padded.AsSpan());
    if (res.IsOk()) {
        CommandEncoder enc;
        res = enc.Initialize(dev, c->alloc);
        if (res.IsOk()) {
            BufferTextureCopy copy{};
            copy.buffer = stageBuf;
            copy.bufferOffset = 0u;
            copy.bytesPerRow = static_cast<uint32_t>(pitch);
            copy.rowsPerImage = h;
            copy.texture = tex;
            copy.extent = {w, h, 1u};
            res = enc.CopyBufferToTexture(copy);
        }
        if (res.IsOk()) {
            auto cb = enc.Finish();
            if (cb.IsErr()) {
                res = cb.GetError();
            } else {
                auto sub = dev.Submit(cb.Value());
                if (sub.IsErr()) res = sub.GetError();
                else res = dev.WaitIdle();
            }
        }
    }
    (void)dev.DestroyBuffer(stageBuf);
    (void)dev.WaitIdle();
    dev.CollectGarbage();
    return res;
}

Result<void> D3D12ReadbackTextureRGBA8(void* userCtx, TextureHandle tex, uint32_t w, uint32_t h,
                                       Span<uint8_t> outRgba) noexcept {
    auto* c = static_cast<D3D12BackendCtx*>(userCtx);
    if (c == nullptr || c->device == nullptr || w == 0u || h == 0u) {
        return Error{ErrorCode::InvalidArgument, StringView("Parity.D3D12"), StringView("invalid readback args"), 0u};
    }
    const uint64_t expected = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4u;
    if (outRgba.Size() != static_cast<size_t>(expected)) {
        return Error{ErrorCode::InvalidArgument, StringView("Parity.D3D12"), StringView("readback size mismatch"), 0u};
    }
    return c->device->Readback(tex, outRgba);
}

HWND CreateHiddenParityWindow() noexcept {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kParityWindowClass;
    RegisterClassW(&wc);
    RECT rect{0, 0, 256, 256};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    return CreateWindowExW(0, kParityWindowClass, L"NovaParityD3D12", WS_OVERLAPPEDWINDOW, 0, 0, rect.right - rect.left,
                           rect.bottom - rect.top, nullptr, nullptr, wc.hInstance, nullptr);
}

void DestroyHiddenParityWindow(HWND hwnd) noexcept {
    if (hwnd != nullptr) {
        DestroyWindow(hwnd);
    }
    UnregisterClassW(kParityWindowClass, GetModuleHandleW(nullptr));
}

bool WriteBinaryFile(const char* path, const uint8_t* data, size_t size) noexcept {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") != 0 || f == nullptr) return false;
    const size_t written = (size > 0u) ? fwrite(data, 1u, size, f) : 0u;
    const bool flushOk = (ferror(f) == 0);
    const bool closeOk = (fclose(f) == 0);
    return flushOk && closeOk && written == size;
}

void WriteJsonEscaped(FILE* f, const char* s) noexcept {
    fputc('"', f);
    for (const char* p = s; p && *p; ++p) {
        const unsigned char ch = static_cast<unsigned char>(*p);
        switch (ch) {
            case '"': fputs("\\\"", f); break;
            case '\\': fputs("\\\\", f); break;
            case '\b': fputs("\\b", f); break;
            case '\f': fputs("\\f", f); break;
            case '\n': fputs("\\n", f); break;
            case '\r': fputs("\\r", f); break;
            case '\t': fputs("\\t", f); break;
            default:
                if (ch < 0x20u) {
                    fprintf(f, "\\u%04x", static_cast<unsigned int>(ch));
                } else {
                    fputc(static_cast<int>(ch), f);
                }
                break;
        }
    }
    fputc('"', f);
}

bool FormatPathChecked(char* dst, size_t dstCap, const char* dir, const char* leaf) noexcept {
    const int n = snprintf(dst, dstCap, "%s\\%s", dir, leaf);
    return n > 0 && static_cast<size_t>(n) < dstCap;
}

ParityBackendOps MakeD3D12Ops(D3D12BackendCtx& ctx) noexcept {
    ParityBackendOps ops{};
    ops.device = ctx.device;
    ops.userCtx = &ctx;
    ops.isWebGL2 = false;
    ops.meshVsSource = StringView(reinterpret_cast<const char*>(shaders::kMeshVsDxil), shaders::kMeshVsDxilSize);
    ops.meshFsSource = StringView(reinterpret_cast<const char*>(shaders::kMeshFsDxil), shaders::kMeshFsDxilSize);
    ops.matVsSource = StringView(reinterpret_cast<const char*>(shaders::kMatVsDxil), shaders::kMatVsDxilSize);
    ops.matFsSource = StringView(reinterpret_cast<const char*>(shaders::kMatFsDxil), shaders::kMatFsDxilSize);
    ops.uploadTextureRGBA8 = &D3D12UploadTextureRGBA8;
    ops.readbackTextureRGBA8 = &D3D12ReadbackTextureRGBA8;
    ops.nowMs = &D3D12NowMs;
    ops.checkBackendErrors = &D3D12CheckBackendErrors;
    return ops;
}

} // namespace

int main(int argc, char** argv) {
    const char* outDir = nullptr;
    bool requireValidation = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--out-dir") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Missing value for --out-dir\n");
                return 2;
            }
            outDir = argv[++i];
        } else if (strcmp(argv[i], "--require-validation") == 0) {
            requireValidation = true;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return 2;
        }
    }
    if (outDir == nullptr || outDir[0] == '\0') {
        fprintf(stderr, "Usage: nova_gpu_pixel_parity_d3d12 --out-dir <dir> [--require-validation]\n");
        return 2;
    }

    LARGE_INTEGER freq{};
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) {
        fprintf(stderr, "FAIL QueryPerformanceFrequency\n");
        return 1;
    }
    const double qpcFreqMs = static_cast<double>(freq.QuadPart) / 1000.0;

    HWND hwnd = CreateHiddenParityWindow();
    if (!hwnd) {
        fprintf(stderr, "FAIL CreateHiddenParityWindow\n");
        UnregisterClassW(kParityWindowClass, GetModuleHandleW(nullptr));
        return 1;
    }

    HeapAllocator heap{};
    const AllocatorContext alloc = heap.Context();
    Array<ParitySceneCapture> captures(alloc);
    if (!captures.Reserve(16u)) {
        DestroyHiddenParityWindow(hwnd);
        return 1;
    }

    D3D12Diagnostics diag1{};
    D3D12Diagnostics diag2{};
    bool validationActive1 = false;
    bool validationActive2 = false;
    bool primaryOk = false;
    bool recoveryOk = false;
    bool deviceLost1 = false;
    bool deviceLost2 = false;
    size_t rhiLive1 = 0u;
    size_t rhiLive2 = 0u;
    size_t rhiPending1 = 0u;
    size_t rhiPending2 = 0u;

    // ---- Phase 1: Primary D3D12 hardware device (10 captures: 6 normal + V14 half + 3 negative) ----
    {
        D3D12Surface surface(hwnd);
        D3D12Device device(alloc);
        Result<void> openRes = device.Open(surface, diag1, true);
        if (openRes.IsOk()) {
            validationActive1 = diag1.validation;
            if (requireValidation && !validationActive1) {
                fprintf(stderr, "FAIL D3D12 validation requested but diag1.validation=false\n");
                DestroyHiddenParityWindow(hwnd);
                return 1;
            }
        } else if (!requireValidation) {
            openRes = device.Open(surface, diag1, false);
        }
        if (openRes.IsErr()) {
            fprintf(stderr, "FAIL D3D12Device::Open(phase1) err=%.*s hr=0x%08x\n",
                    static_cast<int>(openRes.GetError().message.Size()), openRes.GetError().message.Data(),
                    openRes.GetError().position);
            DestroyHiddenParityWindow(hwnd);
            return 1;
        }
        D3D12BackendCtx bctx{&device, &diag1, alloc, qpcFreqMs};
        ParityGpuContext gpu(alloc, MakeD3D12Ops(bctx));
        if (gpu.Initialize() && D3D12CheckBackendErrors(&bctx) == 0u) {
            primaryOk = RunPrimaryParityScenes(gpu, alloc, captures);
        }
        gpu.Destroy();
        (void)device.WaitIdle();
        device.CollectGarbage();
        device.Poll();
        deviceLost1 = device.IsLost();
        rhiLive1 = CountDeviceBaseLiveResources(device);
        rhiPending1 = CountDeviceBasePendingDeferred(device);
    }

    // ---- Phase 2: Full D3D12 device destroy & recreate (Recovery dimension: 2 captures) ----
    if (primaryOk) {
        D3D12Surface surface(hwnd);
        D3D12Device device(alloc);
        Result<void> openRes = device.Open(surface, diag2, validationActive1);
        if (openRes.IsOk()) {
            validationActive2 = diag2.validation;
            D3D12BackendCtx bctx{&device, &diag2, alloc, qpcFreqMs};
            ParityGpuContext gpu(alloc, MakeD3D12Ops(bctx));
            if (gpu.Initialize() && D3D12CheckBackendErrors(&bctx) == 0u) {
                recoveryOk = RunRecoveryParityScenes(gpu, alloc, captures);
            }
            gpu.Destroy();
            (void)device.WaitIdle();
            device.CollectGarbage();
            device.Poll();
            deviceLost2 = device.IsLost();
            rhiLive2 = CountDeviceBaseLiveResources(device);
            rhiPending2 = CountDeviceBasePendingDeferred(device);
        } else {
            fprintf(stderr, "FAIL D3D12Device::Open(phase2 recovery) err=%.*s\n",
                    static_cast<int>(openRes.GetError().message.Size()), openRes.GetError().message.Data());
        }
    }

    DestroyHiddenParityWindow(hwnd);

    // Dump raw RGBA8 readbacks + CPU refs + manifest JSON
    char pathBuf[1024]{};
    if (!FormatPathChecked(pathBuf, sizeof(pathBuf), outDir, "manifest.json")) {
        fprintf(stderr, "FAIL manifest path too long\n");
        captures.Reset();
        return 1;
    }
    FILE* mf = nullptr;
    if (fopen_s(&mf, pathBuf, "wb") != 0 || mf == nullptr) {
        fprintf(stderr, "FAIL open manifest %s\n", pathBuf);
        captures.Reset();
        return 1;
    }

    const uint32_t totalErrors = diag1.errors + diag2.errors;
    const uint32_t totalWarnings = diag1.warnings + diag2.warnings;
    const uint32_t totalLeaks = diag1.allocations + diag2.allocations;
    const uint32_t totalLiveLeaks = diag1.liveLeaks + diag2.liveLeaks;
    const bool validationAllActive = validationActive1 && validationActive2 && diag1.validation && diag2.validation;
    const bool liveAuditAllComplete = diag1.liveAuditComplete && diag2.liveAuditComplete;
    const size_t rhiLiveTotal = rhiLive1 + rhiLive2;
    const size_t rhiPendingTotal = rhiPending1 + rhiPending2;

    fprintf(mf, "{\n");
    fprintf(mf, "  \"backend\": \"d3d12\",\n");
    fprintf(mf, "  \"adapter\": "); WriteJsonEscaped(mf, diag1.adapter); fprintf(mf, ",\n");
    fprintf(mf, "  \"vendorId\": %u,\n", diag1.vendorId);
    fprintf(mf, "  \"deviceId\": %u,\n", diag1.deviceId);
    fprintf(mf, "  \"bindingTier\": %u,\n", diag1.bindingTier);
    fprintf(mf, "  \"validationActive\": %s,\n", validationAllActive ? "true" : "false");
    fprintf(mf, "  \"d3d12Errors\": %u,\n", totalErrors);
    fprintf(mf, "  \"d3d12Warnings\": %u,\n", totalWarnings);
    fprintf(mf, "  \"d3d12LiveAllocationsAfterDestroy\": %u,\n", totalLeaks);
    fprintf(mf, "  \"d3d12LiveLeaks\": %u,\n", totalLiveLeaks);
    fprintf(mf, "  \"d3d12LiveAuditComplete\": %s,\n", liveAuditAllComplete ? "true" : "false");
    fprintf(mf, "  \"d3d12RemovedReasonPhase1\": %ld,\n", diag1.removedReason);
    fprintf(mf, "  \"d3d12RemovedReasonPhase2\": %ld,\n", diag2.removedReason);
    fprintf(mf, "  \"deviceLostPhase1\": %s,\n", deviceLost1 ? "true" : "false");
    fprintf(mf, "  \"deviceLostPhase2\": %s,\n", deviceLost2 ? "true" : "false");
    fprintf(mf, "  \"rhiLiveResourcesAfterDestroy\": %zu,\n", rhiLiveTotal);
    fprintf(mf, "  \"rhiPendingDeferredAfterDestroy\": %zu,\n", rhiPendingTotal);
    fprintf(mf, "  \"primaryOk\": %s,\n", primaryOk ? "true" : "false");
    fprintf(mf, "  \"recoveryOk\": %s,\n", recoveryOk ? "true" : "false");
    fprintf(mf, "  \"scenes\": [\n");

    bool ioOk = true;
    bool allScenesGpuOk = true;
    for (size_t i = 0u; i < captures.Size(); ++i) {
        const ParitySceneCapture& c = captures[i];
        allScenesGpuOk = allScenesGpuOk && c.gpuOk;
        char gpuFile[128]{};
        char refFile[128]{};
        const int gn = snprintf(gpuFile, sizeof(gpuFile), "%s_d3d12.rgba", c.name);
        const int rn = snprintf(refFile, sizeof(refFile), "%s_ref.rgba", c.name);
        ioOk = ioOk && gn > 0 && static_cast<size_t>(gn) < sizeof(gpuFile) &&
               rn > 0 && static_cast<size_t>(rn) < sizeof(refFile);
        ioOk = ioOk && FormatPathChecked(pathBuf, sizeof(pathBuf), outDir, gpuFile) &&
               WriteBinaryFile(pathBuf, c.gpuRgba.Data(), c.gpuRgba.Size());
        ioOk = ioOk && FormatPathChecked(pathBuf, sizeof(pathBuf), outDir, refFile) &&
               WriteBinaryFile(pathBuf, c.refRgba.Data(), c.refRgba.Size());

        fprintf(mf, "    {\n");
        fprintf(mf, "      \"name\": "); WriteJsonEscaped(mf, c.name); fprintf(mf, ",\n");
        fprintf(mf, "      \"category\": "); WriteJsonEscaped(mf, c.category); fprintf(mf, ",\n");
        fprintf(mf, "      \"refSceneName\": "); WriteJsonEscaped(mf, c.refSceneName); fprintf(mf, ",\n");
        fprintf(mf, "      \"width\": %u,\n", c.width);
        fprintf(mf, "      \"height\": %u,\n", c.height);
        fprintf(mf, "      \"gpuFile\": "); WriteJsonEscaped(mf, gpuFile); fprintf(mf, ",\n");
        fprintf(mf, "      \"refFile\": "); WriteJsonEscaped(mf, refFile); fprintf(mf, ",\n");
        fprintf(mf, "      \"renderMs\": %.4f,\n", c.renderMs);
        fprintf(mf, "      \"readbackMs\": %.4f,\n", c.readbackMs);
        fprintf(mf, "      \"gpuHash\": \"0x%016llx\",\n", static_cast<unsigned long long>(c.gpuHash));
        fprintf(mf, "      \"refHash\": \"0x%016llx\",\n", static_cast<unsigned long long>(c.refHash));
        fprintf(mf, "      \"contractChecksOk\": %s,\n", c.contractChecksOk ? "true" : "false");
        fprintf(mf, "      \"gpuOk\": %s,\n", c.gpuOk ? "true" : "false");
        fprintf(mf, "      \"details\": "); WriteJsonEscaped(mf, c.details); fprintf(mf, "\n");
        fprintf(mf, "    }%s\n", (i + 1u < captures.Size()) ? "," : "");
    }
    fprintf(mf, "  ]\n");
    fprintf(mf, "}\n");
    if (ferror(mf) != 0) ioOk = false;
    if (fclose(mf) != 0) ioOk = false;

    captures.Reset();
    const uint64_t hostLeaks = heap.ActiveCount();
    const uint64_t hostActiveBytes = heap.ActiveBytes();
    const uint64_t invalidDeallocs = heap.InvalidDeallocationCount();
    const uint64_t crossContextDeallocs = heap.CrossContextDeallocationCount();
    printf("D3D12_PARITY adapter=\"%s\" validation=%d liveAudit=%d errors=%u warnings=%u gpuAllocs=%u liveLeaks=%u "
           "rhiLive=%zu rhiPending=%zu hostLeaks=%llu hostBytes=%llu invalidFree=%llu crossFree=%llu primary=%d recovery=%d io=%d\n",
           diag1.adapter, validationAllActive ? 1 : 0, liveAuditAllComplete ? 1 : 0, totalErrors, totalWarnings,
           totalLeaks, totalLiveLeaks, rhiLiveTotal, rhiPendingTotal,
           static_cast<unsigned long long>(hostLeaks), static_cast<unsigned long long>(hostActiveBytes),
           static_cast<unsigned long long>(invalidDeallocs), static_cast<unsigned long long>(crossContextDeallocs),
           primaryOk ? 1 : 0, recoveryOk ? 1 : 0, ioOk ? 1 : 0);

    const bool allGood = primaryOk && recoveryOk && allScenesGpuOk && ioOk && totalErrors == 0u &&
                         totalWarnings == 0u && totalLeaks == 0u && totalLiveLeaks == 0u &&
                         diag1.removedReason == 0 && diag2.removedReason == 0 && !deviceLost1 && !deviceLost2 &&
                         rhiLiveTotal == 0u && rhiPendingTotal == 0u && hostLeaks == 0u && hostActiveBytes == 0u &&
                         invalidDeallocs == 0u && crossContextDeallocs == 0u &&
                         (!requireValidation || (validationAllActive && liveAuditAllComplete));
    return allGood ? 0 : 1;
}

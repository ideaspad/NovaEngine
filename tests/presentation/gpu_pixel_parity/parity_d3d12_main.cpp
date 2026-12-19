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
    AllocatorContext alloc{};
    double qpcFreqMs = 1.0;
};

double D3D12NowMs(void* userCtx) noexcept {
    const auto* c = static_cast<const D3D12BackendCtx*>(userCtx);
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) / c->qpcFreqMs;
}

Result<void> D3D12UploadTextureRGBA8(void* userCtx, TextureHandle tex, uint32_t w, uint32_t h,
                                     Span<const uint8_t> rgba) noexcept {
    auto* c = static_cast<D3D12BackendCtx*>(userCtx);
    D3D12Device& dev = *c->device;
    const uint64_t rowBytes = static_cast<uint64_t>(w) * 4u;
    const uint64_t pitch = (rowBytes + 255u) & ~UINT64_C(255);
    const uint64_t totalBytes = pitch * h;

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
        return Error{ErrorCode::OutOfMemory, StringView("Parity.D3D12"), StringView("staging alloc failed"), 0u};
    }
    for (size_t i = 0u; i < static_cast<size_t>(totalBytes); ++i) (void)padded.TryPushBack(0u);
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
    return res;
}

Result<void> D3D12ReadbackTextureRGBA8(void* userCtx, TextureHandle tex, uint32_t, uint32_t,
                                       Span<uint8_t> outRgba) noexcept {
    auto* c = static_cast<D3D12BackendCtx*>(userCtx);
    return c->device->Readback(tex, outRgba);
}

HWND CreateHiddenParityWindow() noexcept {
    const wchar_t* cls = L"NovaGpuPixelParityHiddenWnd";
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = cls;
    RegisterClassW(&wc);
    RECT rect{0, 0, 256, 256};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    return CreateWindowExW(0, cls, L"NovaParityD3D12", WS_OVERLAPPEDWINDOW, 0, 0, rect.right - rect.left,
                           rect.bottom - rect.top, nullptr, nullptr, wc.hInstance, nullptr);
}

bool WriteBinaryFile(const char* path, const uint8_t* data, size_t size) noexcept {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") != 0 || f == nullptr) return false;
    const size_t written = fwrite(data, 1u, size, f);
    fclose(f);
    return written == size;
}

void WriteJsonEscaped(FILE* f, const char* s) noexcept {
    fputc('"', f);
    for (const char* p = s; p && *p; ++p) {
        if (*p == '"' || *p == '\\') fputc('\\', f);
        fputc(*p, f);
    }
    fputc('"', f);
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
    return ops;
}

} // namespace

int main(int argc, char** argv) {
    const char* outDir = nullptr;
    bool requireValidation = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--out-dir") == 0 && i + 1 < argc) {
            outDir = argv[++i];
        } else if (strcmp(argv[i], "--require-validation") == 0) {
            requireValidation = true;
        }
    }
    if (outDir == nullptr || outDir[0] == '\0') {
        fprintf(stderr, "Usage: nova_gpu_pixel_parity_d3d12 --out-dir <dir> [--require-validation]\n");
        return 2;
    }

    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    const double qpcFreqMs = static_cast<double>(freq.QuadPart) / 1000.0;

    HWND hwnd = CreateHiddenParityWindow();
    if (!hwnd) {
        fprintf(stderr, "FAIL CreateHiddenParityWindow\n");
        return 1;
    }

    HeapAllocator heap{};
    const AllocatorContext alloc = heap.Context();
    Array<ParitySceneCapture> captures(alloc);
    if (!captures.Reserve(16u)) {
        DestroyWindow(hwnd);
        return 1;
    }

    D3D12Diagnostics diag1{};
    D3D12Diagnostics diag2{};
    bool validationActive1 = false;
    bool validationActive2 = false;
    bool primaryOk = false;
    bool recoveryOk = false;

    // ---- Phase 1: Primary D3D12 hardware device (10 captures: 6 normal + V14 half + 3 negative) ----
    {
        D3D12Surface surface(hwnd);
        D3D12Device device(alloc);
        Result<void> openRes = device.Open(surface, diag1, true);
        if (openRes.IsOk()) {
            validationActive1 = true;
        } else if (!requireValidation) {
            openRes = device.Open(surface, diag1, false);
        }
        if (openRes.IsErr()) {
            fprintf(stderr, "FAIL D3D12Device::Open(phase1) err=%.*s hr=0x%08x\n",
                    static_cast<int>(openRes.GetError().message.Size()), openRes.GetError().message.Data(),
                    openRes.GetError().position);
            DestroyWindow(hwnd);
            return 1;
        }
        D3D12BackendCtx bctx{&device, alloc, qpcFreqMs};
        ParityGpuContext gpu(alloc, MakeD3D12Ops(bctx));
        if (gpu.Initialize()) {
            primaryOk = RunPrimaryParityScenes(gpu, alloc, captures);
        }
        gpu.Destroy();
    }

    // ---- Phase 2: Full D3D12 device destroy & recreate (Recovery dimension: 2 captures) ----
    if (primaryOk) {
        D3D12Surface surface(hwnd);
        D3D12Device device(alloc);
        Result<void> openRes = device.Open(surface, diag2, validationActive1);
        if (openRes.IsOk()) {
            validationActive2 = validationActive1;
            D3D12BackendCtx bctx{&device, alloc, qpcFreqMs};
            ParityGpuContext gpu(alloc, MakeD3D12Ops(bctx));
            if (gpu.Initialize()) {
                recoveryOk = RunRecoveryParityScenes(gpu, alloc, captures);
            }
            gpu.Destroy();
        } else {
            fprintf(stderr, "FAIL D3D12Device::Open(phase2 recovery) err=%.*s\n",
                    static_cast<int>(openRes.GetError().message.Size()), openRes.GetError().message.Data());
        }
    }

    DestroyWindow(hwnd);

    // Dump raw RGBA8 readbacks + CPU refs + manifest JSON
    char pathBuf[512]{};
    snprintf(pathBuf, sizeof(pathBuf), "%s\\manifest.json", outDir);
    FILE* mf = nullptr;
    if (fopen_s(&mf, pathBuf, "wb") != 0 || mf == nullptr) {
        fprintf(stderr, "FAIL open manifest %s\n", pathBuf);
        return 1;
    }

    const uint32_t totalErrors = diag1.errors + diag2.errors;
    const uint32_t totalWarnings = diag1.warnings + diag2.warnings;
    const uint32_t totalLeaks = diag1.allocations + diag2.allocations;

    fprintf(mf, "{\n");
    fprintf(mf, "  \"backend\": \"d3d12\",\n");
    fprintf(mf, "  \"adapter\": "); WriteJsonEscaped(mf, diag1.adapter); fprintf(mf, ",\n");
    fprintf(mf, "  \"vendorId\": %u,\n", diag1.vendorId);
    fprintf(mf, "  \"deviceId\": %u,\n", diag1.deviceId);
    fprintf(mf, "  \"bindingTier\": %u,\n", diag1.bindingTier);
    fprintf(mf, "  \"validationActive\": %s,\n", (validationActive1 && validationActive2) ? "true" : "false");
    fprintf(mf, "  \"d3d12Errors\": %u,\n", totalErrors);
    fprintf(mf, "  \"d3d12Warnings\": %u,\n", totalWarnings);
    fprintf(mf, "  \"d3d12LiveAllocationsAfterDestroy\": %u,\n", totalLeaks);
    fprintf(mf, "  \"primaryOk\": %s,\n", primaryOk ? "true" : "false");
    fprintf(mf, "  \"recoveryOk\": %s,\n", recoveryOk ? "true" : "false");
    fprintf(mf, "  \"scenes\": [\n");

    bool ioOk = true;
    for (size_t i = 0u; i < captures.Size(); ++i) {
        const ParitySceneCapture& c = captures[i];
        char gpuFile[128]{};
        char refFile[128]{};
        snprintf(gpuFile, sizeof(gpuFile), "%s_d3d12.rgba", c.name);
        snprintf(refFile, sizeof(refFile), "%s_ref.rgba", c.name);
        snprintf(pathBuf, sizeof(pathBuf), "%s\\%s", outDir, gpuFile);
        ioOk = ioOk && WriteBinaryFile(pathBuf, c.gpuRgba.Data(), c.gpuRgba.Size());
        snprintf(pathBuf, sizeof(pathBuf), "%s\\%s", outDir, refFile);
        ioOk = ioOk && WriteBinaryFile(pathBuf, c.refRgba.Data(), c.refRgba.Size());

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
    fclose(mf);

    captures.Reset();
    const size_t hostLeaks = heap.ActiveCount();
    printf("D3D12_PARITY adapter=\"%s\" validation=%d errors=%u warnings=%u gpuLeaks=%u hostLeaks=%zu primary=%d recovery=%d io=%d\n",
           diag1.adapter, (validationActive1 && validationActive2) ? 1 : 0, totalErrors, totalWarnings, totalLeaks,
           hostLeaks, primaryOk ? 1 : 0, recoveryOk ? 1 : 0, ioOk ? 1 : 0);

    const bool allGood = primaryOk && recoveryOk && ioOk && totalErrors == 0u && totalWarnings == 0u &&
                         totalLeaks == 0u && hostLeaks == 0u && (!requireValidation || (validationActive1 && validationActive2));
    return allGood ? 0 : 1;
}

#pragma once

#include "d3d12_device.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace nova::spine_pixel_probe {

struct Probe {
    rhi::D3D12Device* active;
    rhi::D3D12Device* replacement;
    const char* shaders;
    const char* buildId;
    Unique<rhi::D3D12Device>* old;
    rhi::D3D12Surface* surface;
    rhi::D3D12Diagnostics* diagnostics;
    static constexpr uint32_t kWidth = 640u;
    static constexpr uint32_t kHeight = 384u;

    static bool Load(const char* root, const char* name, Array<uint8_t>& target) noexcept {
        char path[1024]{};
        const int n = std::snprintf(path, sizeof(path), "%s/%s", root, name);
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(path))
            return false;
        FILE* file = nullptr;
        if (fopen_s(&file, path, "rb") != 0 || !file)
            return false;
        const long size = std::fseek(file, 0, SEEK_END) == 0 ? std::ftell(file) : -1L;
        std::rewind(file);
        bool ok = size > 0 && size <= 256 * 1024 * 1024 && target.Reserve(static_cast<size_t>(size));
        for (long i = 0; i < size && ok; ++i)
            ok = target.TryPushBack(0u);
        if (ok)
            ok = std::fread(target.Data(), 1u, target.Size(), file) == target.Size();
        std::fclose(file);
        return ok;
    }

    // Count the fixture's two opaque-area footprints relative to the empty app.
    // The hand and body are 20x20 regions at (20, 10) and (0, 0). The wing overlaps the body.
    struct Region {
        uint32_t left = kWidth, top = kHeight, right = 0u, bottom = 0u, count = 0u;
        void Include(uint32_t x, uint32_t y) noexcept {
            left = x < left ? x : left;
            right = x > right ? x : right;
            top = y < top ? y : top;
            bottom = y > bottom ? y : bottom;
            ++count;
        }
        bool Hero() const noexcept {
            return count == 800u && right - left == 39u && bottom - top == 29u;
        }
    };

    bool Capture(runtime2d::Runtime2DApp& app, const char* tag, bool world, bool preview,
                 bool nextPage = false) const noexcept {
        static uint8_t empty[kWidth * kHeight * 4u]{};
        static uint8_t firstPage[40u * 30u * 4u]{};
        static uint8_t pixels[sizeof(empty)]{};
        if (active->WaitIdle().IsErr() || active->Readback(app.ColorTexture(), {pixels, sizeof(pixels)}).IsErr())
            return false;
        FILE* file = nullptr;
        if (fopen_s(&file, tag, "wb") != 0 || !file)
            return false;
        const size_t n = std::fwrite(pixels, 1u, sizeof(pixels), file);
        if (std::fclose(file) != 0 || n != sizeof(pixels))
            return false;
        if (!world) {
            ::memcpy(empty, pixels, sizeof(empty));
            return true;
        }
        Region scene{}, slot{};
        for (uint32_t i = 0u; i < kWidth * kHeight; ++i) {
            const uint32_t offset = i * 4u;
            if (::memcmp(empty + offset, pixels + offset, 3u) == 0)
                continue;
            const uint32_t x = i % kWidth, y = i / kWidth;
            if (x >= 280u) // exclude the independent built-in marker around (320, 192)
                continue;
            (x < 160u ? slot : scene).Include(x, y);
        }
        std::printf("%s world=%u [%u,%u..%u,%u] slot=%u [%u,%u..%u,%u]\n", tag, scene.count, scene.left,
                    scene.top, scene.right, scene.bottom, slot.count, slot.left, slot.top, slot.right, slot.bottom);
        if (!scene.Hero() || scene.left != 190u || scene.top != 44u || (!preview && slot.count != 0u))
            return false;
        if (!preview)
            return true;
        if (!slot.Hero() || slot.left != 16u || slot.top != 16u)
            return false;
        // A translated UI copy must have the same shape and colors, including the clipped dark tint.
        uint32_t changed = 0u;
        for (uint32_t y = 0u; y < 30u; ++y) {
            for (uint32_t x = 0u; x < 40u; ++x) {
                const size_t a = ((scene.top + y) * kWidth + scene.left + x) * 4u;
                const size_t b = ((slot.top + y) * kWidth + slot.left + x) * 4u;
                if (::memcmp(pixels + a, pixels + b, 4u) != 0)
                    return false;
                auto* prior = firstPage + (40u * y + x) * 4u;
                if (!nextPage)
                    ::memcpy(prior, pixels + a, 4u);
                else if (::memcmp(prior, pixels + a, 4u) != 0)
                    ++changed;
            }
        }
        if (nextPage) {
            std::printf("sequence changed=%u\n", changed);
            return changed == 400u;
        }
        return true;
    }
};

template <typename Run>
bool Hardware(AllocatorContext alloc, const char* shaderDirectory, const char* buildId, Run run) noexcept {
    HWND windows[2]{};
    for (auto& window : windows) {
        window = CreateWindowExW(0, L"STATIC", L"Nova Spine", WS_POPUP, 0, 0, 640, 384, nullptr, nullptr,
                                 GetModuleHandleW(nullptr), nullptr);
        if (!window) {
            if (windows[0]) DestroyWindow(windows[0]);
            return false;
        }
    }
    bool ok = false;
    rhi::D3D12Diagnostics checks[2]{};
    {
        rhi::D3D12Surface surface(windows[0]), nextSurface(windows[1]);
        auto first = MakeUnique<rhi::D3D12Device>(alloc, alloc);
        rhi::D3D12Device second(alloc);
        Probe probe{first.Get(), &second, shaderDirectory, buildId, &first, &nextSurface, &checks[1]};
        ok = first && first->Open(surface, checks[0], true).IsOk() && run(alloc, probe);
    }
    for (const auto& diag : checks) {
        std::printf("adapter=%s vendor=%x device=%x validation=%u errors=%u warnings=%u leaks=%u\n", diag.adapter,
                    diag.vendorId, diag.deviceId, diag.validation ? 1u : 0u, diag.errors, diag.warnings, diag.liveLeaks);
        ok = ok && diag.validation && !diag.errors && !diag.warnings && !diag.liveLeaks;
    }
    for (HWND window : windows)
        DestroyWindow(window);
    return ok;
}
} // namespace nova::spine_pixel_probe

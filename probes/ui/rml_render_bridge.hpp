#pragma once

#include "nova_ui_probe.h"

#include <stddef.h>
#include <stdint.h>

namespace nova::ui_probe {

// Nova 20-byte vertex format matching docs/ui.md §2.1 & docs/roadmap.md §1.1.
struct NovaVertex2D {
    float x;
    float y;
    float u;
    float v;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
};

static_assert(sizeof(NovaVertex2D) == 20 && alignof(NovaVertex2D) == 4,
              "NovaVertex2D must be 20 bytes with 4-byte alignment");
static_assert(offsetof(NovaVertex2D, x) == 0 && offsetof(NovaVertex2D, y) == 4 &&
                  offsetof(NovaVertex2D, u) == 8 && offsetof(NovaVertex2D, v) == 12 &&
                  offsetof(NovaVertex2D, r) == 16 && offsetof(NovaVertex2D, g) == 17 &&
                  offsetof(NovaVertex2D, b) == 18 && offsetof(NovaVertex2D, a) == 19,
              "NovaVertex2D field offsets must match packed 20-byte contract");

// Opaque render bridge recording compiled geometry, draw commands, scissor regions,
// and enforcing generational texture & geometry handles (RML-03).
// Public header strictly excludes STL and vendor RmlUi headers/types.
class NovaRmlRenderBridge final {
public:
    static constexpr uint32_t kMaxGeometries = 256u;
    static constexpr uint32_t kMaxTextures = 64u;
    static constexpr uint32_t kMaxDrawCommands = 512u;
    static constexpr uint32_t kSlotMask = 0xFFFu;
    static constexpr uint32_t kGenerationShift = 12u;
    static constexpr uint32_t kGenerationMask = 0xFFFFFu;
    static constexpr int32_t kMaxTextureDim = 4096;
    static constexpr uint64_t kMaxTextureBytes =
        static_cast<uint64_t>(kMaxTextureDim) * static_cast<uint64_t>(kMaxTextureDim) * 4ull;
    static constexpr size_t kMaxVerticesPerGeometry = 65536u;
    static constexpr size_t kMaxIndicesPerGeometry = 196608u;

    static_assert(kMaxGeometries > 0u && kMaxGeometries <= kSlotMask,
                  "geometry slot table must fit inside handle slot mask");
    static_assert(kMaxTextures > 0u && kMaxTextures <= kSlotMask,
                  "texture slot table must fit inside handle slot mask");
    static_assert(kMaxDrawCommands > 0u,
                  "draw command ring capacity must be positive");
    static_assert(kGenerationShift == 12u &&
                      ((kGenerationMask << kGenerationShift) | kSlotMask) == 0xFFFFFFFFu &&
                      ((kGenerationMask << kGenerationShift) & kSlotMask) == 0u,
                  "handle bitfield layout must partition 32 bits cleanly");
    static_assert(kMaxTextureDim > 0 && kMaxTextureBytes == 67108864ull,
                  "texture dimension cap must match 64 MiB RGBA8 bound");
    static_assert(kMaxVerticesPerGeometry > 0u && kMaxIndicesPerGeometry >= kMaxVerticesPerGeometry,
                  "geometry vertex/index limits must be bounded");

    NovaRmlRenderBridge() noexcept;
    ~NovaRmlRenderBridge() noexcept;

    NovaRmlRenderBridge(const NovaRmlRenderBridge&) = delete;
    NovaRmlRenderBridge& operator=(const NovaRmlRenderBridge&) = delete;
    NovaRmlRenderBridge(NovaRmlRenderBridge&&) = delete;
    NovaRmlRenderBridge& operator=(NovaRmlRenderBridge&&) = delete;

    [[nodiscard]] bool Initialize() noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsReady() const noexcept;

    [[nodiscard]] bool Attach() noexcept;
    void Detach() noexcept;

    void ResetAll() noexcept;
    void BeginFrame() noexcept;
    void GetStats(NovaUiRenderStats& outStats) const noexcept;
    [[nodiscard]] bool RunStaleTextureSelfTest(NovaUiStaleTextureResult& outResult) noexcept;

private:
    struct Impl;

    Impl* m_impl = nullptr;
    bool m_attached = false;
};

} // namespace nova::ui_probe

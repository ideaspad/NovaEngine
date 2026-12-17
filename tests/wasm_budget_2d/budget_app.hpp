#pragma once

// Zero-STL 2D release-grade WebGL2 application core for P0-5 WASM budget verification.
// Integrates: WebGL2 RHI + Graphics2D + Batcher2D + real RmlUi 6.1 Chinese HUD
// + Universal Fixed-Step Clock + VFX2D.

#include <stddef.h>
#include <stdint.h>

#include "device/device.hpp"
#include "device/handles.hpp"
#include "renderer_2d.hpp"
#include "memory/allocator.hpp"
#include "sequence/error.hpp"
#include "text/string_view.hpp"
#include "ui_dom.hpp"
#include "world_contract.hpp"

namespace nova::budget2d {

inline constexpr uint32_t kDefaultWidth = 640u;
inline constexpr uint32_t kDefaultHeight = 384u;
inline constexpr uint32_t kUiActionBoost = 1001u;
inline constexpr uint32_t kUiActionRestart = 1002u;

struct BudgetAppConfig {
    AllocatorContext allocator{};
    rhi::IDevice* device = nullptr;
    uint32_t width = kDefaultWidth;
    uint32_t height = kDefaultHeight;
    float dpr = 1.0f;
};

struct BudgetFrameInput {
    int32_t moveDir = 0;
    int32_t moveY = 0;
    bool actionPressed = false;
};

struct BudgetAppSnapshot {
    WorldState world{};
    ScriptRuntimeInfo script{};
    uint32_t restartCount = 0u;
    uint64_t simTick = 0u;
    uint32_t fixedStepEvents = 0u;
    float boostOffsetY = 0.0f;
    float pulseScale = 1.0f;
    uint32_t vfxAliveParticles = 0u;
    uint32_t vfxTrailPoints = 0u;
    uint64_t vfxFingerprint = 0u;
    uint32_t uiDrawCommands = 0u;
    uint32_t uiActiveTextures = 0u;
    uint64_t uiGlyphsRasterized = 0u;
    uint32_t uiRasterizerBackend = 0u;
    char titleUtf8[64]{};
    char scoreTextUtf8[64]{};
    char statusTextUtf8[96]{};
    ui::UiRectI hudBarRect{};
    ui::UiRectI hudTitleRect{};
    ui::UiRectI hudScoreRect{};
    ui::UiRectI hudStatusRect{};
    ui::UiRectI boostBtnRect{};
    ui::UiRectI restartBtnRect{};
    runtime2d::RenderFrameStats lastRenderStats{};
};

struct BudgetAppImpl;

class BudgetApp {
public:
    BudgetApp() noexcept = default;
    ~BudgetApp();
    BudgetApp(const BudgetApp&) = delete;
    BudgetApp& operator=(const BudgetApp&) = delete;

    [[nodiscard]] Result<void> Initialize(const BudgetAppConfig& config) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;

    [[nodiscard]] Result<void> LoadScriptPackageAndReset(const uint8_t* bytes, uint32_t len,
                                                         int32_t* outScriptRc) noexcept;
    [[nodiscard]] Result<void> Restart() noexcept;
    [[nodiscard]] Result<void> StepFixed(const BudgetFrameInput& input) noexcept;
    [[nodiscard]] Result<bool> ClickPointer(int32_t x, int32_t y, uint64_t seq) noexcept;
    [[nodiscard]] Result<void> Render() noexcept;
    [[nodiscard]] int32_t TriggerScriptPanicCheck() noexcept;

    [[nodiscard]] BudgetAppSnapshot Snapshot() const noexcept;
    [[nodiscard]] Result<void> CaptureDomSnapshot(ui::UiDomSnapshot& outSnapshot) const noexcept;
    [[nodiscard]] rhi::TextureHandle ColorTexture() const noexcept;

private:
    AllocatorContext m_allocator{};
    BudgetAppImpl* m_impl = nullptr;
};

} // namespace nova::budget2d

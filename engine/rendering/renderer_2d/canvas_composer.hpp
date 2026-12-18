#pragma once

#include <cstddef>
#include <cstdint>

#include "camera2d_system.hpp"
#include "core/render_target.hpp"
#include "core/viewport.hpp"
#include "device/device.hpp"
#include "draw_types.hpp"
#include "graphics2d.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "world/world.hpp"

namespace nova::render {

enum class CanvasKind : uint8_t {
    World = 0,
    Screen = 1,
    Offscreen = 2,
};

struct CanvasEntry2D {
    uint16_t id = 0;
    int32_t canvasOrder = 0;
    uint32_t creationOrder = 0;
    CanvasKind kind = CanvasKind::World;
    uint16_t viewportId = 1;
    uint32_t visibilityMask = 0xFFFFFFFFu;
    Mat3 projectionToScreen = Mat3::Identity();
    Mat3 screenToNdc = Mat3::Identity();
    Vec2 screenLogicalSize{1280.0f, 720.0f};
    Vec2 cameraPosition{};
    float cameraZoom = 1.0f;
    float cameraRotation = 0.0f;
    float interpolationAlpha = 1.0f;
    float nearZ = -1000.0f;
    float farZ = 1000.0f;
    Rect2 safeArea{};
    float effectiveDpr = 1.0f;
    bool cameraBound = false;
    bool active = true;
};

// Game-agnostic world-to-screen coordinate projection for any caller-drawn overlay anchor.
struct WorldAnchorProjection2D {
    EntityUUID targetEntity{};
    Vec2 worldAnchor{};
    Vec2 screenAnchor{};
    Vec2 designAnchor{};
    bool visible = false;
    bool insideViewport = false;
};

struct OffscreenCompositeSlot {
    uint16_t slotId = 0;
    bool occupied = false;
    bool rebuilding = false;
    RenderTarget target;
    rhi::TextureHandle colorTexture{};
    rhi::TextureViewHandle colorView{};
    rhi::Extent2D extent{0, 0};
    rhi::Format colorFormat = rhi::Format::RGBA8Unorm;
    float dpr = 1.0f;
    uint64_t generation = 0;
};

struct CompositeDrawPlan {
    uint16_t slotId = 0;
    rhi::TextureHandle sourceTexture{};
    rhi::TextureViewHandle sourceView{};
    uint64_t sourceGeneration = 0;
    rhi::Extent2D offscreenExtent{0, 0};
    rhi::Extent2D mainViewportExtent{0, 0};
    Rect2 dstRect{};
    Rect2 uvRect{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)};
    float offscreenDpr = 1.0f;
    float mainDpr = 1.0f;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    bool pixelExact = false;
};

// Manages WorldCanvas + ScreenCanvas + Offscreen composite slots (CAN-01..CAN-03).
class CanvasComposer {
public:
    static constexpr size_t kMaxCanvases = 32;
    static constexpr size_t kMaxOffscreenSlots = 16;

    CanvasComposer() noexcept = default;
    ~CanvasComposer() = default;
    CanvasComposer(const CanvasComposer&) = delete;
    CanvasComposer& operator=(const CanvasComposer&) = delete;

    // CAN-01: Canvas registration & duplicate rejection.
    [[nodiscard]] Result<void> RegisterCanvas(uint16_t canvasId, int32_t canvasOrder, CanvasKind kind,
                                              uint16_t viewportId = 1,
                                              uint32_t visibilityMask = 0xFFFFFFFFu) noexcept;
    [[nodiscard]] Result<void> RegisterWorldCanvas(uint16_t canvasId, uint16_t viewportId = 1,
                                                   int32_t canvasOrder = kWorldCanvasDefaultOrder) noexcept;
    [[nodiscard]] Result<void> RegisterScreenCanvas(uint16_t canvasId, uint16_t viewportId = 1,
                                                    int32_t canvasOrder = kScreenCanvasDefaultOrder) noexcept;
    [[nodiscard]] Result<void> UnregisterCanvas(uint16_t canvasId) noexcept;
    [[nodiscard]] const CanvasEntry2D* FindCanvas(uint16_t canvasId) const noexcept;
    [[nodiscard]] uint32_t CanvasCount() const noexcept;

    // Bind camera snapshot to WorldCanvas (follows Camera2D) or ScreenCanvas (fixed screen ortho).
    [[nodiscard]] Result<void> BindCameraSnapshot(
        uint16_t canvasId, const camera::Camera2DSnapshot& snapshot,
        camera::CameraSample sample = camera::CameraSample::InterpolatedVisual) noexcept;

    // Bind subframe-interpolated camera (alpha in [0, 1]) between previous & current fixed ticks.
    [[nodiscard]] Result<void> BindInterpolatedCamera(uint16_t canvasId, const camera::Camera2DState& prevFixed,
                                                      const camera::Camera2DState& currFixed,
                                                      const camera::ScreenLayout& layout,
                                                      float interpolationAlpha) noexcept;

    // Build GPU frame-level Camera2DUboData for a bound canvas (WorldCanvas uses camera/interpolated
    // ViewProj; ScreenCanvas uses fixed screen ortho independent of camera movement).
    [[nodiscard]] Result<void> BuildCanvasCameraUbo(uint16_t canvasId, bool flipV, Camera2DUboData& out) const noexcept;

    // Build GPU frame-level Camera2DUboData directly from two fixed-tick camera states and alpha in [0, 1].
    [[nodiscard]] static Result<void> BuildInterpolatedCameraUbo(const camera::Camera2DState& prevFixed,
                                                                 const camera::Camera2DState& currFixed,
                                                                 const camera::ScreenLayout& layout,
                                                                 float interpolationAlpha, bool flipV,
                                                                 Camera2DUboData& out) noexcept;

    // Project a point authored in canvas space into host logical screen coordinates.
    // Moving Camera2D changes ONLY WorldCanvas projections; ScreenCanvas stays fixed.
    [[nodiscard]] Result<Vec2> ProjectPoint(uint16_t canvasId, Vec2 canvasPoint) const noexcept;

    // Route subsequent Graphics2D calls onto the registered canvas.
    [[nodiscard]] Result<void> ActivateCanvas(Graphics2D& graphics, uint16_t canvasId) const noexcept;

    // Returns registered canvas IDs sorted by (canvasOrder, creationOrder).
    [[nodiscard]] Result<uint32_t> CollectOrderedCanvasIds(Span<uint16_t> outIds) const noexcept;

    // CAN-02: Generic world entity anchor projection through Camera2DSystem::WorldToScreen2D.
    // Destroyed / hidden entities are cleanly marked hidden (visible = false). Caller draws any marker.
    [[nodiscard]] static Result<void> ProjectEntityAnchor(const SceneWorld& world, EntityHandle target,
                                                          Vec2 worldOffset, bool entityVisible,
                                                          const camera::Camera2DSystem& cameraSystem,
                                                          const camera::SnapshotToken& token,
                                                          camera::CameraSample sample,
                                                          WorldAnchorProjection2D& out) noexcept;

    // CAN-03: Offscreen RenderTarget lifecycle, rebuild guard, and resolution/DPR-aware compositing.
    [[nodiscard]] Result<uint64_t> CreateOffscreenTarget(rhi::IDevice& device, uint16_t slotId,
                                                         rhi::Extent2D extent, float dpr = 1.0f,
                                                         rhi::Format colorFormat = rhi::Format::RGBA8Unorm,
                                                         bool hasDepth = false) noexcept;
    [[nodiscard]] Result<void> BeginRebuildOffscreenTarget(rhi::IDevice& device, uint16_t slotId) noexcept;
    [[nodiscard]] Result<uint64_t> CompleteRebuildOffscreenTarget(rhi::IDevice& device, uint16_t slotId,
                                                                  rhi::Extent2D newExtent, float newDpr = 1.0f,
                                                                  rhi::Format colorFormat = rhi::Format::RGBA8Unorm,
                                                                  bool hasDepth = false) noexcept;
    [[nodiscard]] Result<void> DestroyOffscreenTarget(rhi::IDevice& device, uint16_t slotId) noexcept;
    [[nodiscard]] const OffscreenCompositeSlot* FindOffscreenSlot(uint16_t slotId) const noexcept;

    // Validates live generation + non-rebuilding state + device handle liveness before building composite plan.
    [[nodiscard]] Result<void> BuildOffscreenCompositePlan(rhi::IDevice& device, uint16_t slotId,
                                                           rhi::TextureHandle expectedTexture,
                                                           uint64_t expectedGeneration,
                                                           rhi::Extent2D mainViewportExtent, float mainDpr,
                                                           CompositeDrawPlan& out) const noexcept;

    [[nodiscard]] Result<void> EmitOffscreenComposite(Graphics2D& graphics, uint16_t mainCanvasId,
                                                      const CompositeDrawPlan& plan, float zDepth = 0.0f,
                                                      uint32_t tintRGBA = 0xFFFFFFFFu,
                                                      const DrawSubmitOptions& options = DrawSubmitOptions{}) const noexcept;

private:
    struct CanvasSlot {
        bool occupied = false;
        CanvasEntry2D entry{};
    };

    [[nodiscard]] CanvasSlot* FindCanvasSlot(uint16_t canvasId) noexcept;
    [[nodiscard]] const CanvasSlot* FindCanvasSlot(uint16_t canvasId) const noexcept;
    [[nodiscard]] OffscreenCompositeSlot* FindOffscreenSlotMutable(uint16_t slotId) noexcept;

    FixedArray<CanvasSlot, kMaxCanvases> m_canvases{};
    FixedArray<OffscreenCompositeSlot, kMaxOffscreenSlots> m_offscreenSlots{};
    uint32_t m_nextCreationOrder = 1;
};

} // namespace nova::render

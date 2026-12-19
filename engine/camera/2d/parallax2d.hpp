#pragma once

#include <cstddef>
#include <cstdint>

#include "math/rect2.hpp"
#include "math/vec2.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::camera {

// Time domain tag for background parallax scrolling (camera-target.md §3).
enum class ParallaxClockDomain : uint8_t {
    Presentation = 0,
    FixedUpdate = 1,
    UiUnscaled = 2,
};

// Static description of one parallax/tiling background layer (camera-target.md §3).
// All coordinates and periods are in logical world/layer units; physical atlas
// page swapping (quality tiers) never alters spriteLogicalSize or tile period.
struct ParallaxLayerConfig {
    uint64_t spriteAssetId = 0;
    Vec2 anchor{};                       // Layer anchor relative to reference camera C0
    Vec2 parallaxFactor{1.0f, 1.0f};     // Per-axis k: 0 = viewport-locked, 1 = world-locked
    Vec2 velocity{};                     // Continuous scroll velocity in layer units / second
    Vec2 spriteLogicalSize{};            // Untrimmed logical sprite size (must be > 0, finite)
    Vec2 scale{1.0f, 1.0f};              // Non-zero finite scale; period uses |scale|
    bool repeatX = false;
    bool repeatY = false;
    bool followRotation = false;
    bool followZoom = false;
    bool followShake = false;
    bool pixelSnap = false;              // Snaps shared tile edges once to prevent 1px seams
    int32_t sortOrder = 0;
    ParallaxClockDomain clockDomain = ParallaxClockDomain::Presentation;
};

// Camera view parameters sampled for one viewport when evaluating a parallax layer.
// Multiple cameras evaluate independently against the same ParallaxLayerConfig.
struct ParallaxCameraView {
    Vec2 cameraCenter{};                 // Current camera center C
    Vec2 referenceCameraCenter{};        // Reference camera center C0
    Vec2 shakeOffset{};                  // Visual shake offset (applied at most once iff followShake)
    float rotation = 0.0f;               // Camera rotation in radians (applied iff followRotation)
    float zoom = 1.0f;                   // Camera zoom > 0 (applied iff followZoom)
    Vec2 logicalCanvasSize{};            // Visible canvas W x H (must be > 0, finite)
    float pixelsPerDesignUnit = 1.0f;    // scaleFactor * effectiveDpr for shared-edge pixel snap
    bool originTopLeft = false;          // false: [-W/2, W/2) centered; true: [0, W) top-left
};

// One emitted tile in layer-plane coordinates. Adjacent tiles share exact edges.
struct ParallaxTileInstance {
    int64_t tileIndexX = 0;
    int64_t tileIndexY = 0;
    Rect2 layerRect{};
    uint64_t spriteAssetId = 0;
    int32_t sortOrder = 0;
};

// Summary of one parallax evaluation, including exact coverage bounds and indices.
struct ParallaxCoverageResult {
    Vec2 effectiveAnchor{};
    Vec2 period{};
    Vec2 phase{};
    Rect2 layerViewBounds{};
    int64_t startIndexX = 0;
    int64_t endIndexX = 0;               // Half-open [startIndexX, endIndexX)
    int64_t startIndexY = 0;
    int64_t endIndexY = 0;               // Half-open [startIndexY, endIndexY)
    uint64_t totalTileCount = 0;
    uint32_t emittedTileCount = 0;
};

// Validates layer config (finite fields, positive untrimmed size, non-zero scale,
// positive finite period on both axes).
[[nodiscard]] Result<void> ValidateParallaxLayerConfig(const ParallaxLayerConfig& config) noexcept;

// Computes seamless negative-coordinate modulo phase u = A - floor(A / P) * P in [0, P).
[[nodiscard]] Result<double> ComputeSeamlessModuloPhase(double anchorCoord, double period) noexcept;

// Computes layer-plane AABB covering the viewport after inverse-applying optional
// camera rotation and zoom (never re-applying camera translation).
[[nodiscard]] Result<Rect2> ComputeParallaxViewBounds(const ParallaxCameraView& view,
                                                      bool followRotation,
                                                      bool followZoom) noexcept;

// Evaluates a parallax layer for one camera view and emits visible tiles into `outTiles`.
// - Rejects non-positive/non-finite periods, invalid view, or negative/non-finite elapsedSeconds.
// - Checks `countX * countY` overflow and `maxBatchCapacity` / `outTiles.Size()` BEFORE writing
//   any tile (atomic rejection on overflow or capacity exceeded).
// - Crossing negative/zero coordinates maintains seamless phase continuity without tile jumps.
[[nodiscard]] Result<ParallaxCoverageResult> EvaluateParallaxLayer(const ParallaxLayerConfig& config,
                                                                   const ParallaxCameraView& view,
                                                                   double elapsedSeconds,
                                                                   Span<ParallaxTileInstance> outTiles,
                                                                   uint32_t maxBatchCapacity) noexcept;

// Direct range-based evaluator for explicit layer-plane coverage bounds [min, max).
// Useful for unit verification against analytic intervals such as [0, 320).
[[nodiscard]] Result<ParallaxCoverageResult> EvaluateParallaxLayerInBounds(const ParallaxLayerConfig& config,
                                                                           Rect2 layerViewBounds,
                                                                           Vec2 effectiveAnchor,
                                                                           float pixelsPerDesignUnit,
                                                                           Span<ParallaxTileInstance> outTiles,
                                                                           uint32_t maxBatchCapacity) noexcept;

} // namespace nova::camera

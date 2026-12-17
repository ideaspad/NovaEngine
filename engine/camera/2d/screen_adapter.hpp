#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "math/rect2.hpp"
#include "math/vec2.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::camera {

// Viewport scaling policies (docs/camera.md §1.1).
enum class ScaleMode : uint8_t {
    FitWidth,
    FitHeight,
    Expand,
    Letterbox,
    Cover,
};

// Safe area policies (docs/camera.md §1.2).
// Anti-double-deduction rule: only WorldFullBleed_UIInset emits extra HUD
// design padding (after subtracting any letterbox black bars already outside
// the effective viewport). InsetAll constrains the viewport before ScaleMode
// and emits zero extra HUD padding; Ignore emits zero extra HUD padding.
enum class SafeAreaPolicy : uint8_t {
    WorldFullBleed_UIInset,
    InsetAll,
    Ignore,
};

// Temporary host occlusion source (docs/platform.md §3, docs/camera.md §1.2).
// Strictly separated from permanent SafeAreaInsets.
enum class OcclusionKind : uint8_t {
    HostControl, // e.g. mobile browser / Web host top-right overlay capsule or toolbar
    IME,         // Software keyboard occlusion
    Hinge,       // Foldable display hinge / non-rectangular cutout
};

// Permanent safe area insets in host logical pixels (+Y down).
struct SafeAreaInsets {
    float top = 0.0f;
    float bottom = 0.0f;
    float left = 0.0f;
    float right = 0.0f;

    [[nodiscard]] constexpr bool ApproxEquals(const SafeAreaInsets& other, float epsilon = 1e-4f) const noexcept {
        return AbsFloat(top - other.top) <= epsilon && AbsFloat(bottom - other.bottom) <= epsilon &&
               AbsFloat(left - other.left) <= epsilon && AbsFloat(right - other.right) <= epsilon;
    }
};

// Temporary occlusion rectangle in host logical pixels (+Y down).
struct OcclusionRect {
    OcclusionKind kind = OcclusionKind::HostControl;
    Rect2 rect{};
};

// Normalized viewport rectangle in [0, 1] x [0, 1] host surface coordinates.
// Unified boundary rounding is applied when converting to logical/physical
// rects so adjacent split-screen panes share exact edges with zero seams.
struct NormalizedViewport {
    float x = 0.0f;
    float y = 0.0f;
    float width = 1.0f;
    float height = 1.0f;
};

struct Extent2U {
    uint32_t width = 0;
    uint32_t height = 0;

    [[nodiscard]] constexpr bool operator==(const Extent2U& other) const noexcept {
        return width == other.width && height == other.height;
    }
    [[nodiscard]] constexpr bool operator!=(const Extent2U& other) const noexcept { return !(*this == other); }
};

struct PixelRect {
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;

    [[nodiscard]] constexpr bool operator==(const PixelRect& other) const noexcept {
        return x == other.x && y == other.y && width == other.width && height == other.height;
    }
    [[nodiscard]] constexpr bool operator!=(const PixelRect& other) const noexcept { return !(*this == other); }
};

// Screen adaptation configuration (docs/camera.md §2).
struct ScreenAdapterConfig {
    float designWidth = 720.0f;
    float designHeight = 1280.0f;
    ScaleMode scaleMode = ScaleMode::Expand;
    SafeAreaPolicy safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;
    float maxDpr = 2.0f;     // Caps effective DPR to protect mobile browser fillrate.
    float renderScale = 1.0f; // Scales ONLY internal world RenderTarget; never alters UI or logical input.
};

// Host surface snapshot committed atomically per metricsRevision transaction.
struct SurfaceMetrics {
    static constexpr size_t kMaxOcclusions = 8;

    uint64_t revision = 0; // 0 = auto-increment on commit; >0 must strictly increase.
    uint32_t logicalWidth = 0;
    uint32_t logicalHeight = 0;
    uint32_t physicalWidth = 0;  // 0 = derive from logicalWidth * effectiveDpr
    uint32_t physicalHeight = 0; // 0 = derive from logicalHeight * effectiveDpr
    float rawDpr = 1.0f;
    SafeAreaInsets safeArea{};
    FixedArray<OcclusionRect, kMaxOcclusions> occlusions{};
    uint32_t occlusionCount = 0;

    [[nodiscard]] bool TryAddOcclusion(OcclusionKind kind, Rect2 rect) noexcept;
    [[nodiscard]] Span<const OcclusionRect> ActiveOcclusions() const noexcept {
        const size_t count = occlusionCount <= kMaxOcclusions ? static_cast<size_t>(occlusionCount) : kMaxOcclusions;
        return Span<const OcclusionRect>(occlusions.Data(), count);
    }
};

enum class HostToDesignStatus : uint8_t {
    Inside,
    OutsideViewport,
    Minimized,
    InvalidInput,
};

struct HostToDesignResult {
    HostToDesignStatus status = HostToDesignStatus::Minimized;
    Vec2 designPos{};

    [[nodiscard]] constexpr bool IsInside() const noexcept { return status == HostToDesignStatus::Inside; }
};

// Immutable computed screen/viewport layout for one committed metricsRevision.
struct ScreenLayout {
    uint64_t metricsRevision = 0;
    bool active = false;
    bool minimized = false;

    ScaleMode scaleMode = ScaleMode::Expand;
    SafeAreaPolicy safePolicy = SafeAreaPolicy::WorldFullBleed_UIInset;

    float rawDpr = 1.0f;
    float effectiveDpr = 1.0f; // min(rawDpr, maxDpr)
    float scaleFactor = 0.0f;  // s: host logical pixels per design unit
    float renderScale = 1.0f;

    Vec2 surfaceLogicalSize{};
    Extent2U framebufferSize{}; // Capped physical framebuffer size (no double-DPR multiplication)

    Rect2 normalizedViewportLogical{}; // Host logical rect of the normalized viewport (seam-free rounded edges)
    Rect2 safeAreaLogical{};           // Permanent safe area intersected with normalized viewport
    Rect2 worldHostRect{};             // Host logical rect feeding ScaleMode
    Rect2 effectiveRect{};             // Active host logical content rect (excludes Letterbox black bars)

    Vec2 viewportOffset{};    // o in host logical pixels: p = o + s * q, q = (p - o) / s
    Vec2 logicalCanvasSize{}; // Logical canvas dimensions in design units

    SafeAreaInsets uiDesignPadding{}; // Extra HUD padding in design units (anti-double-deduction)
    Rect2 uiSafeLogicalRect{};        // HUD safe rect in host logical coords (permanent safe area only)
    Rect2 uiSafeDesignRect{};         // HUD safe rect in design coords (permanent safe area only)
    Rect2 uiUnoccludedLogicalRect{};  // HUD safe rect trimmed by temporary occlusions (IME/capsule/hinge)

    FixedArray<OcclusionRect, SurfaceMetrics::kMaxOcclusions> occlusions{};
    uint32_t occlusionCount = 0;

    PixelRect framebufferRect{};        // Active content pixel rect in framebuffer (physical/logical ratio)
    Extent2U internalRenderTargetSize{}; // Internal world RT size after applying renderScale

    [[nodiscard]] Span<const OcclusionRect> ActiveOcclusions() const noexcept {
        const size_t count = occlusionCount <= SurfaceMetrics::kMaxOcclusions ? static_cast<size_t>(occlusionCount)
                                                                             : SurfaceMetrics::kMaxOcclusions;
        return Span<const OcclusionRect>(occlusions.Data(), count);
    }

    [[nodiscard]] bool HasOcclusion(OcclusionKind kind) const noexcept;
    // Default hit testing is half-open. Positive tolerance is for geometric probes only.
    [[nodiscard]] bool ContainsHostPoint(Vec2 hostLogicalPos, float edgeTolerance = 0.0f) const noexcept;
    [[nodiscard]] HostToDesignResult HostToDesign(Vec2 hostLogicalPos, float edgeTolerance = 0.0f) const noexcept;
    [[nodiscard]] Result<Vec2> DesignToHost(Vec2 designPos) const noexcept;
    [[nodiscard]] Result<Vec2> HostToFramebuffer(Vec2 hostLogicalPos) const noexcept;
    [[nodiscard]] PixelRect ComputeClipPixelRect(Rect2 hostLogicalClip) const noexcept;
};

// Stateless validation and candidate computation helpers.
[[nodiscard]] Result<void> ValidateScreenAdapterConfig(const ScreenAdapterConfig& config) noexcept;
[[nodiscard]] Result<void> ValidateNormalizedViewport(const NormalizedViewport& viewport) noexcept;
[[nodiscard]] Result<ScreenLayout> ComputeScreenLayout(const SurfaceMetrics& metrics,
                                                       const ScreenAdapterConfig& config,
                                                       const NormalizedViewport& viewport,
                                                       uint64_t committedRevision) noexcept;

// Stateful transaction manager that commits SurfaceMetrics / config / viewport
// changes atomically per metricsRevision. Failed commits leave previously
// committed layout and metrics untouched.
class ScreenAdapter {
public:
    ScreenAdapter() noexcept = default;

    [[nodiscard]] Result<void> Configure(const ScreenAdapterConfig& config,
                                         const NormalizedViewport& viewport = NormalizedViewport{}) noexcept;
    [[nodiscard]] Result<void> UpdateConfig(const ScreenAdapterConfig& config) noexcept;
    [[nodiscard]] Result<void> SetNormalizedViewport(const NormalizedViewport& viewport) noexcept;
    // Publish configuration, viewport and metrics together with one revision.
    [[nodiscard]] Result<void> CommitSurface(const SurfaceMetrics& metrics, const ScreenAdapterConfig& config,
                                             const NormalizedViewport& viewport) noexcept;
    [[nodiscard]] Result<void> CommitMetrics(const SurfaceMetrics& metrics) noexcept;

    [[nodiscard]] bool HasCommittedMetrics() const noexcept { return m_hasMetrics; }
    [[nodiscard]] uint64_t MetricsRevision() const noexcept { return m_layout.metricsRevision; }
    [[nodiscard]] const ScreenAdapterConfig& Config() const noexcept { return m_config; }
    [[nodiscard]] const NormalizedViewport& GetNormalizedViewport() const noexcept { return m_viewport; }
    [[nodiscard]] const SurfaceMetrics& CommittedMetrics() const noexcept { return m_metrics; }
    [[nodiscard]] const ScreenLayout& Layout() const noexcept { return m_layout; }

    [[nodiscard]] HostToDesignResult HostToDesign(Vec2 hostLogicalPos, float edgeTolerance = 0.0f) const noexcept {
        return m_layout.HostToDesign(hostLogicalPos, edgeTolerance);
    }
    [[nodiscard]] Result<Vec2> DesignToHost(Vec2 designPos) const noexcept { return m_layout.DesignToHost(designPos); }

private:
    ScreenAdapterConfig m_config{};
    NormalizedViewport m_viewport{};
    SurfaceMetrics m_metrics{};
    ScreenLayout m_layout{};
    bool m_hasMetrics = false;
};

} // namespace nova::camera

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "diag_profile.hpp"
#include "math/rect2.hpp"
#include "math/vec2.hpp"
#include "memory/allocator.hpp"
#include "memory_pressure.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

#if NOVA_DIAG_ENABLE_DEBUG_DRAW

namespace nova::diag {

enum class DebugDrawSpace : uint8_t {
    World = 0,
    Screen = 1,
};

struct DebugLine2D {
    Vec2 a{};
    Vec2 b{};
    ColorRGBA8 color{};
    DebugDrawSpace space = DebugDrawSpace::World;
    uint32_t layer = 0;
    uint64_t worldKey = 0;
    float remainingSec = 0.0f;
};

struct DebugRect2D {
    Rect2 rect{};
    ColorRGBA8 color{};
    DebugDrawSpace space = DebugDrawSpace::World;
    uint32_t layer = 0;
    uint64_t worldKey = 0;
    bool filled = false;
    float remainingSec = 0.0f;
};

struct DebugCircle2D {
    Vec2 center{};
    float radius = 0.0f;
    uint32_t segments = 24;
    ColorRGBA8 color{};
    DebugDrawSpace space = DebugDrawSpace::World;
    uint32_t layer = 0;
    uint64_t worldKey = 0;
    float remainingSec = 0.0f;
};

struct DebugMarker2D {
    Vec2 center{};
    float halfExtent = 4.0f;
    ColorRGBA8 color{};
    DebugDrawSpace space = DebugDrawSpace::World;
    uint32_t layer = 0;
    uint64_t worldKey = 0;
    float remainingSec = 0.0f;
};

struct DebugDrawBudget {
    uint32_t maxLines2D = 10000;
    uint32_t maxRects2D = 2048;
    uint32_t maxCircles2D = 1024;
    uint32_t maxMarkers2D = 1024;
};

struct DebugDrawFrameStats {
    uint64_t frameId = 0;
    uint32_t lines2DCount = 0;
    uint32_t rects2DCount = 0;
    uint32_t circles2DCount = 0;
    uint32_t markers2DCount = 0;
    uint64_t frameDroppedPrimitives = 0;
    uint64_t totalDroppedPrimitives = 0;
    uint64_t totalBudgetExceededEvents = 0;
    bool budgetExceeded = false;
    uint64_t allocatedBudgetBytes = 0;
};

class DebugDraw2D;

// Fixed-budget primitive collector for 2D debug visualization (DIAG-02).
// Allocates once during Initialize() via injected AllocatorContext and NEVER
// reallocates during frame submission. When a primitive cap is reached, excess
// submissions are dropped safely with explicit droppedPrimitives & budgetExceeded counters.
class DebugDrawCollector {
public:
    DebugDrawCollector() noexcept = default;
    ~DebugDrawCollector() noexcept { Shutdown(); }

    DebugDrawCollector(const DebugDrawCollector&) = delete;
    DebugDrawCollector& operator=(const DebugDrawCollector&) = delete;
    DebugDrawCollector(DebugDrawCollector&&) = delete;
    DebugDrawCollector& operator=(DebugDrawCollector&&) = delete;

    [[nodiscard]] ErrorCode Initialize(AllocatorContext allocator, const DebugDrawBudget& budget,
                                       MemoryTagRegistry* memoryRegistry = nullptr) noexcept;
    void Shutdown() noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    void SetEnabled(bool enabled) noexcept { m_enabled = enabled; }
    [[nodiscard]] bool IsEnabled() const noexcept { return m_enabled; }

    void BeginFrame(uint64_t frameId, float deltaSec = 0.0f) noexcept;
    void EndFrame() noexcept;
    void ClearWorld(uint64_t worldKey) noexcept;
    void ClearAll() noexcept;

    [[nodiscard]] DebugDraw2D Draw2D() noexcept;

    [[nodiscard]] bool PushLine2D(const DebugLine2D& line) noexcept;
    [[nodiscard]] bool PushRect2D(const DebugRect2D& rect) noexcept;
    [[nodiscard]] bool PushCircle2D(const DebugCircle2D& circle) noexcept;
    [[nodiscard]] bool PushMarker2D(const DebugMarker2D& marker) noexcept;

    [[nodiscard]] Span<const DebugLine2D> Lines2D() const noexcept { return Span<const DebugLine2D>(m_lines2D, m_lines2DCount); }
    [[nodiscard]] Span<const DebugRect2D> Rects2D() const noexcept { return Span<const DebugRect2D>(m_rects2D, m_rects2DCount); }
    [[nodiscard]] Span<const DebugCircle2D> Circles2D() const noexcept {
        return Span<const DebugCircle2D>(m_circles2D, m_circles2DCount);
    }
    [[nodiscard]] Span<const DebugMarker2D> Markers2D() const noexcept {
        return Span<const DebugMarker2D>(m_markers2D, m_markers2DCount);
    }

    [[nodiscard]] DebugDrawBudget Budget() const noexcept { return m_budget; }
    [[nodiscard]] DebugDrawFrameStats Stats() const noexcept;
    [[nodiscard]] uint64_t AllocatedBytes() const noexcept { return m_allocatedBytes; }

private:
    void RecordDrop() noexcept;

    AllocatorContext m_allocator{};
    MemoryTagRegistry* m_memoryRegistry = nullptr;
    DebugDrawBudget m_budget{};
    bool m_initialized = false;
    bool m_enabled = true;
    bool m_inFrame = false;
    uint64_t m_frameId = 0;

    DebugLine2D* m_lines2D = nullptr;
    DebugRect2D* m_rects2D = nullptr;
    DebugCircle2D* m_circles2D = nullptr;
    DebugMarker2D* m_markers2D = nullptr;

    uint32_t m_lines2DCount = 0;
    uint32_t m_rects2DCount = 0;
    uint32_t m_circles2DCount = 0;
    uint32_t m_markers2DCount = 0;

    uint64_t m_frameDroppedPrimitives = 0;
    uint64_t m_totalDroppedPrimitives = 0;
    uint64_t m_totalBudgetExceededEvents = 0;
    bool m_frameBudgetExceeded = false;
    uint64_t m_allocatedBytes = 0;
};

class DebugDraw2D {
public:
    explicit DebugDraw2D(DebugDrawCollector* collector) noexcept : m_collector(collector) {}

    bool Line(Vec2 a, Vec2 b, ColorRGBA8 color, DebugDrawSpace space = DebugDrawSpace::World, uint64_t worldKey = 0,
              uint32_t layer = 0, float durationSec = 0.0f) noexcept;
    bool Rect(Rect2 rect, ColorRGBA8 color, bool filled = false, DebugDrawSpace space = DebugDrawSpace::World,
              uint64_t worldKey = 0, uint32_t layer = 0, float durationSec = 0.0f) noexcept;
    bool Circle(Vec2 center, float radius, ColorRGBA8 color, uint32_t segments = 24,
                DebugDrawSpace space = DebugDrawSpace::World, uint64_t worldKey = 0, uint32_t layer = 0,
                float durationSec = 0.0f) noexcept;
    bool WireframeMarker(Vec2 center, float halfExtent, ColorRGBA8 color, DebugDrawSpace space = DebugDrawSpace::World,
                         uint64_t worldKey = 0, uint32_t layer = 0, float durationSec = 0.0f) noexcept;
    bool Polyline(Span<const Vec2> points, ColorRGBA8 color, bool closed = false,
                  DebugDrawSpace space = DebugDrawSpace::World, uint64_t worldKey = 0, uint32_t layer = 0,
                  float durationSec = 0.0f) noexcept;
    bool Grid(Rect2 bounds, float cellSize, ColorRGBA8 color, DebugDrawSpace space = DebugDrawSpace::World,
              uint64_t worldKey = 0, uint32_t layer = 0, float durationSec = 0.0f) noexcept;

private:
    DebugDrawCollector* m_collector = nullptr;
};

} // namespace nova::diag

#    define NOVA_DEBUG_DRAW(expr) ((void)(expr))
#    define NOVA_DEBUG_DRAW_BEGIN_FRAME(collector, frameId, deltaSec) ((collector).BeginFrame((frameId), (deltaSec)))
#    define NOVA_DEBUG_DRAW_END_FRAME(collector) ((collector).EndFrame())
#    define NOVA_DEBUG_DRAW_LINE_2D(collector, a, b, color, space, worldKey, layer, durationSec)                       \
        ((void)(collector).Draw2D().Line((a), (b), (color), (space), (worldKey), (layer), (durationSec)))
#    define NOVA_DEBUG_DRAW_RECT_2D(collector, rect, color, filled, space, worldKey, layer, durationSec)               \
        ((void)(collector).Draw2D().Rect((rect), (color), (filled), (space), (worldKey), (layer), (durationSec)))
#    define NOVA_DEBUG_DRAW_CIRCLE_2D(collector, center, radius, color, segments, space, worldKey, layer, durationSec) \
        ((void)(collector).Draw2D().Circle((center), (radius), (color), (segments), (space), (worldKey), (layer),      \
                                           (durationSec)))
#    define NOVA_DEBUG_DRAW_MARKER_2D(collector, center, halfExtent, color, space, worldKey, layer, durationSec)       \
        ((void)(collector).Draw2D().WireframeMarker((center), (halfExtent), (color), (space), (worldKey), (layer),     \
                                                    (durationSec)))

#else // NOVA_DIAG_ENABLE_DEBUG_DRAW == 0 (Shipping)

// Compile-time complete removal in Shipping:
// - ZERO DebugDraw types or functions declared or linked
// - Arguments are NEVER evaluated (true zero-overhead compile-time elimination)
#    define NOVA_DEBUG_DRAW(expr) ((void)0)
#    define NOVA_DEBUG_DRAW_BEGIN_FRAME(collector, frameId, deltaSec) ((void)0)
#    define NOVA_DEBUG_DRAW_END_FRAME(collector) ((void)0)
#    define NOVA_DEBUG_DRAW_LINE_2D(collector, a, b, color, space, worldKey, layer, durationSec) ((void)0)
#    define NOVA_DEBUG_DRAW_RECT_2D(collector, rect, color, filled, space, worldKey, layer, durationSec) ((void)0)
#    define NOVA_DEBUG_DRAW_CIRCLE_2D(collector, center, radius, color, segments, space, worldKey, layer, durationSec) \
        ((void)0)
#    define NOVA_DEBUG_DRAW_MARKER_2D(collector, center, halfExtent, color, space, worldKey, layer, durationSec)       \
        ((void)0)

#endif

#pragma once

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING

#include <cstddef>
#include <cstdint>

#include "draw_types.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::render {

// 2D wireframe debug overlay (BATCH-08).
// Renders lines/boxes/circles in a dedicated overlay canvas pass (order 10000 by default)
// without altering gameplay draw order. Disabling clears all buffered geometry and leaves
// zero residual vertices/batches.
class DebugDraw2D {
public:
    DebugDraw2D() noexcept = default;
    ~DebugDraw2D() = default;
    DebugDraw2D(const DebugDraw2D&) = delete;
    DebugDraw2D& operator=(const DebugDraw2D&) = delete;
    DebugDraw2D(DebugDraw2D&&) noexcept = default;
    DebugDraw2D& operator=(DebugDraw2D&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialVertexCapacity = 512,
                                          size_t initialIndexCapacity = 1024) noexcept;

    void BeginFrame() noexcept { Clear(); }
    void Clear() noexcept;

    // Disabling immediately purges any buffered debug vertices/indices (zero residual state).
    void SetEnabled(bool enabled) noexcept;
    [[nodiscard]] bool IsEnabled() const noexcept { return m_enabled; }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

    [[nodiscard]] Result<void> DrawLine(Vec2 a, Vec2 b, uint32_t rgba) noexcept;
    [[nodiscard]] Result<void> DrawBox(Rect2 rect, uint32_t rgba) noexcept;
    [[nodiscard]] Result<void> DrawCircle(Vec2 center, float radius, uint32_t rgba, uint32_t segments = 16u) noexcept;

    // Emits wireframe geometry into a dedicated debug overlay canvas without mutating
    // gameplay draw items or active canvas state. Emits ZERO draws when disabled or empty.
    [[nodiscard]] Result<uint32_t> FlushToGraphics(Graphics2D& graphics, uint16_t debugCanvasId,
                                                   rhi::RenderPipelineHandle debugLinePipeline,
                                                   rhi::TextureHandle whiteTexture, rhi::SamplerHandle sampler,
                                                   int32_t debugCanvasOrder = kDebugOverlayDefaultOrder,
                                                   uint16_t viewportId = 1u) const noexcept;

    [[nodiscard]] Span<const Vertex2D> Vertices() const noexcept { return m_vertices.AsSpan(); }
    [[nodiscard]] Span<const uint16_t> Indices() const noexcept { return m_indices.AsSpan(); }
    [[nodiscard]] uint32_t VertexCount() const noexcept { return static_cast<uint32_t>(m_vertices.Size()); }
    [[nodiscard]] uint32_t IndexCount() const noexcept { return static_cast<uint32_t>(m_indices.Size()); }
    [[nodiscard]] uint32_t SegmentCount() const noexcept { return static_cast<uint32_t>(m_indices.Size() / 2u); }

private:
    [[nodiscard]] Result<void> EnsureCapacity(size_t extraVerts, size_t extraIndices) noexcept;

    AllocatorContext m_allocator{};
    Array<Vertex2D> m_vertices;
    Array<uint16_t> m_indices;
    bool m_initialized = false;
    bool m_enabled = true;
};

} // namespace nova::render

#endif // !defined(NOVA_SHIPPING) || !NOVA_SHIPPING

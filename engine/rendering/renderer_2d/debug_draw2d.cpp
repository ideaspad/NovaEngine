#include "debug_draw2d.hpp"

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING

#include <cmath>

namespace nova::render {

namespace {

inline constexpr float kTwoPi = 6.28318530717958647692f;

[[nodiscard]] Error MakeDebugError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Renderer2D.DebugDraw2D"), StringView(message), position};
}

[[nodiscard]] size_t NextDebugGrowth(size_t current, size_t needed) noexcept {
    size_t next = current > 0 ? current : 64u;
    while (next < needed) {
        if (next > (static_cast<size_t>(-1) / 2u)) {
            return needed;
        }
        next *= 2u;
    }
    return next;
}

} // namespace

Result<void> DebugDraw2D::Initialize(AllocatorContext allocator, size_t initialVertexCapacity,
                                     size_t initialIndexCapacity) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeDebugError(ErrorCode::InvalidArgument, "invalid allocator for DebugDraw2D", 1));
    }
    m_allocator = allocator;
    m_vertices = Array<Vertex2D>(allocator);
    m_indices = Array<uint16_t>(allocator);
    if ((initialVertexCapacity > 0 && !m_vertices.Reserve(initialVertexCapacity)) ||
        (initialIndexCapacity > 0 && !m_indices.Reserve(initialIndexCapacity))) {
        return Result<void>::Failure(MakeDebugError(ErrorCode::OutOfMemory, "DebugDraw2D initial reserve failed", 2));
    }
    m_initialized = true;
    m_enabled = true;
    return Result<void>::Success();
}

void DebugDraw2D::Clear() noexcept {
    m_vertices.Clear();
    m_indices.Clear();
}

void DebugDraw2D::SetEnabled(bool enabled) noexcept {
    m_enabled = enabled;
    if (!m_enabled) {
        Clear();
    }
}

Result<void> DebugDraw2D::EnsureCapacity(size_t extraVerts, size_t extraIndices) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeDebugError(ErrorCode::InvalidState, "DebugDraw2D not initialized", 1));
    }
    if (m_vertices.Size() + extraVerts > 65535u) {
        return Result<void>::Failure(
            MakeDebugError(ErrorCode::OutOfCapacity, "DebugDraw2D uint16 vertex limit exceeded", 2));
    }
    if (m_vertices.Size() + extraVerts > m_vertices.Capacity()) {
        if (!m_vertices.Reserve(NextDebugGrowth(m_vertices.Capacity(), m_vertices.Size() + extraVerts))) {
            return Result<void>::Failure(MakeDebugError(ErrorCode::OutOfMemory, "debug vertex growth failed", 3));
        }
    }
    if (m_indices.Size() + extraIndices > m_indices.Capacity()) {
        if (!m_indices.Reserve(NextDebugGrowth(m_indices.Capacity(), m_indices.Size() + extraIndices))) {
            return Result<void>::Failure(MakeDebugError(ErrorCode::OutOfMemory, "debug index growth failed", 4));
        }
    }
    return Result<void>::Success();
}

Result<void> DebugDraw2D::DrawLine(Vec2 a, Vec2 b, uint32_t rgba) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeDebugError(ErrorCode::InvalidState, "DebugDraw2D not initialized", 1));
    }
    if (!m_enabled) {
        return Result<void>::Success();
    }
    if (!IsFiniteFloat2D(a.x) || !IsFiniteFloat2D(a.y) || !IsFiniteFloat2D(b.x) || !IsFiniteFloat2D(b.y)) {
        return Result<void>::Failure(MakeDebugError(ErrorCode::InvalidArgument, "line endpoint is non-finite", 2));
    }
    const Result<void> cap = EnsureCapacity(2u, 2u);
    if (cap.IsErr()) {
        return cap;
    }
    const uint16_t base = static_cast<uint16_t>(m_vertices.Size());
    (void)m_vertices.TryPushBack(Vertex2D{a.x, a.y, rgba, 0.0f, 0.0f});
    (void)m_vertices.TryPushBack(Vertex2D{b.x, b.y, rgba, 1.0f, 0.0f});
    (void)m_indices.TryPushBack(base);
    (void)m_indices.TryPushBack(static_cast<uint16_t>(base + 1u));
    return Result<void>::Success();
}

Result<void> DebugDraw2D::DrawBox(Rect2 rect, uint32_t rgba) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeDebugError(ErrorCode::InvalidState, "DebugDraw2D not initialized", 1));
    }
    if (!m_enabled) {
        return Result<void>::Success();
    }
    if (!IsFiniteFloat2D(rect.position.x) || !IsFiniteFloat2D(rect.position.y) || !IsFiniteFloat2D(rect.size.x) ||
        !IsFiniteFloat2D(rect.size.y)) {
        return Result<void>::Failure(MakeDebugError(ErrorCode::InvalidArgument, "box rect is non-finite", 2));
    }
    const Result<void> cap = EnsureCapacity(4u, 8u);
    if (cap.IsErr()) {
        return cap;
    }
    const uint16_t base = static_cast<uint16_t>(m_vertices.Size());
    const float x0 = rect.position.x;
    const float y0 = rect.position.y;
    const float x1 = rect.position.x + rect.size.x;
    const float y1 = rect.position.y + rect.size.y;

    (void)m_vertices.TryPushBack(Vertex2D{x0, y0, rgba, 0.0f, 0.0f});
    (void)m_vertices.TryPushBack(Vertex2D{x1, y0, rgba, 1.0f, 0.0f});
    (void)m_vertices.TryPushBack(Vertex2D{x1, y1, rgba, 1.0f, 1.0f});
    (void)m_vertices.TryPushBack(Vertex2D{x0, y1, rgba, 0.0f, 1.0f});

    const uint16_t segs[8] = {
        base,
        static_cast<uint16_t>(base + 1u),
        static_cast<uint16_t>(base + 1u),
        static_cast<uint16_t>(base + 2u),
        static_cast<uint16_t>(base + 2u),
        static_cast<uint16_t>(base + 3u),
        static_cast<uint16_t>(base + 3u),
        base,
    };
    for (int i = 0; i < 8; ++i) {
        (void)m_indices.TryPushBack(segs[i]);
    }
    return Result<void>::Success();
}

Result<void> DebugDraw2D::DrawCircle(Vec2 center, float radius, uint32_t rgba, uint32_t segments) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeDebugError(ErrorCode::InvalidState, "DebugDraw2D not initialized", 1));
    }
    if (!m_enabled) {
        return Result<void>::Success();
    }
    if (!IsFiniteFloat2D(center.x) || !IsFiniteFloat2D(center.y) || !IsFiniteFloat2D(radius) || !(radius > 0.0f) ||
        segments < 3u || segments > 4096u) {
        return Result<void>::Failure(
            MakeDebugError(ErrorCode::InvalidArgument, "circle parameters invalid or out of range", 2));
    }
    const Result<void> cap = EnsureCapacity(segments, static_cast<size_t>(segments) * 2u);
    if (cap.IsErr()) {
        return cap;
    }
    const uint16_t base = static_cast<uint16_t>(m_vertices.Size());
    const float step = kTwoPi / static_cast<float>(segments);
    for (uint32_t i = 0; i < segments; ++i) {
        const float angle = step * static_cast<float>(i);
        const float px = center.x + std::cos(angle) * radius;
        const float py = center.y + std::sin(angle) * radius;
        (void)m_vertices.TryPushBack(Vertex2D{px, py, rgba, 0.0f, 0.0f});
    }
    for (uint32_t i = 0; i < segments; ++i) {
        const uint16_t a = static_cast<uint16_t>(base + i);
        const uint16_t b = static_cast<uint16_t>(base + ((i + 1u) % segments));
        (void)m_indices.TryPushBack(a);
        (void)m_indices.TryPushBack(b);
    }
    return Result<void>::Success();
}

Result<uint32_t> DebugDraw2D::FlushToGraphics(Graphics2D& graphics, uint16_t debugCanvasId,
                                              rhi::RenderPipelineHandle debugLinePipeline,
                                              rhi::TextureHandle whiteTexture, rhi::SamplerHandle sampler,
                                              int32_t debugCanvasOrder, uint16_t viewportId) const noexcept {
    if (!m_initialized) {
        return Result<uint32_t>::Failure(MakeDebugError(ErrorCode::InvalidState, "DebugDraw2D not initialized", 1));
    }
    if (!m_enabled || m_vertices.IsEmpty() || m_indices.IsEmpty()) {
        return Result<uint32_t>::Success(0u);
    }
    graphics.SetActiveCanvas(debugCanvasId, debugCanvasOrder, 0xFFFFu, viewportId);

    Mesh2DData mesh;
    mesh.vertices = m_vertices.AsSpan();
    mesh.indices16 = m_indices.AsSpan();
    mesh.indexFormat = rhi::IndexFormat::Uint16;
    mesh.vertexCount = static_cast<uint32_t>(m_vertices.Size());
    mesh.indexCount = static_cast<uint32_t>(m_indices.Size());
    mesh.texture = whiteTexture;
    mesh.sampler = sampler;
    mesh.pipeline = debugLinePipeline;
    mesh.materialBindingId = 0xDEBu;
    mesh.blendMode = static_cast<uint8_t>(BlendMode2D::Alpha);
    mesh.transform = Mat3::Identity();
    mesh.zDepth = 0.0f;
    mesh.isOpaque = false;

    const Result<void> res = graphics.DrawMesh(mesh, 0, 0, 0u, DrawGroupMode::NormalPainterOrder, 0u, 0u);
    if (res.IsErr()) {
        return Result<uint32_t>::Failure(res.GetError());
    }
    return Result<uint32_t>::Success(static_cast<uint32_t>(m_indices.Size() / 2u));
}

} // namespace nova::render

#endif // !defined(NOVA_SHIPPING) || !NOVA_SHIPPING

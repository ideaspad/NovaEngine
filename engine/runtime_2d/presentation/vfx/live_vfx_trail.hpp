#pragma once

#include <math.h>
#include "graphics2d.hpp"
#include "renderer_2d.hpp"
#include "vfx_cpu_runtime.hpp"

namespace nova::runtime2d::internal {

// Reused for each view. Reserve during play so extraction cannot publish
// partially-built strips after running out of scratch storage.
class LiveTrailMesh {
public:
    explicit LiveTrailMesh(AllocatorContext allocator) noexcept : m_vertices(allocator), m_indices(allocator) {}

    [[nodiscard]] bool Reserve(const vfx::Nef1Plan& plan, vfx::VfxCpuExtractionOutput& scratch) noexcept {
        size_t maxPoints = 0u;
        size_t points = 0u;
        size_t quads = 0u;
        for (const auto& output : plan.Outputs()) {
            if (output.localOrder < INT16_MIN || output.localOrder > INT16_MAX) return false;
            const auto& node = plan.Nodes()[output.nodeRow];
            if (output.kind == static_cast<uint8_t>(vfx::Nef1OutputKind::Trail)) {
                if (output.historyRow < 0 || static_cast<size_t>(output.historyRow) >= plan.Histories().Size()) {
                    return false;
                }
                const size_t capacity = plan.Histories()[static_cast<size_t>(output.historyRow)].capacity;
                if (capacity > vfx::kNef1MaxHistoryCapacity || capacity > SIZE_MAX - points) return false;
                if (capacity > maxPoints) maxPoints = capacity;
                points += capacity;
            } else {
                if (node.maxParticles > SIZE_MAX - quads) return false;
                quads += node.maxParticles;
            }
        }
        return scratch.views.Reserve(plan.Outputs().Size()) && scratch.quads.Reserve(quads) &&
               scratch.trailPoints.Reserve(points) && m_vertices.Reserve(maxPoints * 2u) &&
               m_indices.Reserve(maxPoints > 1u ? (maxPoints - 1u) * 6u : 0u);
    }

    [[nodiscard]] Result<void> Draw(render::Graphics2D& graphics, Renderer2D& renderer,
                                    const vfx::VfxCpuExtractionOutput& source, const vfx::VfxOutputExtractionView& view,
                                    uint64_t stableOrder, const render::DrawSubmitOptions* group = nullptr,
                                    float opacity = 1.0f, const Transform2D& map = Transform2D::Identity(),
                                    uint32_t tintRgba = 0xFFFFFFFFu, float widthScale = 1.0f) noexcept {
        if (!isfinite(opacity) || opacity < 0.0f || !isfinite(widthScale) || widthScale <= 0.0f) {
            return Error{ErrorCode::InvalidArgument, StringView("LiveVfx"), StringView("invalid trail style"), 0u};
        }
        const size_t first = view.firstElement;
        const size_t count = view.elementCount;
        if (count < 2u || count > vfx::kNef1MaxHistoryCapacity || first > source.trailPoints.Size() ||
            count > source.trailPoints.Size() - first || m_vertices.Capacity() < count * 2u ||
            m_indices.Capacity() < (count - 1u) * 6u) {
            return Error{ErrorCode::OutOfCapacity, StringView("LiveVfx"), StringView("invalid trail range"), 0u};
        }
        const auto* points = source.trailPoints.Data() + first;
        const float clampedOpacity = opacity > 1.0f ? 1.0f : opacity;
        const uint32_t baseAlpha = static_cast<uint32_t>(clampedOpacity * 255.0f + 0.5f);
        const uint32_t tintA = (tintRgba >> 24u) & 255u;
        const uint32_t finalAlpha = (baseAlpha * tintA + 127u) / 255u;
        const uint32_t finalColor = (tintRgba & 0x00FFFFFFu) | (finalAlpha << 24u);
        m_vertices.Clear();
        m_indices.Clear();
        for (size_t i = 0u; i < count; ++i) {
            const Vec2& prev = points[i == 0u ? 0u : i - 1u].worldPos;
            const Vec2& next = points[i + 1u < count ? i + 1u : i].worldPos;
            const double dx = static_cast<double>(next.x) - prev.x;
            const double dy = static_cast<double>(next.y) - prev.y;
            const double length = hypot(dx, dy);
            const double halfWidth = 0.5 * static_cast<double>(points[i].width) * static_cast<double>(widthScale);
            const float nx = static_cast<float>(length > 0.0 ? -dy * halfWidth / length : 0.0);
            const float ny = static_cast<float>(length > 0.0 ? dx * halfWidth / length : halfWidth);
            for (uint32_t side = 0u; side < 2u; ++side) {
                render::Vertex2D v{};
                v.x = points[i].worldPos.x + (side == 0u ? nx : -nx);
                v.y = points[i].worldPos.y + (side == 0u ? ny : -ny);
                v.u = static_cast<float>(i) / static_cast<float>(count - 1u);
                v.v = static_cast<float>(side);
                v.colorRGBA = finalColor;
                (void)m_vertices.TryPushBack(v);
            }
            if (i != 0u) {
                constexpr uint16_t kStrip[] = {0u, 1u, 2u, 2u, 1u, 3u};
                for (uint16_t offset : kStrip) {
                    (void)m_indices.TryPushBack(static_cast<uint16_t>((i - 1u) * 2u + offset));
                }
            }
        }
        render::Mesh2DData mesh{};
        mesh.vertices = m_vertices.AsSpan();
        mesh.indices16 = m_indices.AsSpan();
        mesh.indexFormat = rhi::IndexFormat::Uint16;
        mesh.texture = renderer.TrailTexture();
        mesh.sampler = renderer.NearestSampler();
        mesh.pipeline = renderer.MeshAlphaPipeline();
        mesh.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
        mesh.zDepth = 0.35f;
        if (group) {
            mesh.transform = Mat3::FromTransform2D(map);
            auto options = *group;
            options.pipeline = mesh.pipeline;
            options.sampler = mesh.sampler;
            options.blendMode = mesh.blendMode;
            return graphics.DrawMeshWithOptions(mesh, options);
        }
        return graphics.DrawMesh(mesh, 2, static_cast<int16_t>(view.key.localOrder), 0,
                                 render::DrawGroupMode::NormalPainterOrder, stableOrder, view.key.instanceId);
    }

private:
    Array<render::Vertex2D> m_vertices;
    Array<uint16_t> m_indices;
};

} // namespace nova::runtime2d::internal

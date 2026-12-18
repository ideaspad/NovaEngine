#pragma once

#include <cstddef>
#include <cstdint>

#include "camera2d_system.hpp"
#include "draw_types.hpp"
#include "hash/flat_hash_map.hpp"
#include "hash/hash.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "world/world.hpp"

namespace nova::render {

// Immutable deduplicated scissor/clip state (CAN-04, docs/renderer-2d.md §4).
struct ClipState2D {
    rhi::Rect2D rect{};
    bool empty = false;

    [[nodiscard]] constexpr bool operator==(const ClipState2D& other) const noexcept {
        return rect.x == other.rect.x && rect.y == other.rect.y && rect.width == other.rect.width &&
               rect.height == other.rect.height && empty == other.empty;
    }
    [[nodiscard]] constexpr bool operator!=(const ClipState2D& other) const noexcept { return !(*this == other); }
};

[[nodiscard]] inline uint64_t HashKey(const ClipState2D& key) noexcept {
    const uint64_t words[3] = {
        (static_cast<uint64_t>(static_cast<uint32_t>(key.rect.x)) << 32u) |
            static_cast<uint64_t>(static_cast<uint32_t>(key.rect.y)),
        (static_cast<uint64_t>(key.rect.width) << 32u) | static_cast<uint64_t>(key.rect.height),
        key.empty ? 1u : 0u,
    };
    return Hash64(words, sizeof(words), UINT64_C(0x434C4950));
}

// Visual description attached to a scene entity during extraction (DRAW-01).
struct SpriteVisualDesc {
    Vec2 size{1.0f, 1.0f};
    Vec2 pivot{0.5f, 0.5f};
    Rect2 uvRect{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)};
    rhi::TextureHandle texture{};
    rhi::SamplerHandle sampler{};
    rhi::RenderPipelineHandle pipeline{};
    uint32_t materialBindingId = 0;
    uint32_t colorRGBA = 0xFFFFFFFFu;
    uint8_t blendMode = static_cast<uint8_t>(BlendMode2D::Alpha);
    int16_t sortingLayer = 0;
    int16_t zIndex = 0;
    uint32_t groupOrder = 0;
    DrawGroupMode groupMode = DrawGroupMode::NormalPainterOrder;
    float zDepth = 0.0f;
    bool isOpaque = false;
    bool visible = true;
    bool useAtlas = false;
    AtlasRegion atlasRegion{};
};

struct SceneSpriteBinding {
    EntityHandle entity{};
    // Supply persistent creation/paint order. Zero uses the live, generation-tagged
    // entity identity within this world only, independent of visible-list compaction.
    uint64_t stableOrder = 0;
    SpriteVisualDesc visual{};
};

// Pure immutable value snapshot of one extracted 2D sprite (DRAW-01).
// Carries ZERO pointers or live SceneWorld/EntityHandle references.
struct FrozenSpriteRecord {
    EntityUUID entityId{};
    uint64_t entityStableId = 0;
    uint64_t stableOrder = 0;
    Transform2D worldTransform = Transform2D::Identity();
    Rect2 worldBounds{};
    SpriteVisualDesc visual{};
};

// Camera 2D visibility frustum / AABB computed from an immutable Camera2DSnapshot (DRAW-06).
struct ViewBounds2D {
    Rect2 worldAabb{};
    FixedArray<Vec2, 4> worldCorners{};
    bool valid = false;
};

[[nodiscard]] Result<ViewBounds2D> ComputeCameraViewBounds2D(
    const camera::Camera2DSnapshot& snapshot,
    camera::CameraSample sample = camera::CameraSample::InterpolatedVisual) noexcept;

// Inclusive overlap check: edge-intersecting sprites are RETAINED; fully outside are culled.
[[nodiscard]] bool IsBoundsVisible2D(const Rect2& worldBounds, const ViewBounds2D& view) noexcept;

// Computes the exact world-space AABB of a local rectangle transformed by an affine matrix.
[[nodiscard]] Rect2 ComputeTransformedRectBounds2D(const Transform2D& worldTransform, const Rect2& localRect) noexcept;

// Immutable value snapshot extracted from SceneWorld (DRAW-01).
// Safe to retain and emit even after all source entities or SceneWorld are destroyed.
class FrozenScene2DSnapshot {
public:
    FrozenScene2DSnapshot() noexcept = default;
    ~FrozenScene2DSnapshot() = default;
    FrozenScene2DSnapshot(const FrozenScene2DSnapshot&) = delete;
    FrozenScene2DSnapshot& operator=(const FrozenScene2DSnapshot&) = delete;
    FrozenScene2DSnapshot(FrozenScene2DSnapshot&&) noexcept = default;
    FrozenScene2DSnapshot& operator=(FrozenScene2DSnapshot&&) noexcept = default;

    [[nodiscard]] Result<void> ExtractFromScene(const SceneWorld& world, Span<const SceneSpriteBinding> bindings,
                                                AllocatorContext allocator, ClockSource clock = ClockSource{}) noexcept;
    void Clear() noexcept { m_records.Clear(); }

    [[nodiscard]] Span<const FrozenSpriteRecord> Records() const noexcept { return m_records.AsSpan(); }
    [[nodiscard]] size_t Count() const noexcept { return m_records.Size(); }
    [[nodiscard]] uint64_t SourceWorldKey() const noexcept { return m_sourceWorldKey; }
    [[nodiscard]] OptionalMetric<uint64_t> LastExtractTimeNs() const noexcept { return m_lastExtractTimeNs; }
    [[nodiscard]] uint64_t LastExtractCopyBytes() const noexcept { return m_lastExtractCopyBytes; }

private:
    Array<FrozenSpriteRecord> m_records;
    uint64_t m_sourceWorldKey = 0;
    OptionalMetric<uint64_t> m_lastExtractTimeNs = OptionalMetric<uint64_t>::Unavailable();
    uint64_t m_lastExtractCopyBytes = 0;
};

// CPU-resident indexed mesh slice stored inside Graphics2D frame buffers.
struct RecordedMeshPayload {
    uint32_t firstVertex = 0;
    uint32_t vertexCount = 0;
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    rhi::IndexFormat indexFormat = rhi::IndexFormat::Uint16;
    rhi::BufferHandle externalVertexBuffer{};
    rhi::BufferHandle externalIndexBuffer{};
    uint32_t externalIndexOffset = 0;
    bool usesExternalGpuBuffers = false;
};

struct DrawSubmitOptions {
    rhi::RenderPipelineHandle pipeline{};
    rhi::SamplerHandle sampler{};
    uint32_t materialBindingId = 0;
    uint8_t blendMode = static_cast<uint8_t>(BlendMode2D::Alpha);
    FilterMode2D filterMode = FilterMode2D::Nearest;
    int16_t sortingLayer = 0;
    int16_t zIndex = 0;
    uint32_t groupOrder = 0;
    DrawGroupMode groupMode = DrawGroupMode::NormalPainterOrder;
    uint64_t explicitStableOrder = 0; // 0 = auto-assign monotonic order
    uint64_t entityStableId = 0;
    bool isOpaque = false;
};

// Unified 2D drawing producer (DRAW-01..06, CAN-04).
// Zero business/UI/game concepts: receives only 2D primitives, textures, materials, and state stack.
class Graphics2D {
public:
    static constexpr size_t kMaxStackDepth = 64;

    Graphics2D() noexcept = default;
    ~Graphics2D() = default;
    Graphics2D(const Graphics2D&) = delete;
    Graphics2D& operator=(const Graphics2D&) = delete;
    Graphics2D(Graphics2D&&) noexcept = default;
    Graphics2D& operator=(Graphics2D&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialItemCapacity = 1024,
                                          size_t initialVertexCapacity = 4096,
                                          size_t initialIndexCapacity = 6144) noexcept;

    void BeginFrame() noexcept;
    void ResetState() noexcept;

    // Active canvas routing for subsequent draw calls.
    void SetActiveCanvas(uint16_t canvasId, int32_t canvasOrder, uint32_t canvasCreateOrder = 0,
                         uint16_t viewportId = 1) noexcept;
    void SetDefaultPipelines(rhi::RenderPipelineHandle instancedPipeline,
                             rhi::RenderPipelineHandle meshPipeline) noexcept;
    void SetBlendPipelines(const BlendPipelineSet2D& instancedPipelines,
                           const BlendPipelineSet2D& meshPipelines) noexcept;
    void SetDefaultSampler(rhi::SamplerHandle sampler) noexcept { m_defaultSampler = sampler; }
    void SetDefaultSamplers(rhi::SamplerHandle nearestSampler, rhi::SamplerHandle linearSampler) noexcept {
        m_defaultSampler = nearestSampler;
        m_linearSampler = linearSampler;
    }
    void SetWhiteTexture(rhi::TextureHandle whiteTexture) noexcept { m_whiteTexture = whiteTexture; }

    // Unified state stack (DRAW-05, CAN-04).
    [[nodiscard]] Result<void> PushTransform(const Mat3& transform) noexcept;
    [[nodiscard]] Result<void> PopTransform() noexcept;
    [[nodiscard]] Result<void> PushOpacity(float opacity) noexcept;
    [[nodiscard]] Result<void> PopOpacity() noexcept;
    [[nodiscard]] Result<void> PushClipRect(rhi::Rect2D scissorRect) noexcept;
    [[nodiscard]] Result<void> PopClipRect() noexcept;

    [[nodiscard]] const Mat3& CurrentTransform() const noexcept { return m_transformStack[m_transformDepth - 1u]; }
    [[nodiscard]] float CurrentOpacity() const noexcept { return m_opacityStack[m_opacityDepth - 1u]; }
    [[nodiscard]] bool HasActiveClip() const noexcept { return m_clipDepth > 0u; }
    [[nodiscard]] uint32_t CurrentClipStateId() const noexcept {
        return m_clipDepth > 0u ? m_clipIdStack[m_clipDepth - 1u] : 0u;
    }
    [[nodiscard]] ClipState2D CurrentClipState() const noexcept {
        return m_clipDepth > 0u ? m_clipRectStack[m_clipDepth - 1u] : ClipState2D{};
    }
    [[nodiscard]] uint32_t TransformStackDepth() const noexcept { return m_transformDepth; }
    [[nodiscard]] uint32_t OpacityStackDepth() const noexcept { return m_opacityDepth; }
    [[nodiscard]] uint32_t ClipStackDepth() const noexcept { return m_clipDepth; }

    // Channel A: 48-byte instanced quads (automatically falls back to 4 transformed Vertex2D corners when sheared).
    [[nodiscard]] Result<void> DrawImage(rhi::TextureHandle texture, Rect2 uv, Rect2 dst, float rotation, float zDepth,
                                         uint32_t rgba, const DrawSubmitOptions& options = DrawSubmitOptions{}) noexcept;
    [[nodiscard]] Result<void> DrawAtlasSprite(rhi::TextureHandle texture, const AtlasRegion& region, Rect2 dst,
                                               float rotation, float zDepth, uint32_t rgba,
                                               const DrawSubmitOptions& options = DrawSubmitOptions{}) noexcept;
    [[nodiscard]] Result<void> DrawRect(Rect2 dst, uint32_t rgba, float cornerRadius = 0.0f, float zDepth = 0.0f,
                                        const DrawSubmitOptions& options = DrawSubmitOptions{}) noexcept;
    [[nodiscard]] Result<void> DrawRoundedRect(Rect2 dst, uint32_t rgba, float cornerRadius, float rotation = 0.0f,
                                               float zDepth = 0.0f,
                                               const DrawSubmitOptions& options = DrawSubmitOptions{}) noexcept;
    [[nodiscard]] Result<void> DrawInstances(rhi::TextureHandle texture, Span<const Instance2D> instances,
                                             const DrawSubmitOptions& options = DrawSubmitOptions{}) noexcept;

    // Channel B: 20-byte indexed mesh & nine-patch (DRAW-03).
    [[nodiscard]] Result<void> DrawMesh(const Mesh2DData& mesh, int16_t sortingLayer = 0, int16_t zIndex = 0,
                                        uint32_t groupOrder = 0,
                                        DrawGroupMode groupMode = DrawGroupMode::NormalPainterOrder,
                                        uint64_t explicitStableOrder = 0, uint64_t entityStableId = 0) noexcept;
    [[nodiscard]] Result<void> DrawNinePatch(const NinePatchData& data) noexcept;

    // Emit frozen scene snapshot with optional camera frustum/AABB culling (DRAW-01, DRAW-06).
    [[nodiscard]] Result<uint32_t> EmitFrozenSnapshot(const FrozenScene2DSnapshot& snapshot,
                                                      const ViewBounds2D* cullBounds = nullptr) noexcept;

    // Direct submission of a raw DrawItem2D + Instance2D (used by benchmarks and low-level tests).
    [[nodiscard]] Result<void> AppendRawItem(const DrawItem2D& item, const Instance2D& instance) noexcept;

    // Read-only accessors for Batcher2D and tests.
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] Span<const DrawItem2D> Items() const noexcept { return m_items.AsSpan(); }
    [[nodiscard]] Span<const Instance2D> Instances() const noexcept { return m_instances.AsSpan(); }
    [[nodiscard]] Span<const RecordedMeshPayload> MeshPayloads() const noexcept { return m_meshes.AsSpan(); }
    [[nodiscard]] Span<const Vertex2D> MeshVertices() const noexcept { return m_meshVertices.AsSpan(); }
    [[nodiscard]] Span<const uint16_t> MeshIndices16() const noexcept { return m_meshIndices16.AsSpan(); }
    [[nodiscard]] Span<const uint32_t> MeshIndices32() const noexcept { return m_meshIndices32.AsSpan(); }
    [[nodiscard]] uint32_t CulledCount() const noexcept { return m_culledCount; }
    [[nodiscard]] uint32_t SkippedEmptyAtlasCount() const noexcept { return m_skippedEmptyAtlasCount; }
    [[nodiscard]] uint32_t ShearFallbackCount() const noexcept { return m_shearFallbackCount; }
    [[nodiscard]] uint32_t ClipStateCount() const noexcept { return static_cast<uint32_t>(m_clipTable.Size()); }
    [[nodiscard]] const ClipState2D* TryGetClipState(uint32_t clipStateId) const noexcept;
    [[nodiscard]] uint64_t CpuCopyBytes() const noexcept { return m_cpuCopyBytes; }

private:
    [[nodiscard]] rhi::RenderPipelineHandle ResolveInstancedPipeline(
        rhi::RenderPipelineHandle explicitPipeline, uint8_t blendMode) const noexcept;
    [[nodiscard]] rhi::RenderPipelineHandle ResolveMeshPipeline(
        rhi::RenderPipelineHandle explicitPipeline, uint8_t blendMode) const noexcept;
    [[nodiscard]] rhi::SamplerHandle ResolveSampler(rhi::SamplerHandle explicitSampler,
                                                    FilterMode2D filterMode) const noexcept;
    [[nodiscard]] Result<void> EnsureInitialized() const noexcept;
    [[nodiscard]] Result<void> EnsureItemCapacity(size_t extra) noexcept;
    [[nodiscard]] Result<void> EnsureInstanceCapacity(size_t extra) noexcept;
    [[nodiscard]] Result<void> EnsureMeshCapacity(size_t extraMeshes, size_t extraVerts, size_t extraIdx16,
                                                  size_t extraIdx32) noexcept;
    [[nodiscard]] Result<uint32_t> RegisterClipState(const ClipState2D& state) noexcept;
    [[nodiscard]] uint64_t AllocateStableOrder(uint64_t explicitOrder) noexcept;
    [[nodiscard]] Result<void> EmitTransformedQuadAsMesh(rhi::TextureHandle texture, const Mat3& worldMatrix,
                                                         Rect2 localRect, const Vec2 uvCorners[4], uint32_t rgba,
                                                         float zDepth, const DrawSubmitOptions& options) noexcept;

    AllocatorContext m_allocator{};
    bool m_initialized = false;

    uint16_t m_activeCanvasId = 1;
    int32_t m_activeCanvasOrder = kWorldCanvasDefaultOrder;
    uint32_t m_activeCanvasCreateOrder = 0;
    uint16_t m_activeViewportId = 1;

    rhi::RenderPipelineHandle m_defaultInstancedPipeline{};
    rhi::RenderPipelineHandle m_defaultMeshPipeline{};
    BlendPipelineSet2D m_instancedBlendPipelines{};
    BlendPipelineSet2D m_meshBlendPipelines{};
    rhi::SamplerHandle m_defaultSampler{};
    rhi::SamplerHandle m_linearSampler{};
    rhi::TextureHandle m_whiteTexture{};

    FixedArray<Mat3, kMaxStackDepth> m_transformStack{};
    uint32_t m_transformDepth = 1;
    FixedArray<float, kMaxStackDepth> m_opacityStack{};
    uint32_t m_opacityDepth = 1;
    FixedArray<ClipState2D, kMaxStackDepth> m_clipRectStack{};
    FixedArray<uint32_t, kMaxStackDepth> m_clipIdStack{};
    uint32_t m_clipDepth = 0;

    Array<ClipState2D> m_clipTable;
    FlatHashMap<ClipState2D, uint32_t> m_clipLookup;

    Array<DrawItem2D> m_items;
    Array<Instance2D> m_instances;
    Array<RecordedMeshPayload> m_meshes;
    Array<Vertex2D> m_meshVertices;
    Array<uint16_t> m_meshIndices16;
    Array<uint32_t> m_meshIndices32;

    uint64_t m_nextStableOrder = 1;
    uint32_t m_culledCount = 0;
    uint32_t m_skippedEmptyAtlasCount = 0;
    uint32_t m_shearFallbackCount = 0;
    uint64_t m_cpuCopyBytes = 0;
};

} // namespace nova::render

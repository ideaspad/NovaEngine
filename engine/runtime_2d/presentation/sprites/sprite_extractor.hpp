#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "graphics2d.hpp"
#include "sprite_geometry.hpp"

namespace nova::presentation::sprites {

struct SortingGroupDesc {
    uint32_t groupId = 0u;       // Must be > 0 (0 is reserved for canvas virtual root)
    uint32_t parentGroupId = 0u; // 0 = canvas virtual root
    bool enabled = true;
    bool sortAtRoot = false;
    int16_t layerRank = 0;
    int16_t orderInLayer = 0;
    SpriteSortMode sortMode = SpriteSortMode::NormalPainterOrder;
    Vec2 sortAxis{0.0f, 1.0f};
    Vec2 worldAnchor{0.0f, 0.0f};
    float zDepth = 0.0f;
    SourceOrderKey sourceOrder{};
    uint32_t explicitClipStateId = 0u;
};
static_assert(std::is_trivially_copyable_v<SortingGroupDesc>);

struct ViewportExtractionDesc {
    uint16_t viewportId = 1u;
    uint64_t targetId = 1u;
    uint64_t targetGeneration = 1u;
    uint64_t deviceEpoch = 1u;
    uint16_t canvasId = 1u;
    int32_t canvasOrder = render::kWorldCanvasDefaultOrder;
    uint32_t canvasCreateOrder = 0u;
    uint32_t logicalPassId = 0u;

    SpriteSortMode rootSortMode = SpriteSortMode::NormalPainterOrder;
    Vec2 rootSortAxis{0.0f, 1.0f};

    bool enableCulling = false;
    Rect2 viewBounds{};

    uint32_t maxTextureSlots = render::kMaxTextureSlotsPerBatch; // Effective K in [1..8]
    uint32_t maxItemsPerSegment = 0u;                            // 0 = unlimited
    uint32_t maxVerticesPerSegment = render::kDefaultMaxMeshVerticesPerBatch;
    uint32_t maxIndicesPerSegment = render::kDefaultMaxMeshIndicesPerBatch;
    uint32_t maxTotalInstances = 262144u;
    uint32_t maxTotalVertices = 1048576u;
    uint32_t maxTotalIndices = 2097152u;
    uint32_t maxTiledCells = kDefaultMaxTiledCells;
};
static_assert(std::is_trivially_copyable_v<ViewportExtractionDesc>);

struct SpriteDrawRequest {
    SpriteImageRef image{};
    SpriteSlotKey slot{};
    bool hasSlot = false;
    Transform2D worldTransform = Transform2D::Identity();
    SpriteStyle style{};
    SourceOrderKey sourceOrder{};
    bool hasAnchorOverride = false;
    Vec2 anchorOverride{0.0f, 0.0f};
};
static_assert(std::is_trivially_copyable_v<SpriteDrawRequest>);

struct SpriteInstancedBatchRequest {
    SpriteImageRef image{};
    SpriteSlotKey slot{};
    bool hasSlot = false;
    SpriteStyle sharedStyle{};
    Vec2 groupSortAnchor{0.0f, 0.0f};
    SourceOrderKey sourceOrder{};
    Span<const SpriteInstanceInput> instances{};
    uint32_t spatialChunkSize = 64u;
};

struct SpriteDrawSegment {
    uint16_t viewportId = 0u;
    uint64_t targetId = 0u;
    uint16_t canvasId = 0u;
    int32_t canvasOrder = 0;
    uint32_t canvasCreateOrder = 0u;
    uint32_t groupId = 0u;
    uint32_t clipStateId = 0u;
    uint32_t stencilStateId = 0u;
    uint32_t orderBarrier = 0u;
    rhi::RenderPipelineHandle pipeline{};
    rhi::SamplerHandle sampler{};
    uint32_t materialBindingId = 0u;
    uint32_t paramPageId = 0u;
    uint8_t blendMode = 0u;
    int16_t sortingLayer = 0;
    int16_t orderInLayer = 0;

    render::Draw2DKind kind = render::Draw2DKind::InstancedQuad48B;
    uint32_t firstElement = 0u; // Offset into instances (InstancedQuad48B) or indices (IndexedMesh20B)
    uint32_t elementCount = 0u; // Instance count or index count
    uint32_t itemCount = 0u;    // Logical ordered items merged into this segment
    uint32_t firstVertex = 0u;  // Offset into meshVertices (IndexedMesh20B)
    uint32_t vertexCount = 0u;  // Vertex count (IndexedMesh20B)
    rhi::IndexFormat indexFormat = rhi::IndexFormat::Uint16;

    FixedArray<rhi::TextureHandle, render::kMaxTextureSlotsPerBatch> textureSlots{};
    uint32_t textureSlotCount = 0u;
    uint64_t firstDrawSeq = 0u;
    uint64_t lastDrawSeq = 0u;
    SpriteBatchBreakReason breakReason = SpriteBatchBreakReason::FirstSegment;
};

struct SpriteOrderedDrawRecord {
    uint64_t drawSeq = 0u; // Strictly increasing 1..N within viewport extraction
    SourceOrderKey sourceOrder{};
    uint32_t groupId = 0u;
    int16_t layerRank = 0;
    int16_t orderInLayer = 0;
    float projection = 0.0f;
    SpriteGeometryPath geometryPath = SpriteGeometryPath::None;
    rhi::TextureHandle texture{};
    uint32_t segmentIndex = 0u;
    uint32_t clipStateId = 0u;
    Rect2 worldBounds{};
};

struct SpriteExtractionStats {
    uint32_t totalRequests = 0u;
    uint32_t visibleItems = 0u;
    uint32_t culledItems = 0u;
    uint32_t emptySkippedItems = 0u;
    uint32_t pendingItems = 0u;
    uint32_t instancedItemCount = 0u;
    uint32_t meshItemCount = 0u;
    uint32_t segmentCount = 0u;
    uint32_t totalInstances = 0u;
    uint32_t totalVertices = 0u;
    uint32_t totalIndices = 0u;
    uint64_t totalUploadBytes = 0u;
    FixedArray<uint32_t, static_cast<size_t>(SpriteBatchBreakReason::Count)> breakCounts{};
};

struct SpriteFramePlan {
    ViewportExtractionDesc viewport{};
    Array<SpriteDrawSegment> segments;
    Array<SpriteOrderedDrawRecord> orderedRecords;
    Array<render::Instance2D> instances;
    Array<render::Vertex2D> meshVertices;
    Array<uint16_t> meshIndices16;
    Array<uint32_t> meshIndices32;
    SpriteExtractionStats stats{};

    void Clear() noexcept {
        segments.Clear();
        orderedRecords.Clear();
        instances.Clear();
        meshVertices.Clear();
        meshIndices16.Clear();
        meshIndices32.Clear();
        stats = SpriteExtractionStats{};
    }
};

// Stateless two-phase sprite extractor producing contiguous sorted draw segments per viewport
// (sprite.md §5, order-mask.md §2-§3, V05, V06).
class SpriteExtractor {
public:
    SpriteExtractor() noexcept = default;

    // Extracts one viewport independently from frozen inputs.
    // Atomic guarantee: on any validation or capacity error, outPlan is NOT modified.
    [[nodiscard]] static SpriteBatchSubmitResult ExtractViewport(
        const SpriteBindingCache& bindings, const ViewportExtractionDesc& viewport,
        Span<const SortingGroupDesc> sortingGroups, Span<const SpriteDrawRequest> singleRequests,
        Span<const SpriteInstancedBatchRequest> instancedBatches, AllocatorContext allocator,
        SpriteFramePlan& outPlan) noexcept;

    // Submits a sealed SpriteFramePlan into nova::render::Graphics2D in exact canonical drawSeq order.
    [[nodiscard]] static Result<void> SubmitPlanToGraphics2D(const SpriteFramePlan& plan,
                                                             render::Graphics2D& graphics) noexcept;
};

} // namespace nova::presentation::sprites

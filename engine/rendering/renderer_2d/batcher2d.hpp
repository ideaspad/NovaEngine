#pragma once

#include <cstddef>
#include <cstdint>

#include "commands/command_encoder.hpp"
#include "device/device.hpp"
#include "draw_types.hpp"
#include "graphics2d.hpp"
#include "material_params2d.hpp"
#include "memory/allocator.hpp"
#include "resources/upload_ring.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "sorting_group2d.hpp"

namespace nova::render {

struct TextureVariantCandidate {
    uint32_t slotCount = 1;
    bool published = false;
    bool supported = false;
    const char* failureReason = "";
};

struct TextureVariantSelection {
    uint32_t selectedK = 0;
    uint32_t availableSlots = 0;
    FixedArray<TextureVariantCandidate, 4> candidates{}; // K in {1, 2, 4, 8}
};

// Selects the largest published variant K in {1, 2, 4, 8} that fits within
// (maxSampledTexturesPerShaderStage - reservedMaterialTextures) (BATCH-04).
[[nodiscard]] Result<void> SelectTextureSlotVariant(uint32_t maxSampledTexturesPerShaderStage,
                                                    uint32_t reservedMaterialTextures,
                                                    Span<const uint32_t> publishedVariants,
                                                    TextureVariantSelection& out) noexcept;

// Device-aware wrapper querying device.GetLimits().maxSampledTexturesPerShaderStage.
[[nodiscard]] Result<void> SelectTextureSlotVariantForDevice(const rhi::IDevice& device,
                                                             uint32_t reservedMaterialTextures,
                                                             Span<const uint32_t> publishedVariants,
                                                             TextureVariantSelection& out) noexcept;

struct BatcherConfig;

// Applies a validated TextureVariantSelection to BatcherConfig::maxTextureSlots.
[[nodiscard]] Result<void> ApplyTextureVariantSelection(BatcherConfig& config,
                                                        const TextureVariantSelection& selection) noexcept;

struct BatcherConfig {
    uint32_t maxTextureSlots = kMaxTextureSlotsPerBatch; // Effective K (1..8)
    uint32_t maxMeshVerticesPerBatch = kDefaultMaxMeshVerticesPerBatch;
    uint32_t maxMeshIndicesPerBatch = kDefaultMaxMeshIndicesPerBatch;
    uint32_t uploadChunkBytes = kDefaultUploadChunkBytes;
    uint32_t maxDiagnosticBreakRecords = 4096u;
    bool hasDepthAttachment = false;
    bool screenCanvasUI = false;
    OptionalMetric<uint64_t> extractTimeNs = OptionalMetric<uint64_t>::Unavailable();
    // Optional material parameter page pool for V02 bounds preflight and upload byte accounting.
    const MaterialParamPagePool2D* paramPages = nullptr;
    uint32_t expectedDeviceEpoch = 0u;
};

struct DrawBatch2D {
    BatchKey key{};
    int32_t canvasOrder = 0;
    uint32_t canvasCreateOrder = 0;
    int16_t sortingLayer = 0;
    int16_t zIndex = 0;
    uint32_t groupOrder = 0;
    Draw2DKind kind = Draw2DKind::InstancedQuad48B;
    uint32_t firstElement = 0; // Instance offset or merged index offset
    uint32_t elementCount = 0; // Instance count or index count
    uint32_t firstVertex = 0;  // Merged vertex offset (IndexedMesh20B)
    uint32_t vertexCount = 0;  // Merged vertex count (IndexedMesh20B)
    rhi::IndexFormat indexFormat = rhi::IndexFormat::Uint16;
    FixedArray<rhi::TextureHandle, kMaxTextureSlotsPerBatch> textureSlots{};
    uint32_t textureSlotCount = 0;
    uint32_t textureBindingId = 0;
    uint32_t uploadByteSize = 0;
    uint32_t chunkIndex = 0;
    BatchBreakReason breakReason = BatchBreakReason::FirstBatch;
    uint32_t stateDiffMask = 0;
    rhi::BufferHandle externalVertexBuffer{};
    rhi::BufferHandle externalIndexBuffer{};
    uint32_t externalIndexOffset = 0;
    bool usesExternalGpuBuffers = false;
    DrawGroupMode groupMode = DrawGroupMode::NormalPainterOrder;
    // Extended P11 per-batch stream, material param page, sorting/mask, and analytic 64B fields:
    uint32_t firstInlineParam = 0u;
    uint32_t inlineParamByteSize = 0u;
    bool usesInlineParamStream = false;
    uint32_t paramPageId = 0u;
    uint32_t paramPageGeneration = 0u;
    uint32_t minParamRow = 0u;
    uint32_t maxParamRow = 0u;
    bool usesParamPage = false;
    uint32_t sortingGroupId = 0u;
    uint32_t compositeSlotId = 0u;
    uint32_t maskStateId = 0u;
    rhi::BufferHandle analyticGeomVertexBuffer{};
    uint64_t analyticGeomVertexByteOffset = 0u;
    rhi::BufferHandle analyticGeomIndexBuffer{};
    uint64_t analyticGeomIndexByteOffset = 0u;
    rhi::BufferHandle analyticBirthBuffer{};
    uint64_t analyticBirthByteOffset = 0u;
    uint32_t analyticInstanceCount = 0u;
    uint32_t analyticFirstIndex = 0u;
    bool physicalPassBoundaryBefore = false;
};

// Borrowed for SubmitToDevice. Groups follow pipeline layout order. Within the
// texture group, sampled views follow slot order and share the batch sampler.
struct BatchBindings2D {
    Span<const rhi::BindGroupHandle> groups{};
    uint32_t textureGroup = 0;
};

struct BatchUpload2D {
    rhi::BufferHandle buffer{};
    uint64_t offset = 0;
    Span<const rhi::u8> bytes{};
    uint32_t chunk = 0;
};

struct BatchSubmitConfig {
    rhi::IDevice* device = nullptr;
    rhi::TextureViewHandle colorTarget{};
    rhi::TextureViewHandle depthTarget{};
    rhi::Extent2D targetExtent{1280u, 720u};
    rhi::BufferHandle instanceGpuBuffer{};
    rhi::BufferHandle inlineParamGpuBuffer{};
    rhi::BufferHandle meshVertexGpuBuffer{};
    rhi::BufferHandle meshIndex16GpuBuffer{};
    rhi::BufferHandle meshIndex32GpuBuffer{};
    rhi::LoadOp initialColorLoadOp = rhi::LoadOp::Clear;
    rhi::ColorF clearColor{0.0f, 0.0f, 0.0f, 1.0f};
    uint32_t uploadChunkBytes = kDefaultUploadChunkBytes;
    size_t commandArenaBytes = 256u * 1024u;
    // Only an explicitly synchronous caller may recycle destinations between chunks.
    bool allowStallReclaim = false;
    bool completeFinalSubmission = false;
    // One record per compiled batch. May be omitted for pipelines with no groups.
    Span<const BatchBindings2D> bindings{};
    uint64_t instanceOffset = 0;
    uint64_t inlineParamOffset = 0;
    uint64_t meshVertexOffset = 0;
    uint64_t meshIndex16Offset = 0;
    uint64_t meshIndex32Offset = 0;
    // Optional immutable per-slot constants. Bytes borrowed until the graph consumes Uploads().
    BatchUpload2D constants{};
    // Per-logical-pass underlying texture cap (Test 21: max 64 unique underlying textures; 65th rejected).
    uint32_t maxSampledTexturesPerPass = kMaxSampledTexturesPerPass;
    // Optional white fallback texture counted once on instanced passes (never double-counted).
    rhi::TextureHandle reservedWhiteTexture{};
};

struct BatchSubmitResult {
    uint32_t chunksSubmitted = 0;
    uint32_t drawCallsEncoded = 0;
    uint64_t uploadBytes = 0;
    uint64_t cpuCopyBytes = 0;
    rhi::SubmissionToken lastSubmissionToken{};
    uint32_t instancedDrawsEncoded = 0;
    uint32_t indexedDrawsEncoded = 0;
};

// Structured per-frame draw-call batch-break telemetry (C10).
// Summarizes exact split causes recorded during Batcher2D::Compile / CompileOrdered
// with zero per-frame heap allocations.
struct BatchBreakStats {
    uint32_t totalBatches = 0u;
    uint32_t breaksByPipeline = 0u;
    uint32_t breaksByTexture = 0u;
    uint32_t breaksByBlend = 0u;
    uint32_t breaksByScissorClip = 0u;
    uint32_t breaksByMaterialParams = 0u;
    uint32_t breaksByCapacity = 0u;
    uint32_t breaksByOther = 0u;
    uint32_t mergedDrawCalls = 0u;

    [[nodiscard]] constexpr uint32_t TotalBreaks() const noexcept {
        return breaksByPipeline + breaksByTexture + breaksByBlend + breaksByScissorClip +
               breaksByMaterialParams + breaksByCapacity + breaksByOther;
    }

    void Reset() noexcept { *this = BatchBreakStats{}; }
};

// Pure projection helper deriving BatchBreakStats from a compiled BatchStats histogram.
[[nodiscard]] BatchBreakStats SummarizeBatchBreakStats(const BatchStats& stats) noexcept;

// Strict painter-order 2D batcher with index-only stable merge sort, multi-texture
// slot assignment, mesh base-vertex relocation, bounded UploadRing chunking, and
// per-break diagnostics (BATCH-01..07, BATCH-09).
class Batcher2D {
public:
    Batcher2D() noexcept = default;
    ~Batcher2D() = default;
    Batcher2D(const Batcher2D&) = delete;
    Batcher2D& operator=(const Batcher2D&) = delete;
    Batcher2D(Batcher2D&&) noexcept = default;
    Batcher2D& operator=(Batcher2D&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialItemCapacity = 1024,
                                          size_t initialVertexCapacity = 4096,
                                          size_t initialIndexCapacity = 6144) noexcept;

    void Reset() noexcept;

    // Step 1: Index-only stable sort + adjacent batching + multi-texture slot packing + mesh relocation.
    [[nodiscard]] Result<void> Compile(const Graphics2D& graphics, const BatcherConfig& config,
                                       ClockSource clock = ClockSource{}) noexcept;

    // Step 1 (Ordered P11 entry): Consumes a pre-ordered SortingDomain2D plan WITHOUT re-sorting.
    // Strictly validates non-overlapping contiguous segments, monotonic orderedSeq, depth mode, and
    // material param-page bounds preflight (rejecting OOB with zero upload bytes).
    [[nodiscard]] Result<void> CompileOrdered(const Graphics2D& graphics, const OrderedDrawPlanView2D& plan,
                                              const BatcherConfig& config,
                                              ClockSource clock = ClockSource{}) noexcept;

    // One batcher per outstanding graph pass. Prepare freezes groups, scissors and ranges.
    // Prepare/Record/RecordDraws/RecordDrawsRange never write or submit. Discard the encoder on error.
    // - RecordDraws / RecordDrawsRange: formal RenderGraph / TD-020 Path A single-physical-pass entry --
    //   requires encoder.InRenderPass(), NEVER opens/closes physical render passes, and explicitly sets
    //   all required state on first draw.
    // - Record: compatibility wrapper issuing BeginRenderPass -> RecordDraws -> EndRenderPass.
    [[nodiscard]] Result<void> Prepare(const Graphics2D& graphics, const BatchSubmitConfig& config) noexcept;
    [[nodiscard]] Span<const BatchUpload2D> Uploads() const noexcept {
        return m_prepared ? m_uploads.AsSpan() : Span<const BatchUpload2D>{};
    }
    [[nodiscard]] Result<BatchBindings2D> PreparedBindings(size_t batchIndex) const noexcept;
    [[nodiscard]] Result<BatchSubmitResult> RecordDraws(rhi::CommandEncoder& encoder) const noexcept;
    [[nodiscard]] Result<BatchSubmitResult> RecordDrawsRange(rhi::CommandEncoder& encoder, size_t beginBatch,
                                                             size_t endBatch) const noexcept;
    [[nodiscard]] Result<BatchSubmitResult> Record(rhi::CommandEncoder& encoder) const noexcept;
    // TD-020 helper: returns true if two adjacent batches may execute within the same physical render pass.
    [[nodiscard]] static bool CanMergePhysicalPass(const DrawBatch2D& prev, const DrawBatch2D& next) noexcept;
    // Dynamic command region sizing proportional to compiled batch count and bind groups.
    [[nodiscard]] Result<rhi::CommandEncoderDescriptor> ComputeCommandRegionSize(
        size_t extraCommands = 16u, size_t minArenaBytes = 0u,
        StringView label = StringView("Renderer2D.Pass")) const noexcept;
    // Deduplicates underlying TextureHandles across all batches, bind groups, and reserved white texture.
    // Fails with OutOfCapacity if unique count exceeds outTextures.Size().
    [[nodiscard]] Result<uint32_t> CollectUniqueSampledTextures(
        const rhi::IDevice& device, Span<const BatchBindings2D> bindings, rhi::TextureHandle reservedWhiteTexture,
        Span<rhi::TextureHandle> outTextures) const noexcept;
    [[nodiscard]] uint32_t UniqueSampledTextureCount() const noexcept { return m_uniqueSampledTextureCount; }
    // Successful prefix even if a later chunk failed. Never present a failed frame.
    [[nodiscard]] const BatchSubmitResult& SubmittedPrefix() const noexcept { return m_prefix; }

    // Step 2: compatibility path with its own encoder and queue submission.
    [[nodiscard]] Result<BatchSubmitResult> SubmitToDevice(const Graphics2D& graphics, const BatchSubmitConfig& config,
                                                           ClockSource clock = ClockSource{}) noexcept;

    // Inspection & verification accessors.
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] Span<const uint32_t> SortedIndices() const noexcept { return m_sortedIndices.AsSpan(); }
    [[nodiscard]] Span<const DrawBatch2D> Batches() const noexcept { return m_batches.AsSpan(); }
    [[nodiscard]] Span<const Instance2D> UploadInstances() const noexcept { return m_uploadInstances.AsSpan(); }
    [[nodiscard]] Span<const uint32_t> UploadInlineParams() const noexcept { return m_uploadInlineParams.AsSpan(); }
    [[nodiscard]] Span<const Vertex2D> MergedVertices() const noexcept { return m_mergedVertices.AsSpan(); }
    [[nodiscard]] Span<const uint16_t> MergedIndices16() const noexcept { return m_mergedIndices16.AsSpan(); }
    [[nodiscard]] Span<const uint32_t> MergedIndices32() const noexcept { return m_mergedIndices32.AsSpan(); }
    [[nodiscard]] Span<const BatchBreakRecord> BreakRecords() const noexcept { return m_breakRecords.AsSpan(); }
    [[nodiscard]] const BatchStats& Stats() const noexcept { return m_stats; }
    [[nodiscard]] const BatchBreakStats& BreakStats() const noexcept { return m_breakStats; }
    [[nodiscard]] uint64_t LastOrderHash() const noexcept { return m_lastOrderHash; }

private:
    struct ChunkBindingOffset {
        uint64_t vertexByteOffset = 0u;
        uint64_t inlineParamByteOffset = 0u;
        uint64_t indexByteOffset = 0u;
        rhi::Rect2D scissor{};
        size_t groupStart = 0;
        uint32_t groupCount = 0;
        uint32_t textureGroup = 0;
    };
    struct InFlightRange {
        rhi::BufferHandle buffer{};
        uint64_t start = 0;
        uint64_t end = 0;
        rhi::SubmissionToken token{};
    };
    [[nodiscard]] Result<void> CompileCore(const Graphics2D& graphics, const OrderedDrawPlanView2D* orderedPlan,
                                           const BatcherConfig& config, ClockSource clock) noexcept;
    [[nodiscard]] Result<void> Plan(const Graphics2D&, const BatchSubmitConfig&, bool streaming) noexcept;
    [[nodiscard]] Result<BatchSubmitResult> RecordDrawsRangeUnchecked(rhi::CommandEncoder&, size_t begin,
                                                                      size_t end) const noexcept;
    [[nodiscard]] Result<BatchSubmitResult> RecordRange(rhi::CommandEncoder&, size_t begin, size_t end) const noexcept;
    [[nodiscard]] Result<rhi::CommandEncoderDescriptor> ComputeRangeCommandRegionSize(
        size_t begin, size_t end, size_t extraCommands, size_t minArenaBytes, StringView label) const noexcept;

    [[nodiscard]] Result<void> EnsureSortedCapacity(size_t count) noexcept;
    [[nodiscard]] Result<void> EnsureUploadInstanceCapacity(size_t count) noexcept;
    [[nodiscard]] Result<void> EnsureUploadInlineParamCapacity(size_t count) noexcept;
    [[nodiscard]] Result<void> EnsureMergedMeshCapacity(size_t extraVerts, size_t extraIdx16,
                                                        size_t extraIdx32) noexcept;
    [[nodiscard]] Result<void> EnsureBatchCapacity(size_t extra) noexcept;
    void RecordBreak(uint32_t batchIndex, uint32_t sortedItemIndex, BatchBreakReason primary,
                     uint32_t diffMask, uint32_t maxRecords, const DrawItem2D& item) noexcept;

    AllocatorContext m_allocator{};
    bool m_initialized = false;

    Array<uint32_t> m_sortedIndices;
    Array<uint32_t> m_mergeScratch;
    Array<DrawBatch2D> m_batches;
    Array<Instance2D> m_uploadInstances;
    Array<uint32_t> m_uploadInlineParams;
    Array<Vertex2D> m_mergedVertices;
    Array<uint16_t> m_mergedIndices16;
    Array<uint32_t> m_mergedIndices32;
    Array<BatchBreakRecord> m_breakRecords;
    Array<ChunkBindingOffset> m_chunkOffsets;
    Array<rhi::BindGroupHandle> m_groups;
    Array<BatchUpload2D> m_uploads;
    Array<InFlightRange> m_inFlight;
    BatchSubmitConfig m_pass{};
    BatchSubmitResult m_prefix{};
    bool m_compiled = false;
    bool m_prepared = false;
    rhi::CommandEncoder m_encoder;
    rhi::CommandBuffer m_commandBuffer;

    BatchStats m_stats{};
    BatchBreakStats m_breakStats{};
    uint64_t m_lastOrderHash = 0;
    uint32_t m_uniqueSampledTextureCount = 0;
};

} // namespace nova::render

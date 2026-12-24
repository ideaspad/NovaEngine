// RHI NullDevice Validation Guards Hardening & Property Regression Suite.
// Covers:
//   1. UNINIT : Uninitialized read rejection (buffer intervals, partial/bridge writes,
//               random interval oracle, aborted submission rollback, discard/partial coverage,
//               per-mip/layer/aspect isolation, same-scope hazards, NullDevice rollback integration).
//   2. FORMAT : Format mismatch & capability guards (pass/pipeline color, MRT, depth, MSAA,
//               depth-only, non-renderable/compressed/unknown formats, stencil-on-depth-only,
//               texture/view/swapchain/bind-group/copy/index/vertex/shader guards).
//   3. HANDLE : Destroyed, stale, generation-bumped anti-ABA, forged, cross-device epoch isolation,
//               live-dependency destruction protection, mid-flight destruction before Draw/Submit,
//               device-lost lockout across all 11 ResourceKind types.
//   4. DEFER  : Fence-gated multi-submission FIFO reclaim, slot reuse during pending deletion,
//               DeferredDeletionQueue compaction/capacity/epoch isolation/idempotence, NullDevice
//               256-slot deferred queue transactional saturation, UploadRing deferred reclaim,
//               DeviceReleaseOwner cross-thread transfer, teardown leak check.
//
// Strictly zero STL per ADR-0012; C++20 with -fno-rtti -fno-exceptions.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

#include "backends/null/null_device.hpp"
#include "device/release_owner.hpp"
#include "memory/allocator.hpp"
#include "memory/capacity.hpp"
#include "rhi.hpp"

namespace nova::rhi::harden {

namespace {

constexpr uint64_t kFnvOffsetBasis = UINT64_C(14695981039346656037);
constexpr uint64_t kFnvPrime = UINT64_C(1099511628211);

[[nodiscard]] uint64_t MixHash(uint64_t digest, uint64_t value) noexcept {
    digest ^= value;
    digest *= kFnvPrime;
    return digest;
}

class TrackingAllocator final : public IAllocator {
public:
    TrackingAllocator() noexcept : m_instanceId(NextAllocatorInstanceId()) {}
    ~TrackingAllocator() override = default;
    TrackingAllocator(const TrackingAllocator&) = delete;
    TrackingAllocator& operator=(const TrackingAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        ++m_attempts;
        if (m_failAttempt != 0 && m_attempts == m_failAttempt) {
            ++m_failures;
            return nullptr;
        }
        if (!IsValidAlignment(alignment)) {
            ++m_failures;
            return nullptr;
        }
        const size_t effective = alignment > alignof(Header) ? alignment : alignof(Header);
        size_t total = 0;
        if (!CheckAddSize(sizeof(Header), effective - 1, total) || !CheckAddSize(total, sizeBytes, total)) {
            ++m_failures;
            return nullptr;
        }
        void* base = malloc(total);
        if (base == nullptr) {
            ++m_failures;
            return nullptr;
        }
        const uintptr_t start = reinterpret_cast<uintptr_t>(base) + sizeof(Header);
        const uintptr_t aligned = (start + (effective - 1)) & ~(static_cast<uintptr_t>(effective) - 1);
        Header header;
        header.magic = kMagic;
        header.owner = m_instanceId;
        header.size = sizeBytes;
        header.alignment = alignment;
        header.base = base;
        memcpy(reinterpret_cast<void*>(aligned - sizeof(Header)), &header, sizeof(Header));
        ++m_activeBlocks;
        ++m_succeeded;
        m_activeBytes += sizeBytes;
        return reinterpret_cast<void*>(aligned);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (ptr == nullptr || !IsValidAlignment(alignment)) {
            ++m_badFrees;
            return false;
        }
        Header header;
        memcpy(&header, reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ptr) - sizeof(Header)),
               sizeof(Header));
        if (header.magic != kMagic || header.owner != m_instanceId || header.size != sizeBytes ||
            header.alignment != alignment) {
            ++m_badFrees;
            return false;
        }
        free(header.base);
        --m_activeBlocks;
        ++m_freed;
        m_activeBytes -= sizeBytes;
        return true;
    }

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
    void FailOnAttempt(uint64_t attempt) noexcept { m_failAttempt = attempt; }
    void AllowAll() noexcept { m_failAttempt = 0; }
    [[nodiscard]] uint64_t Attempts() const noexcept { return m_attempts; }
    [[nodiscard]] uint64_t Succeeded() const noexcept { return m_succeeded; }
    [[nodiscard]] uint64_t Freed() const noexcept { return m_freed; }
    [[nodiscard]] uint64_t Failures() const noexcept { return m_failures; }
    [[nodiscard]] uint64_t BadFrees() const noexcept { return m_badFrees; }
    [[nodiscard]] uint64_t ActiveBlocks() const noexcept { return m_activeBlocks; }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_activeBytes; }

private:
    struct Header {
        uint64_t magic;
        uint64_t owner;
        size_t size;
        size_t alignment;
        void* base;
    };
    static constexpr uint64_t kMagic = UINT64_C(0x48415244454E5248);

    uint64_t m_instanceId = 0;
    uint64_t m_failAttempt = 0;
    uint64_t m_attempts = 0;
    uint64_t m_succeeded = 0;
    uint64_t m_freed = 0;
    uint64_t m_failures = 0;
    uint64_t m_badFrees = 0;
    uint64_t m_activeBlocks = 0;
    uint64_t m_activeBytes = 0;
};

struct SuiteRunner {
    uint64_t totalCases = 0;
    uint64_t failedCases = 0;
    uint64_t totalChecks = 0;
    uint64_t totalFailures = 0;
    uint64_t totalAllocs = 0;
    uint64_t totalFrees = 0;
    uint64_t totalLeaks = 0;

    const char* currentCase = "";
    uint64_t caseChecks = 0;
    uint64_t caseFailures = 0;
    uint64_t currentHash = kFnvOffsetBasis;

    void BeginSection() noexcept { currentHash = kFnvOffsetBasis; }

    void BeginCase(const char* name) noexcept {
        currentCase = name;
        caseChecks = 0;
        caseFailures = 0;
        currentHash = MixHash(currentHash, totalCases + 1u);
    }

    void Check(bool condition, uint64_t tag, const char* expr, int line) noexcept {
        ++totalChecks;
        ++caseChecks;
        currentHash = MixHash(currentHash, (static_cast<uint64_t>(condition ? 1u : 0u) << 32) ^ tag ^ caseChecks);
        if (!condition) {
            ++totalFailures;
            ++caseFailures;
            printf("FAIL %s: %s (line %d)\n", currentCase, expr, line);
        }
    }

    void CheckError(ErrorCode actual, ErrorCode expected, uint64_t tag, const char* expr, int line) noexcept {
        ++totalChecks;
        ++caseChecks;
        const bool ok = actual == expected;
        currentHash = MixHash(currentHash, (static_cast<uint64_t>(actual) << 16) ^ static_cast<uint64_t>(expected) ^
                                                   (tag << 32) ^ caseChecks);
        if (!ok) {
            ++totalFailures;
            ++caseFailures;
            printf("FAIL %s: %s (got code=%u expected=%u, line %d)\n", currentCase, expr,
                   static_cast<unsigned>(actual), static_cast<unsigned>(expected), line);
        }
    }

    void RecordAllocator(const TrackingAllocator& alloc) noexcept {
        totalAllocs += alloc.Succeeded();
        totalFrees += alloc.Freed();
        totalLeaks += alloc.ActiveBlocks() + alloc.BadFrees();
        Check(alloc.ActiveBlocks() == 0 && alloc.ActiveBytes() == 0 && alloc.BadFrees() == 0,
              0x9999u, "allocator_zero_leaks", __LINE__);
    }

    void EndCase() noexcept {
        ++totalCases;
        if (caseFailures != 0) {
            ++failedCases;
        }
        printf("CASE name=%s checks=%llu failures=%llu status=%s\n", currentCase,
               static_cast<unsigned long long>(caseChecks), static_cast<unsigned long long>(caseFailures),
               caseFailures == 0 ? "PASS" : "FAIL");
    }
};

#define H_CHECK(runner, expr) (runner).Check(static_cast<bool>(expr), UINT64_C(0x1001), #expr, __LINE__)
#define H_CHECK_VAL(runner, expr, val) \
    (runner).Check(static_cast<bool>(expr), static_cast<uint64_t>(val), #expr, __LINE__)
#define H_ERR(runner, result, expected) \
    (runner).CheckError((result).Code(), (expected), UINT64_C(0x2002), #result " == " #expected, __LINE__)

[[nodiscard]] Result<Unique<NullDevice>> MakeDevice(AllocatorContext allocator, size_t uploadRingBytes = 4096) noexcept {
    DeviceDesc desc;
    desc.uploadRingBytes = uploadRingBytes;
    return NullDevice::Create(allocator, desc);
}

[[nodiscard]] Result<CommandEncoder> MakeEncoder(IDevice& device, AllocatorContext allocator,
                                                 size_t arenaBytes = 16384) noexcept {
    CommandEncoder encoder;
    CommandEncoderDescriptor desc;
    desc.arenaCapacityBytes = arenaBytes;
    const Result<void> ok = encoder.Initialize(device, allocator, desc);
    if (ok.IsErr()) {
        return Result<CommandEncoder>::Failure(ok.GetError());
    }
    return Result<CommandEncoder>::Success(std::move(encoder));
}

[[nodiscard]] TextureDesc MakeTexture2DDesc(u32 w, u32 h, Format format, TextureUsage usage, u32 mips = 1,
                                            u32 layers = 1, u32 samples = 1) noexcept {
    TextureDesc desc;
    desc.dimension = TextureDimension::Dim2D;
    desc.format = format;
    desc.extent = Extent3D{w, h, 1};
    desc.mipLevels = mips;
    desc.arrayLayers = layers;
    desc.sampleCount = samples;
    desc.usage = usage;
    return desc;
}

[[nodiscard]] ShaderModuleDesc MakeShaderDesc(ShaderStage stage) noexcept {
    ShaderModuleDesc desc;
    desc.stage = stage;
    desc.entryPoint = StringView("main");
    desc.source = StringView("void main() {}");
    return desc;
}

[[nodiscard]] BufferDesc MakeBufferDesc(u64 size, BufferUsage usage, MemoryType memory = MemoryType::Auto) noexcept {
    BufferDesc desc;
    desc.size = size;
    desc.usage = usage;
    desc.memory = memory;
    return desc;
}

[[nodiscard]] Result<SubmissionToken> SubmitEmpty(NullDevice& device, AllocatorContext allocator) noexcept {
    Result<CommandEncoder> enc = MakeEncoder(device, allocator, 4096);
    if (enc.IsErr()) {
        return Result<SubmissionToken>::Failure(enc.GetError());
    }
    Result<CommandBuffer> cmd = enc.Value().Finish();
    if (cmd.IsErr()) {
        return Result<SubmissionToken>::Failure(cmd.GetError());
    }
    return device.Submit(cmd.Value());
}

[[nodiscard]] i64 FindDestroyAuditIndex(const NullDevice& device, ResourceKind kind, u64 handleRaw) noexcept {
    const Span<const NullAuditEvent> log = device.AuditLog();
    for (size_t i = 0; i < log.Size(); ++i) {
        if (log[i].op == NullAuditOp::ResourceDestroyed && log[i].kind == kind && log[i].handle == handleRaw) {
            return static_cast<i64>(i);
        }
    }
    return -1;
}

[[nodiscard]] u32 CountDestroyAuditMatches(const NullDevice& device, ResourceKind kind, u64 handleRaw) noexcept {
    u32 matches = 0;
    const Span<const NullAuditEvent> log = device.AuditLog();
    for (size_t i = 0; i < log.Size(); ++i) {
        if (log[i].op == NullAuditOp::ResourceDestroyed && log[i].kind == kind && log[i].handle == handleRaw) {
            ++matches;
        }
    }
    return matches;
}

struct XorShift64 {
    uint64_t state = UINT64_C(0x20261215A11CE501);
    [[nodiscard]] uint64_t Next() noexcept {
        uint64_t x = state;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        state = x;
        return x;
    }
};

// ============================================================================
// DOMAIN 1: UNINITIALIZED READ REJECTION (UNINIT)
// ============================================================================

void CaseUninit01BufferIntervalsAndOracle(SuiteRunner& r) {
    TrackingAllocator alloc;
    {
        auto devRes = MakeDevice(alloc.Context());
        H_CHECK(r, devRes.IsOk());
        if (devRes.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(devRes.Value());
        auto bufRes = device->CreateBuffer(MakeBufferDesc(256, BufferUsage::Vertex | BufferUsage::CopyDst));
        H_CHECK(r, bufRes.IsOk());
        const u64 bufRaw = bufRes.Value().value;

        ResourceStateTracker tracker;
        H_CHECK(r, tracker.Initialize(alloc.Context(), 64).IsOk());
        H_CHECK(r, tracker.RegisterBuffer(bufRaw, 256).IsOk());

        // 1. Fresh buffer whole & partial reads must fail with InvalidState.
        H_CHECK(r, tracker.BeginScope(1).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeBufferUse(bufRaw, 0, 0, PipelineStage::VertexInput,
                                                   AccessFlags::VertexBufferRead, ResourceLayout::Undefined,
                                                   false, true, false, false))
                           .IsOk());
        const Result<void> freshWhole = tracker.EndScope();
        H_ERR(r, freshWhole, ErrorCode::InvalidState);
        H_CHECK_VAL(r, freshWhole.GetError().position == 1u, freshWhole.GetError().position);
        tracker.AbortSubmission();

        H_CHECK(r, tracker.BeginScope(2).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeBufferUse(bufRaw, 64, 32, PipelineStage::FragmentShader,
                                                   AccessFlags::UniformRead, ResourceLayout::Undefined,
                                                   false, true, false, false))
                           .IsOk());
        H_ERR(r, tracker.EndScope(), ErrorCode::InvalidState);
        tracker.AbortSubmission();

        // 2. Disjoint writes [0,64) and [128,192): valid inside, rejected across gap/straddle/tail.
        H_CHECK(r, tracker.BeginScope(3).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeBufferUse(bufRaw, 0, 64, PipelineStage::Transfer,
                                                   AccessFlags::TransferWrite, ResourceLayout::Undefined,
                                                   true, false, false, true))
                           .IsOk());
        H_CHECK(r, tracker.RecordUse(MakeBufferUse(bufRaw, 128, 64, PipelineStage::Transfer,
                                                   AccessFlags::TransferWrite, ResourceLayout::Undefined,
                                                   true, false, false, true))
                           .IsOk());
        H_CHECK(r, tracker.EndScope().IsOk());
        tracker.CommitSubmission();

        H_CHECK(r, tracker.IsBufferRangeValid(bufRaw, 0, 64).Value() == true);
        H_CHECK(r, tracker.IsBufferRangeValid(bufRaw, 128, 64).Value() == true);
        H_CHECK(r, tracker.IsBufferRangeValid(bufRaw, 64, 64).Value() == false);
        H_CHECK(r, tracker.IsBufferRangeValid(bufRaw, 32, 64).Value() == false);
        H_CHECK(r, tracker.IsBufferRangeValid(bufRaw, 160, 64).Value() == false);
        H_CHECK(r, tracker.IsBufferRangeValid(bufRaw, 0, 0).Value() == false);

        // Gap read rejected; valid subrange accepted.
        const u64 badRanges[4][2] = {{64, 64}, {32, 64}, {160, 64}, {0, 0}};
        for (u32 i = 0; i < 4; ++i) {
            H_CHECK(r, tracker.BeginScope(10 + i).IsOk());
            H_CHECK(r, tracker.RecordUse(MakeBufferUse(bufRaw, badRanges[i][0], badRanges[i][1],
                                                       PipelineStage::VertexInput, AccessFlags::VertexBufferRead,
                                                       ResourceLayout::Undefined, false, true, false, false))
                               .IsOk());
            H_ERR(r, tracker.EndScope(), ErrorCode::InvalidState);
            tracker.AbortSubmission();
        }

        // Bridge write [64, 128) merges [0,64) + [64,128) + [128,192) -> [0,192).
        H_CHECK(r, tracker.BeginScope(20).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeBufferUse(bufRaw, 64, 64, PipelineStage::Transfer,
                                                   AccessFlags::TransferWrite, ResourceLayout::Undefined,
                                                   true, false, false, true))
                           .IsOk());
        H_CHECK(r, tracker.EndScope().IsOk());
        tracker.CommitSubmission();
        H_CHECK(r, tracker.IsBufferRangeValid(bufRaw, 0, 192).Value() == true);
        H_CHECK(r, tracker.IsBufferRangeValid(bufRaw, 0, 193).Value() == false);

        // Complete tail [192, 256) -> whole buffer now valid.
        H_CHECK(r, tracker.BeginScope(21).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeBufferUse(bufRaw, 192, 64, PipelineStage::Transfer,
                                                   AccessFlags::TransferWrite, ResourceLayout::Undefined,
                                                   true, false, false, true))
                           .IsOk());
        H_CHECK(r, tracker.EndScope().IsOk());
        tracker.CommitSubmission();
        H_CHECK(r, tracker.IsBufferRangeValid(bufRaw, 0, 0).Value() == true);

        // 3. Deterministic randomized interval-coverage property test vs byte-bitmap oracle.
        auto oracleBufRes = device->CreateBuffer(MakeBufferDesc(256, BufferUsage::Vertex | BufferUsage::CopyDst));
        H_CHECK(r, oracleBufRes.IsOk());
        const u64 oracleRaw = oracleBufRes.Value().value;
        H_CHECK(r, tracker.RegisterBuffer(oracleRaw, 256).IsOk());

        bool bitmap[256] = {};
        XorShift64 rng;
        for (u32 step = 0; step < 120; ++step) {
            const u64 off = rng.Next() % 256u;
            const u64 maxLen = 256u - off;
            const u64 len = 1u + (rng.Next() % (maxLen > 48u ? 48u : maxLen));
            const bool doWrite = (step % 3u) == 0u;
            if (doWrite) {
                const bool commit = (step % 9u) != 6u;
                H_CHECK(r, tracker.BeginScope(100 + step).IsOk());
                H_CHECK(r, tracker.RecordUse(MakeBufferUse(oracleRaw, off, len, PipelineStage::Transfer,
                                                           AccessFlags::TransferWrite, ResourceLayout::Undefined,
                                                           true, false, false, true))
                                   .IsOk());
                H_CHECK(r, tracker.EndScope().IsOk());
                if (commit) {
                    tracker.CommitSubmission();
                    for (u64 k = off; k < off + len; ++k) {
                        bitmap[k] = true;
                    }
                } else {
                    tracker.AbortSubmission();
                }
            } else {
                bool expectedValid = true;
                for (u64 k = off; k < off + len; ++k) {
                    if (!bitmap[k]) {
                        expectedValid = false;
                        break;
                    }
                }
                const Result<bool> queried = tracker.IsBufferRangeValid(oracleRaw, off, len);
                H_CHECK_VAL(r, queried.IsOk() && queried.Value() == expectedValid,
                            (off << 16) | (len << 4) | (expectedValid ? 1u : 0u));
                H_CHECK(r, tracker.BeginScope(100 + step).IsOk());
                H_CHECK(r, tracker.RecordUse(MakeBufferUse(oracleRaw, off, len, PipelineStage::VertexInput,
                                                           AccessFlags::VertexBufferRead, ResourceLayout::Undefined,
                                                           false, true, false, false))
                                   .IsOk());
                const Result<void> readRes = tracker.EndScope();
                if (expectedValid) {
                    H_CHECK(r, readRes.IsOk());
                    tracker.CommitSubmission();
                } else {
                    H_ERR(r, readRes, ErrorCode::InvalidState);
                    tracker.AbortSubmission();
                }
            }
        }
        H_CHECK(r, device->DestroyBuffer(oracleBufRes.Value()).IsOk());
        H_CHECK(r, device->DestroyBuffer(bufRes.Value()).IsOk());
    }
    r.RecordAllocator(alloc);
}

void CaseUninit02TextureSubresourcesDiscardAndRollback(SuiteRunner& r) {
    TrackingAllocator alloc;
    {
        auto devRes = MakeDevice(alloc.Context());
        H_CHECK(r, devRes.IsOk());
        Unique<NullDevice> device = std::move(devRes.Value());

        const TextureUsage colorUsage = TextureUsage::ColorAttachment | TextureUsage::Sampled |
                                        TextureUsage::CopyDst | TextureUsage::CopySrc;
        auto colorRes = device->CreateTexture(MakeTexture2DDesc(16, 16, Format::RGBA8Unorm, colorUsage, 4, 2));
        auto dsRes = device->CreateTexture(MakeTexture2DDesc(
                16, 16, Format::D24UnormS8Uint, TextureUsage::DepthStencilAttachment | TextureUsage::Sampled, 1, 1));
        H_CHECK(r, colorRes.IsOk() && dsRes.IsOk());
        const u64 colorRaw = colorRes.Value().value;
        const u64 dsRaw = dsRes.Value().value;

        NormalizedTextureDesc colorNorm = device->GetTextureDesc(colorRes.Value()).Value();
        NormalizedTextureDesc dsNorm = device->GetTextureDesc(dsRes.Value()).Value();

        ResourceStateTracker tracker;
        H_CHECK(r, tracker.Initialize(alloc.Context(), 64).IsOk());
        H_CHECK(r, tracker.RegisterTexture(colorRaw, colorNorm).IsOk());
        H_CHECK(r, tracker.RegisterTexture(dsRaw, dsNorm).IsOk());

        // 1. Partial coverage write (fullCoverage=false) MUST NOT mark texture valid for read.
        H_CHECK(r, tracker.BeginScope(1).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeTextureUse(colorRaw, 0, 1, 0, 1, TextureAspect::Color,
                                                    PipelineStage::ColorAttachmentOutput,
                                                    AccessFlags::ColorAttachmentWrite, ResourceLayout::ColorAttachment,
                                                    true, false, false, false, false))
                           .IsOk());
        H_CHECK(r, tracker.EndScope().IsOk());
        tracker.CommitSubmission();
        H_CHECK(r, !tracker.Query(ResourceKind::Texture, colorRaw, 0, 0, TextureAspect::Color).Value().contentsValid);

        H_CHECK(r, tracker.BeginScope(2).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeTextureUse(colorRaw, 0, 1, 0, 1, TextureAspect::Color,
                                                    PipelineStage::FragmentShader, AccessFlags::SampledTextureRead,
                                                    ResourceLayout::ShaderReadOnly, false, true, false, false, false))
                           .IsOk());
        H_ERR(r, tracker.EndScope(), ErrorCode::InvalidState);
        tracker.AbortSubmission();

        // 2. Full-coverage write on (mip=0, layer=0) and (mip=2, layer=1) -> exact isolation.
        H_CHECK(r, tracker.BeginScope(3).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeTextureUse(colorRaw, 0, 1, 0, 1, TextureAspect::Color,
                                                    PipelineStage::Transfer, AccessFlags::TransferWrite,
                                                    ResourceLayout::CopyDst, true, false, true, true, false))
                           .IsOk());
        H_CHECK(r, tracker.RecordUse(MakeTextureUse(colorRaw, 2, 1, 1, 1, TextureAspect::Color,
                                                    PipelineStage::Transfer, AccessFlags::TransferWrite,
                                                    ResourceLayout::CopyDst, true, false, true, true, false))
                           .IsOk());
        H_CHECK(r, tracker.EndScope().IsOk());
        tracker.CommitSubmission();

        // Reading uninitialized sibling subresources or spans covering them must fail.
        const u32 badSub[4][4] = {{0, 1, 1, 1}, {1, 1, 0, 1}, {0, 2, 0, 1}, {0, 1, 0, 2}};
        for (u32 i = 0; i < 4; ++i) {
            H_CHECK(r, tracker.BeginScope(10 + i).IsOk());
            H_CHECK(r, tracker.RecordUse(MakeTextureUse(colorRaw, badSub[i][0], badSub[i][1], badSub[i][2],
                                                        badSub[i][3], TextureAspect::Color,
                                                        PipelineStage::FragmentShader, AccessFlags::SampledTextureRead,
                                                        ResourceLayout::ShaderReadOnly, false, true, false, false,
                                                        false))
                               .IsOk());
            H_ERR(r, tracker.EndScope(), ErrorCode::InvalidState);
            tracker.AbortSubmission();
        }

        // Exact initialized subresource succeeds.
        H_CHECK(r, tracker.BeginScope(15).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeTextureUse(colorRaw, 0, 1, 0, 1, TextureAspect::Color,
                                                    PipelineStage::FragmentShader, AccessFlags::SampledTextureRead,
                                                    ResourceLayout::ShaderReadOnly, false, true, false, false, false))
                           .IsOk());
        H_CHECK(r, tracker.EndScope().IsOk());
        tracker.CommitSubmission();

        // 3. DiscardContents invalidates previously readable subresource.
        H_CHECK(r, tracker.BeginScope(16).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeTextureUse(colorRaw, 0, 1, 0, 1, TextureAspect::Color,
                                                    PipelineStage::ColorAttachmentOutput,
                                                    AccessFlags::ColorAttachmentWrite, ResourceLayout::ColorAttachment,
                                                    true, false, true, false, true))
                           .IsOk());
        H_CHECK(r, tracker.EndScope().IsOk());
        tracker.CommitSubmission();
        H_CHECK(r, !tracker.Query(ResourceKind::Texture, colorRaw, 0, 0, TextureAspect::Color).Value().contentsValid);
        H_CHECK(r, tracker.BeginScope(17).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeTextureUse(colorRaw, 0, 1, 0, 1, TextureAspect::Color,
                                                    PipelineStage::FragmentShader, AccessFlags::SampledTextureRead,
                                                    ResourceLayout::ShaderReadOnly, false, true, false, false, false))
                           .IsOk());
        H_ERR(r, tracker.EndScope(), ErrorCode::InvalidState);
        tracker.AbortSubmission();

        // 4. Depth/Stencil aspect isolation on D24UnormS8Uint.
        H_CHECK(r, tracker.BeginScope(20).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeTextureUse(dsRaw, 0, 1, 0, 1, TextureAspect::Depth,
                                                    PipelineStage::DepthStencilAttachment,
                                                    AccessFlags::DepthStencilWrite,
                                                    ResourceLayout::DepthStencilAttachment, true, false, true, true,
                                                    false))
                           .IsOk());
        H_CHECK(r, tracker.EndScope().IsOk());
        tracker.CommitSubmission();

        // Depth read passes; Stencil and All reject.
        H_CHECK(r, tracker.BeginScope(21).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeTextureUse(dsRaw, 0, 1, 0, 1, TextureAspect::Depth,
                                                    PipelineStage::FragmentShader, AccessFlags::SampledTextureRead,
                                                    ResourceLayout::ShaderReadOnly, false, true, false, false, false))
                           .IsOk());
        H_CHECK(r, tracker.EndScope().IsOk());
        tracker.CommitSubmission();

        for (TextureAspect asp : {TextureAspect::Stencil, TextureAspect::All}) {
            H_CHECK(r, tracker.BeginScope(22).IsOk());
            H_CHECK(r, tracker.RecordUse(MakeTextureUse(dsRaw, 0, 1, 0, 1, asp, PipelineStage::FragmentShader,
                                                        AccessFlags::SampledTextureRead, ResourceLayout::ShaderReadOnly,
                                                        false, true, false, false, false))
                               .IsOk());
            H_ERR(r, tracker.EndScope(), ErrorCode::InvalidState);
            tracker.AbortSubmission();
        }

        // Now initialize Stencil -> All succeeds.
        H_CHECK(r, tracker.BeginScope(25).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeTextureUse(dsRaw, 0, 1, 0, 1, TextureAspect::Stencil,
                                                    PipelineStage::DepthStencilAttachment,
                                                    AccessFlags::DepthStencilWrite,
                                                    ResourceLayout::DepthStencilAttachment, true, false, true, true,
                                                    false))
                           .IsOk());
        H_CHECK(r, tracker.EndScope().IsOk());
        tracker.CommitSubmission();
        H_CHECK(r, tracker.BeginScope(26).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeTextureUse(dsRaw, 0, 1, 0, 1, TextureAspect::All,
                                                    PipelineStage::FragmentShader, AccessFlags::SampledTextureRead,
                                                    ResourceLayout::ShaderReadOnly, false, true, false, false, false))
                           .IsOk());
        H_CHECK(r, tracker.EndScope().IsOk());
        tracker.CommitSubmission();

        // 5. Integrated NullDevice submit failure rolls back candidate write.
        auto txBuf = device->CreateBuffer(MakeBufferDesc(64, BufferUsage::CopySrc | BufferUsage::CopyDst));
        auto rxBuf = device->CreateBuffer(MakeBufferDesc(64, BufferUsage::CopyDst | BufferUsage::Vertex));
        H_CHECK(r, txBuf.IsOk() && rxBuf.IsOk());
        H_CHECK(r, tracker.RegisterBuffer(rxBuf.Value().value, 64).IsOk());
        CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context()).Value());
        H_CHECK(r, enc.CopyBufferToBuffer(txBuf.Value(), 0, rxBuf.Value(), 0, 64).IsOk());
        Result<CommandBuffer> cmd = enc.Finish();
        H_CHECK(r, cmd.IsOk());

        H_CHECK(r, tracker.BeginScope(30).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeBufferUse(rxBuf.Value().value, 0, 64, PipelineStage::Transfer,
                                                   AccessFlags::TransferWrite, ResourceLayout::Undefined, true, false,
                                                   true, true))
                           .IsOk());
        H_CHECK(r, tracker.EndScope().IsOk());
        device->SimulateNextSubmitFailure(ErrorCode::InternalError);
        const Result<SubmissionToken> failedSub = device->Submit(cmd.Value());
        H_ERR(r, failedSub, ErrorCode::InternalError);
        H_CHECK(r, device->LastSubmittedToken().value == 0);
        H_CHECK(r, device->Stats().submissionsFailed == 1 && device->Stats().submissionsSucceeded == 0);
        tracker.AbortSubmission();

        // After aborted submission, rxBuf must still be unreadable!
        H_CHECK(r, tracker.BeginScope(31).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeBufferUse(rxBuf.Value().value, 0, 64, PipelineStage::VertexInput,
                                                   AccessFlags::VertexBufferRead, ResourceLayout::Undefined, false,
                                                   true, false, false))
                           .IsOk());
        H_ERR(r, tracker.EndScope(), ErrorCode::InvalidState);
        tracker.AbortSubmission();

        // Retry submit succeeds and commits validity.
        H_CHECK(r, tracker.BeginScope(32).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeBufferUse(rxBuf.Value().value, 0, 64, PipelineStage::Transfer,
                                                   AccessFlags::TransferWrite, ResourceLayout::Undefined, true, false,
                                                   true, true))
                           .IsOk());
        H_CHECK(r, tracker.EndScope().IsOk());
        const Result<SubmissionToken> okSub = device->Submit(cmd.Value());
        H_CHECK(r, okSub.IsOk() && okSub.Value().value == 1u);
        tracker.CommitSubmission();
        H_CHECK(r, tracker.IsBufferRangeValid(rxBuf.Value().value, 0, 64).Value() == true);

        // 6. Same-scope overlap hazards & malformed uses.
        H_CHECK(r, tracker.BeginScope(40).IsOk());
        H_CHECK(r, tracker.RecordUse(MakeTextureUse(colorRaw, 0, 1, 0, 1, TextureAspect::Color,
                                                    PipelineStage::ColorAttachmentOutput,
                                                    AccessFlags::ColorAttachmentWrite, ResourceLayout::ColorAttachment,
                                                    true, false, true, true, false))
                           .IsOk());
        H_ERR(r, tracker.RecordUse(MakeTextureUse(colorRaw, 0, 1, 0, 1, TextureAspect::Color,
                                                  PipelineStage::FragmentShader, AccessFlags::SampledTextureRead,
                                                  ResourceLayout::ShaderReadOnly, false, true, false, false, false)),
              ErrorCode::InvalidState);
        H_ERR(r, tracker.RecordUse(MakeTextureUse(colorRaw, 0, 1, 0, 1, TextureAspect::Color,
                                                  PipelineStage::FragmentShader, AccessFlags::SampledTextureRead,
                                                  ResourceLayout::Undefined, false, true, false, false, false)),
              ErrorCode::InvalidArgument);
        H_ERR(r, tracker.RecordUse(MakeBufferUse(rxBuf.Value().value, 0, 64, PipelineStage::None,
                                                 AccessFlags::VertexBufferRead, ResourceLayout::Undefined, false, true,
                                                 false, false)),
              ErrorCode::InvalidArgument);
        H_ERR(r, tracker.RecordUse(MakeBufferUse(rxBuf.Value().value, 0, 64, PipelineStage::Transfer,
                                                 AccessFlags::VertexBufferRead, ResourceLayout::Undefined, true, false,
                                                 false, false)),
              ErrorCode::InvalidArgument);
        H_ERR(r, tracker.RecordUse(MakeBufferUse(0xDEADBEEFu, 0, 64, PipelineStage::VertexInput,
                                                 AccessFlags::VertexBufferRead, ResourceLayout::Undefined, false, true,
                                                 false, false)),
              ErrorCode::NotFound);
        tracker.AbortSubmission();

        H_CHECK(r, device->WaitIdle().IsOk());
        H_CHECK(r, device->DestroyBuffer(txBuf.Value()).IsOk());
        H_CHECK(r, device->DestroyBuffer(rxBuf.Value()).IsOk());
        H_CHECK(r, device->DestroyTexture(colorRes.Value()).IsOk());
        H_CHECK(r, device->DestroyTexture(dsRes.Value()).IsOk());
    }
    r.RecordAllocator(alloc);
}

// ============================================================================
// DOMAIN 2: FORMAT MISMATCH & CAPABILITY GUARDS (FORMAT)
// ============================================================================

void CaseFormat01PassAndPipelineMismatchMatrix(SuiteRunner& r) {
    TrackingAllocator alloc;
    {
        auto devRes = MakeDevice(alloc.Context());
        H_CHECK(r, devRes.IsOk());
        Unique<NullDevice> device = std::move(devRes.Value());

        const ShaderModuleHandle vs = device->CreateShaderModule(MakeShaderDesc(ShaderStage::Vertex)).Value();
        const ShaderModuleHandle fs = device->CreateShaderModule(MakeShaderDesc(ShaderStage::Fragment)).Value();
        PipelineLayoutDesc emptyPL;
        const PipelineLayoutHandle pl = device->CreatePipelineLayout(emptyPL).Value();

        const Format colorFormats[6] = {
                Format::RGBA8Unorm, Format::RGBA8Srgb, Format::BGRA8Unorm,
                Format::R16Float,   Format::RGBA16Float, Format::RGB10A2Unorm,
        };
        TextureHandle colorTex[6]{};
        TextureViewHandle colorView[6]{};
        RenderPipelineHandle colorPipe[6]{};
        for (u32 i = 0; i < 6; ++i) {
            colorTex[i] = device->CreateTexture(
                                        MakeTexture2DDesc(32, 32, colorFormats[i], TextureUsage::ColorAttachment))
                                  .Value();
            colorView[i] = device->CreateTextureView(colorTex[i], TextureViewDesc{}).Value();
            ColorTargetState ct;
            ct.format = colorFormats[i];
            RenderPipelineDesc pd;
            pd.layout = pl;
            pd.vertexShader = vs;
            pd.fragmentShader = fs;
            pd.colorTargets = Span<const ColorTargetState>(&ct, 1);
            colorPipe[i] = device->CreateRenderPipeline(pd).Value();
        }

        // Full 6x6 color format compatibility matrix: only i == j succeeds.
        for (u32 passIdx = 0; passIdx < 6; ++passIdx) {
            RenderPassColorAttachment att;
            att.view = colorView[passIdx];
            att.loadOp = LoadOp::Clear;
            att.storeOp = StoreOp::Store;
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&att, 1);

            CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context()).Value());
            H_CHECK(r, enc.BeginRenderPass(pass).IsOk());
            for (u32 pipeIdx = 0; pipeIdx < 6; ++pipeIdx) {
                const u32 beforeCount = enc.CommandCount();
                const Result<void> setRes = enc.SetPipeline(colorPipe[pipeIdx]);
                if (passIdx == pipeIdx) {
                    H_CHECK(r, setRes.IsOk() && enc.CommandCount() == beforeCount + 1u);
                } else {
                    H_ERR(r, setRes, ErrorCode::InvalidArgument);
                    H_CHECK(r, enc.CommandCount() == beforeCount);
                }
            }
            H_CHECK(r, enc.EndRenderPass().IsOk());
        }

        // MRT count mismatch & swapped MRT slot order.
        ColorTargetState mrtPair[2]{};
        mrtPair[0].format = Format::RGBA8Unorm;
        mrtPair[1].format = Format::R16Float;
        RenderPipelineDesc mrtDesc;
        mrtDesc.layout = pl;
        mrtDesc.vertexShader = vs;
        mrtDesc.fragmentShader = fs;
        mrtDesc.colorTargets = Span<const ColorTargetState>(mrtPair, 2);
        const RenderPipelineHandle mrtPipe = device->CreateRenderPipeline(mrtDesc).Value();

        ColorTargetState mrtSwapped[2]{};
        mrtSwapped[0].format = Format::R16Float;
        mrtSwapped[1].format = Format::RGBA8Unorm;
        mrtDesc.colorTargets = Span<const ColorTargetState>(mrtSwapped, 2);
        const RenderPipelineHandle mrtSwappedPipe = device->CreateRenderPipeline(mrtDesc).Value();

        {
            RenderPassColorAttachment atts[2]{};
            atts[0].view = colorView[0];
            atts[1].view = colorView[3];
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(atts, 2);
            CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context()).Value());
            H_CHECK(r, enc.BeginRenderPass(pass).IsOk());
            H_ERR(r, enc.SetPipeline(colorPipe[0]), ErrorCode::InvalidArgument);     // 1 vs 2 targets
            H_ERR(r, enc.SetPipeline(mrtSwappedPipe), ErrorCode::InvalidArgument);   // swapped order
            H_CHECK(r, enc.SetPipeline(mrtPipe).IsOk());                             // exact match
            H_CHECK(r, enc.EndRenderPass().IsOk());
        }

        // Depth format mismatch, depth presence mismatch, and depth-only pass.
        const TextureHandle d32Tex =
                device->CreateTexture(MakeTexture2DDesc(32, 32, Format::D32Float, TextureUsage::DepthStencilAttachment))
                        .Value();
        const TextureHandle d24s8Tex =
                device->CreateTexture(
                              MakeTexture2DDesc(32, 32, Format::D24UnormS8Uint, TextureUsage::DepthStencilAttachment))
                        .Value();
        const TextureHandle d16Tex =
                device->CreateTexture(MakeTexture2DDesc(32, 32, Format::D16Unorm, TextureUsage::DepthStencilAttachment))
                        .Value();
        TextureViewDesc depthViewDesc;
        depthViewDesc.range.aspect = TextureAspect::Depth;
        const TextureViewHandle d32View = device->CreateTextureView(d32Tex, depthViewDesc).Value();
        const TextureViewHandle d16View = device->CreateTextureView(d16Tex, depthViewDesc).Value();
        TextureViewDesc dsAllDesc;
        dsAllDesc.range.aspect = TextureAspect::All;
        const TextureViewHandle d24s8View = device->CreateTextureView(d24s8Tex, dsAllDesc).Value();

        ColorTargetState c0;
        c0.format = Format::RGBA8Unorm;
        RenderPipelineDesc cd32Desc;
        cd32Desc.layout = pl;
        cd32Desc.vertexShader = vs;
        cd32Desc.fragmentShader = fs;
        cd32Desc.colorTargets = Span<const ColorTargetState>(&c0, 1);
        cd32Desc.depthStencil.format = Format::D32Float;
        cd32Desc.depthStencil.depthCompare = CompareOp::Less;
        cd32Desc.depthStencil.depthWriteEnabled = true;
        const RenderPipelineHandle colorD32Pipe = device->CreateRenderPipeline(cd32Desc).Value();

        RenderPipelineDesc depthOnlyD32Desc = cd32Desc;
        depthOnlyD32Desc.colorTargets = Span<const ColorTargetState>();
        const RenderPipelineHandle depthOnlyD32Pipe = device->CreateRenderPipeline(depthOnlyD32Desc).Value();

        RenderPipelineDesc depthOnlyD16Desc = depthOnlyD32Desc;
        depthOnlyD16Desc.depthStencil.format = Format::D16Unorm;
        const RenderPipelineHandle depthOnlyD16Pipe = device->CreateRenderPipeline(depthOnlyD16Desc).Value();

        {
            // Color + D24S8 pass rejects Color-only and Color+D32 pipelines.
            RenderPassColorAttachment ca;
            ca.view = colorView[0];
            RenderPassDepthStencilAttachment da;
            da.view = d24s8View;
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
            pass.depthStencil = &da;
            CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context()).Value());
            H_CHECK(r, enc.BeginRenderPass(pass).IsOk());
            H_ERR(r, enc.SetPipeline(colorPipe[0]), ErrorCode::InvalidArgument);
            H_ERR(r, enc.SetPipeline(colorD32Pipe), ErrorCode::InvalidArgument);
            H_CHECK(r, enc.EndRenderPass().IsOk());
        }
        {
            // Depth-only D32 pass accepts depthOnlyD32Pipe, rejects D16 and color pipelines.
            RenderPassDepthStencilAttachment da;
            da.view = d32View;
            RenderPassDesc pass;
            pass.depthStencil = &da;
            CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context()).Value());
            H_CHECK(r, enc.BeginRenderPass(pass).IsOk());
            H_ERR(r, enc.SetPipeline(depthOnlyD16Pipe), ErrorCode::InvalidArgument);
            H_ERR(r, enc.SetPipeline(colorD32Pipe), ErrorCode::InvalidArgument);
            H_ERR(r, enc.SetPipeline(colorPipe[0]), ErrorCode::InvalidArgument);
            H_CHECK(r, enc.SetPipeline(depthOnlyD32Pipe).IsOk());
            H_CHECK(r, enc.EndRenderPass().IsOk());
        }

        // MSAA 4x vs 1x sample count mismatch.
        const TextureHandle msaa4Tex =
                device->CreateTexture(
                              MakeTexture2DDesc(32, 32, Format::RGBA8Unorm, TextureUsage::ColorAttachment, 1, 1, 4))
                        .Value();
        const TextureViewHandle msaa4View = device->CreateTextureView(msaa4Tex, TextureViewDesc{}).Value();
        RenderPipelineDesc msaa4PipeDesc;
        msaa4PipeDesc.layout = pl;
        msaa4PipeDesc.vertexShader = vs;
        msaa4PipeDesc.fragmentShader = fs;
        msaa4PipeDesc.colorTargets = Span<const ColorTargetState>(&c0, 1);
        msaa4PipeDesc.sampleCount = 4;
        const RenderPipelineHandle msaa4Pipe = device->CreateRenderPipeline(msaa4PipeDesc).Value();

        {
            RenderPassColorAttachment ca;
            ca.view = msaa4View;
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
            CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context()).Value());
            H_CHECK(r, enc.BeginRenderPass(pass).IsOk());
            H_ERR(r, enc.SetPipeline(colorPipe[0]), ErrorCode::InvalidArgument);
            H_CHECK(r, enc.SetPipeline(msaa4Pipe).IsOk());
            H_CHECK(r, enc.EndRenderPass().IsOk());
        }
        {
            RenderPassColorAttachment ca;
            ca.view = colorView[0];
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
            CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context()).Value());
            H_CHECK(r, enc.BeginRenderPass(pass).IsOk());
            H_ERR(r, enc.SetPipeline(msaa4Pipe), ErrorCode::InvalidArgument);
            H_CHECK(r, enc.EndRenderPass().IsOk());
        }

        // Clean up all resources cleanly.
        H_CHECK(r, device->DestroyRenderPipeline(msaa4Pipe).IsOk());
        H_CHECK(r, device->DestroyTextureView(msaa4View).IsOk());
        H_CHECK(r, device->DestroyTexture(msaa4Tex).IsOk());
        H_CHECK(r, device->DestroyRenderPipeline(depthOnlyD16Pipe).IsOk());
        H_CHECK(r, device->DestroyRenderPipeline(depthOnlyD32Pipe).IsOk());
        H_CHECK(r, device->DestroyRenderPipeline(colorD32Pipe).IsOk());
        H_CHECK(r, device->DestroyTextureView(d32View).IsOk());
        H_CHECK(r, device->DestroyTextureView(d16View).IsOk());
        H_CHECK(r, device->DestroyTextureView(d24s8View).IsOk());
        H_CHECK(r, device->DestroyTexture(d32Tex).IsOk());
        H_CHECK(r, device->DestroyTexture(d16Tex).IsOk());
        H_CHECK(r, device->DestroyTexture(d24s8Tex).IsOk());
        H_CHECK(r, device->DestroyRenderPipeline(mrtPipe).IsOk());
        H_CHECK(r, device->DestroyRenderPipeline(mrtSwappedPipe).IsOk());
        for (u32 i = 0; i < 6; ++i) {
            H_CHECK(r, device->DestroyRenderPipeline(colorPipe[i]).IsOk());
            H_CHECK(r, device->DestroyTextureView(colorView[i]).IsOk());
            H_CHECK(r, device->DestroyTexture(colorTex[i]).IsOk());
        }
        H_CHECK(r, device->DestroyPipelineLayout(pl).IsOk());
        H_CHECK(r, device->DestroyShaderModule(vs).IsOk());
        H_CHECK(r, device->DestroyShaderModule(fs).IsOk());
        H_CHECK(r, device->Stats().liveResources == 0);
    }
    r.RecordAllocator(alloc);
}

void CaseFormat02DescriptorCreationAndBoundaryGuards(SuiteRunner& r) {
    TrackingAllocator alloc;
    {
        auto devRes = MakeDevice(alloc.Context());
        H_CHECK(r, devRes.IsOk());
        Unique<NullDevice> device = std::move(devRes.Value());

        const ShaderModuleHandle vs = device->CreateShaderModule(MakeShaderDesc(ShaderStage::Vertex)).Value();
        const ShaderModuleHandle fs = device->CreateShaderModule(MakeShaderDesc(ShaderStage::Fragment)).Value();
        PipelineLayoutDesc emptyPL;
        const PipelineLayoutHandle pl = device->CreatePipelineLayout(emptyPL).Value();

        // 1. RenderPipeline creation malformed format & state rejections.
        {
            RenderPipelineDesc pd;
            pd.layout = pl;
            pd.vertexShader = vs;
            pd.fragmentShader = fs;

            // Empty attachments (no color, no depth).
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::InvalidArgument);

            // Depth format in colorTargets.
            ColorTargetState ct;
            ct.format = Format::D32Float;
            pd.colorTargets = Span<const ColorTargetState>(&ct, 1);
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::InvalidArgument);

            // Unknown enum value in colorTargets.
            ct.format = static_cast<Format>(250);
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::InvalidArgument);

            // Non-renderable color formats (R32Float, R32Uint, BC1, ETC2, ASTC) in colorTargets.
            const Format nonRenderable[5] = {Format::R32Float, Format::R32Uint, Format::BC1RGBAUnorm,
                                             Format::ETC2RGB8Unorm, Format::ASTC4x4Unorm};
            for (u32 i = 0; i < 5; ++i) {
                ct.format = nonRenderable[i];
                H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::UnsupportedPlatform);
            }

            // Color format in depthStencil.format.
            ct.format = Format::RGBA8Unorm;
            pd.depthStencil.format = Format::RGBA8Unorm;
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::InvalidArgument);

            // Stencil enabled on depth-only format (D32Float / D16Unorm) rejected; D24S8 accepted.
            pd.depthStencil.format = Format::D32Float;
            pd.depthStencil.stencilEnabled = true;
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::InvalidArgument);
            pd.depthStencil.format = Format::D16Unorm;
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::InvalidArgument);
            pd.depthStencil.format = Format::D24UnormS8Uint;
            const Result<RenderPipelineHandle> okDs = device->CreateRenderPipeline(pd);
            H_CHECK(r, okDs.IsOk());
            if (okDs.IsOk()) {
                H_CHECK(r, device->DestroyRenderPipeline(okDs.Value()).IsOk());
            }

            // Depth write/compare/stencil enabled with Undefined depth format.
            pd.depthStencil = DepthStencilState{};
            pd.depthStencil.depthWriteEnabled = true;
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::InvalidArgument);
            pd.depthStencil = DepthStencilState{};
            pd.depthStencil.depthCompare = CompareOp::Less;
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::InvalidArgument);

            // Unsupported sampleCount (3, 8 for RGBA8Unorm).
            pd.depthStencil = DepthStencilState{};
            pd.sampleCount = 3;
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::UnsupportedPlatform);
            pd.sampleCount = 8;
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::UnsupportedPlatform);
            pd.sampleCount = 1;

            // Shader stage swap rejected.
            pd.vertexShader = fs;
            pd.fragmentShader = vs;
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::InvalidArgument);
            pd.vertexShader = vs;
            pd.fragmentShader = vs;
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::InvalidArgument);
            pd.fragmentShader = fs;

            // Invalid color writeMask bits > 0x0F.
            ct.writeMask = 0x10u;
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::InvalidArgument);
            ct.writeMask = 0x0Fu;

            // Invalid vertex attribute format / out-of-stride / undeclared slot.
            VertexBufferLayout vb{0, 12, false};
            VertexAttribute badFmt{0, 0, static_cast<VertexFormat>(99), 0};
            pd.vertexLayout.buffers = Span<const VertexBufferLayout>(&vb, 1);
            pd.vertexLayout.attributes = Span<const VertexAttribute>(&badFmt, 1);
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::UnsupportedPlatform);

            VertexAttribute outStride{0, 0, VertexFormat::Float32x4, 0}; // 16 > 12
            pd.vertexLayout.attributes = Span<const VertexAttribute>(&outStride, 1);
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::InvalidArgument);

            VertexAttribute missingSlot{0, 3, VertexFormat::Float32, 0};
            pd.vertexLayout.attributes = Span<const VertexAttribute>(&missingSlot, 1);
            H_ERR(r, device->CreateRenderPipeline(pd), ErrorCode::NotFound);
        }

        // 2. Texture, TextureView, Swapchain format/usage/aspect guards.
        H_ERR(r, device->CreateTexture(MakeTexture2DDesc(16, 16, Format::Undefined, TextureUsage::Sampled)),
              ErrorCode::InvalidArgument);
        H_ERR(r, device->CreateTexture(MakeTexture2DDesc(16, 16, static_cast<Format>(255), TextureUsage::Sampled)),
              ErrorCode::InvalidArgument);
        H_ERR(r, device->CreateTexture(MakeTexture2DDesc(16, 16, Format::D32Float, TextureUsage::ColorAttachment)),
              ErrorCode::UnsupportedPlatform);
        H_ERR(r, device->CreateTexture(MakeTexture2DDesc(16, 16, Format::RGBA8Unorm, TextureUsage::DepthStencilAttachment)),
              ErrorCode::UnsupportedPlatform);
        H_ERR(r, device->CreateTexture(MakeTexture2DDesc(16, 16, Format::R32Uint, TextureUsage::ColorAttachment)),
              ErrorCode::UnsupportedPlatform);
        H_ERR(r, device->CreateTexture(MakeTexture2DDesc(16, 16, Format::BC1RGBAUnorm, TextureUsage::ColorAttachment)),
              ErrorCode::UnsupportedPlatform);
        H_ERR(r, device->CreateTexture(MakeTexture2DDesc(6, 6, Format::BC1RGBAUnorm, TextureUsage::Sampled)),
              ErrorCode::InvalidArgument); // non-4x4 aligned compressed extent
        H_ERR(r, device->CreateTexture(
                         MakeTexture2DDesc(16, 16, Format::RGBA8Unorm, TextureUsage::ColorAttachment | TextureUsage::Sampled, 1, 1, 4)),
              ErrorCode::InvalidArgument); // MSAA + Sampled disallowed
        H_ERR(r, device->CreateTexture(MakeTexture2DDesc(16, 16, Format::RGBA8Unorm, TextureUsage::ColorAttachment, 2, 1, 4)),
              ErrorCode::InvalidArgument); // MSAA + mipLevels > 1 disallowed
        H_ERR(r, device->CreateTexture(MakeTexture2DDesc(16, 16, Format::D32Float, TextureUsage::Present)),
              ErrorCode::InvalidArgument);

        // TextureView aspect mismatches.
        const TextureHandle rgbaTex =
                device->CreateTexture(MakeTexture2DDesc(16, 16, Format::RGBA8Unorm,
                                                        TextureUsage::ColorAttachment | TextureUsage::CopyDst))
                        .Value();
        const TextureHandle d32Tex =
                device->CreateTexture(MakeTexture2DDesc(16, 16, Format::D32Float, TextureUsage::DepthStencilAttachment))
                        .Value();
        const TextureHandle smallRgba =
                device->CreateTexture(MakeTexture2DDesc(8, 8, Format::RGBA8Unorm, TextureUsage::ColorAttachment))
                        .Value();

        TextureViewDesc tvDesc;
        tvDesc.range.aspect = TextureAspect::Depth;
        H_ERR(r, device->CreateTextureView(rgbaTex, tvDesc), ErrorCode::InvalidArgument);
        tvDesc.range.aspect = TextureAspect::Stencil;
        H_ERR(r, device->CreateTextureView(rgbaTex, tvDesc), ErrorCode::InvalidArgument);
        H_ERR(r, device->CreateTextureView(d32Tex, tvDesc), ErrorCode::InvalidArgument); // D32 has no stencil
        tvDesc.range.aspect = TextureAspect::Color;
        H_ERR(r, device->CreateTextureView(d32Tex, tvDesc), ErrorCode::InvalidArgument);

        // Swapchain format mismatches.
        NullSurface surface(Extent2D{64, 64}, Format::BGRA8Unorm);
        SwapchainDesc swDesc;
        swDesc.surface = &surface;
        swDesc.imageCount = 2;
        swDesc.format = Format::D32Float;
        H_ERR(r, device->CreateSwapchain(swDesc), ErrorCode::InvalidArgument);
        swDesc.format = Format::BC1RGBAUnorm;
        H_ERR(r, device->CreateSwapchain(swDesc), ErrorCode::InvalidArgument);
        swDesc.format = Format::R32Float;
        H_ERR(r, device->CreateSwapchain(swDesc), ErrorCode::InvalidArgument);
        swDesc.format = Format::Undefined;
        H_ERR(r, device->CreateSwapchain(swDesc), ErrorCode::InvalidArgument);

        // 3. BeginRenderPass attachment role/extent/overlap guards.
        const TextureViewHandle rgbaView = device->CreateTextureView(rgbaTex, TextureViewDesc{}).Value();
        const TextureViewHandle smallView = device->CreateTextureView(smallRgba, TextureViewDesc{}).Value();
        TextureViewDesc d32VDesc;
        d32VDesc.range.aspect = TextureAspect::Depth;
        const TextureViewHandle d32View = device->CreateTextureView(d32Tex, d32VDesc).Value();
        const TextureHandle sampledOnly =
                device->CreateTexture(MakeTexture2DDesc(16, 16, Format::RGBA8Unorm, TextureUsage::Sampled)).Value();
        const TextureViewHandle sampledOnlyView = device->CreateTextureView(sampledOnly, TextureViewDesc{}).Value();

        {
            CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context()).Value());
            // Empty pass rejected.
            H_ERR(r, enc.BeginRenderPass(RenderPassDesc{}), ErrorCode::InvalidArgument);

            // Depth view passed as color attachment -> lacks ColorAttachment usage.
            RenderPassColorAttachment badColor;
            badColor.view = d32View;
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&badColor, 1);
            H_ERR(r, enc.BeginRenderPass(pass), ErrorCode::InvalidArgument);

            // Sampled-only view as color attachment -> lacks ColorAttachment usage.
            badColor.view = sampledOnlyView;
            H_ERR(r, enc.BeginRenderPass(pass), ErrorCode::InvalidArgument);

            // Color view as depth attachment -> lacks DepthStencilAttachment usage.
            RenderPassDepthStencilAttachment badDepth;
            badDepth.view = rgbaView;
            RenderPassDesc depthPass;
            depthPass.depthStencil = &badDepth;
            H_ERR(r, enc.BeginRenderPass(depthPass), ErrorCode::InvalidArgument);

            // Duplicate overlapping color attachment (same view twice).
            RenderPassColorAttachment dupAtts[2]{};
            dupAtts[0].view = rgbaView;
            dupAtts[1].view = rgbaView;
            RenderPassDesc dupPass;
            dupPass.colorAttachments = Span<const RenderPassColorAttachment>(dupAtts, 2);
            H_ERR(r, enc.BeginRenderPass(dupPass), ErrorCode::InvalidArgument);

            // Mismatched extent between color attachments (16x16 vs 8x8).
            RenderPassColorAttachment mismatchAtts[2]{};
            mismatchAtts[0].view = rgbaView;
            mismatchAtts[1].view = smallView;
            RenderPassDesc mismatchPass;
            mismatchPass.colorAttachments = Span<const RenderPassColorAttachment>(mismatchAtts, 2);
            H_ERR(r, enc.BeginRenderPass(mismatchPass), ErrorCode::InvalidArgument);
        }

        // 4. CopyBufferToTexture compressed alignment, bytesPerRow, overflow & SetIndexBuffer format guards.
        const TextureHandle bc1Tex =
                device->CreateTexture(
                              MakeTexture2DDesc(16, 16, Format::BC1RGBAUnorm, TextureUsage::Sampled | TextureUsage::CopyDst))
                        .Value();
        const BufferHandle copySrcBuf =
                device->CreateBuffer(MakeBufferDesc(512, BufferUsage::CopySrc | BufferUsage::Index)).Value();
        {
            CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context()).Value());
            BufferTextureCopy badAlign;
            badAlign.buffer = copySrcBuf;
            badAlign.texture = bc1Tex;
            badAlign.origin = Origin3D{2, 0, 0}; // not multiple of 4
            badAlign.extent = Extent3D{4, 4, 1};
            badAlign.bytesPerRow = 8;
            H_ERR(r, enc.CopyBufferToTexture(badAlign), ErrorCode::InvalidAlignment);

            badAlign.origin = Origin3D{0, 0, 0};
            badAlign.extent = Extent3D{6, 4, 1}; // width not multiple of 4
            H_ERR(r, enc.CopyBufferToTexture(badAlign), ErrorCode::InvalidAlignment);

            // Tight row bytes violation & multi-row missing bytesPerRow.
            BufferTextureCopy badRow;
            badRow.buffer = copySrcBuf;
            badRow.texture = rgbaTex;
            badRow.extent = Extent3D{8, 4, 1};
            badRow.bytesPerRow = 16; // tight = 32
            H_ERR(r, enc.CopyBufferToTexture(badRow), ErrorCode::InvalidArgument);
            badRow.bytesPerRow = 0;  // required when height > 1
            H_ERR(r, enc.CopyBufferToTexture(badRow), ErrorCode::InvalidArgument);
            badRow.bytesPerRow = 32;
            badRow.rowsPerImage = 2; // < height 4
            H_ERR(r, enc.CopyBufferToTexture(badRow), ErrorCode::InvalidArgument);
            badRow.rowsPerImage = 4;
            badRow.bufferOffset = UINT64_MAX - 8u; // overflow
            H_ERR(r, enc.CopyBufferToTexture(badRow), ErrorCode::SizeOverflow);

            // Valid pass for SetIndexBuffer invalid enum & alignment checks.
            RenderPassColorAttachment ca;
            ca.view = rgbaView;
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
            H_CHECK(r, enc.BeginRenderPass(pass).IsOk());
            H_ERR(r, enc.SetIndexBuffer(copySrcBuf, static_cast<IndexFormat>(99), 0), ErrorCode::UnsupportedPlatform);
            H_ERR(r, enc.SetIndexBuffer(copySrcBuf, IndexFormat::Uint16, 1), ErrorCode::InvalidAlignment);
            H_ERR(r, enc.SetIndexBuffer(copySrcBuf, IndexFormat::Uint32, 2), ErrorCode::InvalidAlignment);
            H_CHECK(r, enc.SetIndexBuffer(copySrcBuf, IndexFormat::Uint32, 4).IsOk());
            H_CHECK(r, enc.EndRenderPass().IsOk());
        }

        // 5. BindGroup usage & alignment mismatches.
        BindingLayoutEntry bgEntries[2]{};
        bgEntries[0].binding = 0;
        bgEntries[0].type = BindingType::UniformBuffer;
        bgEntries[1].binding = 1;
        bgEntries[1].type = BindingType::SampledTexture;
        BindGroupLayoutDesc bglDesc;
        bglDesc.group = 0;
        bglDesc.entries = Span<const BindingLayoutEntry>(bgEntries, 2);
        const BindGroupLayoutHandle bgl = device->CreateBindGroupLayout(bglDesc).Value();
        const BufferHandle ubo =
                device->CreateBuffer(MakeBufferDesc(512, BufferUsage::Uniform | BufferUsage::CopyDst)).Value();

        BindGroupEntry badBg[2]{};
        badBg[0] = BindGroupEntry{0, BindGroupResource::FromBuffer(copySrcBuf, 0, 64)}; // lacks Uniform
        badBg[1] = BindGroupEntry{1, BindGroupResource::FromTextureView(sampledOnlyView)};
        BindGroupDesc bgDesc;
        bgDesc.layout = bgl;
        bgDesc.entries = Span<const BindGroupEntry>(badBg, 2);
        H_ERR(r, device->CreateBindGroup(bgDesc), ErrorCode::InvalidArgument);

        // Misaligned uniform offset (4 vs minUniformBufferOffsetAlignment=256).
        badBg[0] = BindGroupEntry{0, BindGroupResource::FromBuffer(ubo, 4, 64)};
        H_ERR(r, device->CreateBindGroup(bgDesc), ErrorCode::InvalidAlignment);

        // Texture without Sampled usage bound to SampledTexture.
        badBg[0] = BindGroupEntry{0, BindGroupResource::FromBuffer(ubo, 0, 64)};
        badBg[1] = BindGroupEntry{1, BindGroupResource::FromTextureView(rgbaView)}; // rgbaTex lacks Sampled
        H_ERR(r, device->CreateBindGroup(bgDesc), ErrorCode::UnsupportedPlatform);

        // Valid combination succeeds.
        badBg[1] = BindGroupEntry{1, BindGroupResource::FromTextureView(sampledOnlyView)};
        const Result<BindGroupHandle> validBg = device->CreateBindGroup(bgDesc);
        H_CHECK(r, validBg.IsOk());

        // Cleanup.
        H_CHECK(r, device->DestroyBindGroup(validBg.Value()).IsOk());
        H_CHECK(r, device->DestroyBindGroupLayout(bgl).IsOk());
        H_CHECK(r, device->DestroyBuffer(ubo).IsOk());
        H_CHECK(r, device->DestroyBuffer(copySrcBuf).IsOk());
        H_CHECK(r, device->DestroyTexture(bc1Tex).IsOk());
        H_CHECK(r, device->DestroyTextureView(sampledOnlyView).IsOk());
        H_CHECK(r, device->DestroyTexture(sampledOnly).IsOk());
        H_CHECK(r, device->DestroyTextureView(d32View).IsOk());
        H_CHECK(r, device->DestroyTextureView(smallView).IsOk());
        H_CHECK(r, device->DestroyTextureView(rgbaView).IsOk());
        H_CHECK(r, device->DestroyTexture(d32Tex).IsOk());
        H_CHECK(r, device->DestroyTexture(smallRgba).IsOk());
        H_CHECK(r, device->DestroyTexture(rgbaTex).IsOk());
        H_CHECK(r, device->DestroyPipelineLayout(pl).IsOk());
        H_CHECK(r, device->DestroyShaderModule(vs).IsOk());
        H_CHECK(r, device->DestroyShaderModule(fs).IsOk());
        H_CHECK(r, device->Stats().liveResources == 0);
    }
    r.RecordAllocator(alloc);
}

void CaseFormat03ReadbackOverflowAndTierGuards(SuiteRunner& r) {
    // 1. GetFormatCapabilities rejects out-of-range DeviceTier and unknown Format as Unavailable.
    {
        const FormatCapabilities validCap = GetFormatCapabilities(Format::RGBA8Unorm, DeviceTier::Tier1);
        H_CHECK(r, validCap.status == CapabilityStatus::Supported && validCap.renderAttachment);
        const FormatCapabilities badTier1 =
                GetFormatCapabilities(Format::RGBA8Unorm, static_cast<DeviceTier>(4));
        const FormatCapabilities badTier2 =
                GetFormatCapabilities(Format::RGBA8Unorm, static_cast<DeviceTier>(255));
        const FormatCapabilities badFmt =
                GetFormatCapabilities(static_cast<Format>(255), DeviceTier::Tier1);
        H_CHECK(r, badTier1.status == CapabilityStatus::Unavailable && !badTier1.sampled &&
                           !badTier1.renderAttachment);
        H_CHECK(r, badTier2.status == CapabilityStatus::Unavailable && !badTier2.copySrc);
        H_CHECK(r, badFmt.status == CapabilityStatus::Unavailable);
    }

    // 2. ComputeReadbackLayout exact alignment & overflow boundaries (Round 6 fix: pre-aligned values near
    //    UINT32_MAX / UINT64_MAX succeed without spurious overflow; genuine overflows fail SizeOverflow).
    {
        ReadbackLayout layout{};

        // Basic invalid arguments: zero dims, undefined format, zero alignments.
        H_ERR(r, ComputeReadbackLayout(0, 4, Format::RGBA8Unorm, 256, 256, 0, layout), ErrorCode::InvalidArgument);
        H_ERR(r, ComputeReadbackLayout(4, 0, Format::RGBA8Unorm, 256, 256, 0, layout), ErrorCode::InvalidArgument);
        H_ERR(r, ComputeReadbackLayout(4, 4, Format::Undefined, 256, 256, 0, layout), ErrorCode::InvalidArgument);
        H_ERR(r, ComputeReadbackLayout(4, 4, Format::RGBA8Unorm, 0, 256, 0, layout), ErrorCode::InvalidArgument);
        H_ERR(r, ComputeReadbackLayout(4, 4, Format::RGBA8Unorm, 256, 0, 0, layout), ErrorCode::InvalidArgument);

        // Non-power-of-two positive alignments use exact modulo rounding (16 -> 18 for align 3; offset 1 -> 6 for align 6).
        H_CHECK(r, ComputeReadbackLayout(4, 2, Format::RGBA8Unorm, 3, 6, 1, layout).IsOk());
        H_CHECK(r, layout.tightBytesPerRow == 16u && layout.alignedBytesPerRow == 18u &&
                           layout.bufferOffset == 6u && layout.alignedTotalBytes == 34u &&
                           layout.requiredBufferBytes == 40u);

        // Pre-aligned tightRow near UINT32_MAX: 1073741760 * 4 == 4294967040 (exact multiple of 256,
        // within 255 bytes of UINT32_MAX). Must succeed cleanly!
        H_CHECK(r, ComputeReadbackLayout(1073741760u, 1u, Format::RGBA8Unorm, 256u, 16u, 0u, layout).IsOk());
        H_CHECK(r, layout.tightBytesPerRow == 4294967040u && layout.alignedBytesPerRow == 4294967040u &&
                           layout.alignedTotalBytes == 4294967040u);

        // Adding 1 pixel (4 bytes) forces padding past UINT32_MAX for rowAlignment=256 -> SizeOverflow!
        H_ERR(r, ComputeReadbackLayout(1073741761u, 1u, Format::RGBA8Unorm, 256u, 16u, 0u, layout),
              ErrorCode::SizeOverflow);
        // tightRow itself > UINT32_MAX -> SizeOverflow.
        H_ERR(r, ComputeReadbackLayout(1073741824u, 1u, Format::RGBA8Unorm, 4u, 4u, 0u, layout),
              ErrorCode::SizeOverflow);

        // Pre-aligned requestedOffset near UINT64_MAX: (UINT64_MAX - 15) == 0xFFFFFFFFFFFFFFF0 (multiple of 16).
        // 1x1 R8Unorm needs 1 byte, fits within [0xFFFFFFFFFFFFFFF0, UINT64_MAX].
        const u64 highAlignedOff = UINT64_MAX - 15u;
        H_CHECK(r, ComputeReadbackLayout(1u, 1u, Format::R8Unorm, 1u, 16u, highAlignedOff, layout).IsOk());
        H_CHECK(r, layout.bufferOffset == highAlignedOff && layout.requiredBufferBytes == highAlignedOff + 1u);

        // Unaligned requestedOffset near UINT64_MAX that requires padding past UINT64_MAX -> SizeOverflow!
        H_ERR(r, ComputeReadbackLayout(1u, 1u, Format::R8Unorm, 1u, 256u, UINT64_MAX - 15u, layout),
              ErrorCode::SizeOverflow);
        // Aligned offset fits, but adding alignedTotal/alignedPadded overflows UINT64_MAX -> SizeOverflow!
        H_ERR(r, ComputeReadbackLayout(32u, 1u, Format::R8Unorm, 1u, 16u, highAlignedOff, layout),
              ErrorCode::SizeOverflow);

        // Compressed format block rounding (BC1RGBAUnorm: 4x4 blocks, 8 bytes/block): 5x5 -> 2x2 blocks.
        H_CHECK(r, ComputeReadbackLayout(5u, 5u, Format::BC1RGBAUnorm, 256u, 16u, 1u, layout).IsOk());
        H_CHECK(r, layout.tightBytesPerRow == 16u && layout.alignedBytesPerRow == 256u &&
                           layout.tightTotalBytes == 32u && layout.alignedTotalBytes == 272u &&
                           layout.alignedPaddedBytes == 512u && layout.bufferOffset == 16u &&
                           layout.requiredBufferBytes == 288u && layout.requiredPaddedBufferBytes == 528u);
    }

    // 3. IsRectCoveredByUnion2D null/empty span and degenerate target guards.
    {
        const Rect2U target{0u, 0u, 10u, 10u};
        H_CHECK(r, !IsRectCoveredByUnion2D(Span<const Rect2U>(nullptr, 4u), target));
        H_CHECK(r, !IsRectCoveredByUnion2D(Span<const Rect2U>(), target));
        const Rect2U cover[2] = {{0u, 0u, 5u, 10u}, {5u, 0u, 10u, 10u}};
        H_CHECK(r, IsRectCoveredByUnion2D(Span<const Rect2U>(cover, 2u), target));
        H_CHECK(r, !IsRectCoveredByUnion2D(Span<const Rect2U>(cover, 2u), Rect2U{5u, 0u, 5u, 10u}));
        H_CHECK(r, !IsRectCoveredByUnion2D(Span<const Rect2U>(cover, 2u), Rect2U{8u, 0u, 2u, 10u}));
    }
}

// ============================================================================
// DOMAIN 3: DESTROYED, STALE, ANTI-ABA, CROSS-DEVICE & DEPENDENCY HANDLES
// ============================================================================

void CaseHandle01AllElevenKindsAndDependencyGuards(SuiteRunner& r) {
    TrackingAllocator alloc;
    {
        auto devRes = MakeDevice(alloc.Context());
        H_CHECK(r, devRes.IsOk());
        Unique<NullDevice> device = std::move(devRes.Value());

        // Create a complete dependency DAG covering all 11 ResourceKind types.
        const BufferHandle buf =
                device->CreateBuffer(MakeBufferDesc(256, BufferUsage::Uniform | BufferUsage::CopyDst)).Value();
        const TextureHandle tex =
                device->CreateTexture(
                              MakeTexture2DDesc(16, 16, Format::RGBA8Unorm,
                                                TextureUsage::ColorAttachment | TextureUsage::Sampled))
                        .Value();
        const TextureViewHandle view = device->CreateTextureView(tex, TextureViewDesc{}).Value();
        const SamplerHandle sampler = device->CreateSampler(SamplerDesc{}).Value();
        const ShaderModuleHandle vs = device->CreateShaderModule(MakeShaderDesc(ShaderStage::Vertex)).Value();
        const ShaderModuleHandle fs = device->CreateShaderModule(MakeShaderDesc(ShaderStage::Fragment)).Value();

        BindingLayoutEntry layoutEntries[3] = {
                {0, BindingType::UniformBuffer, ShaderStage::Vertex, 1},
                {1, BindingType::SampledTexture, ShaderStage::Fragment, 1},
                {2, BindingType::Sampler, ShaderStage::Fragment, 1},
        };
        BindGroupLayoutDesc bglDesc;
        bglDesc.group = 0;
        bglDesc.entries = Span<const BindingLayoutEntry>(layoutEntries, 3);
        const BindGroupLayoutHandle bgl = device->CreateBindGroupLayout(bglDesc).Value();

        BindGroupEntry bgEntries[3] = {
                {0, BindGroupResource::FromBuffer(buf, 0, 64)},
                {1, BindGroupResource::FromTextureView(view)},
                {2, BindGroupResource::FromSampler(sampler)},
        };
        BindGroupDesc bgDesc;
        bgDesc.layout = bgl;
        bgDesc.entries = Span<const BindGroupEntry>(bgEntries, 3);
        const BindGroupHandle bg = device->CreateBindGroup(bgDesc).Value();

        const BindGroupLayoutHandle bglList[1] = {bgl};
        PipelineLayoutDesc plDesc;
        plDesc.layouts = Span<const BindGroupLayoutHandle>(bglList, 1);
        const PipelineLayoutHandle pl = device->CreatePipelineLayout(plDesc).Value();

        ColorTargetState ct;
        ct.format = Format::RGBA8Unorm;
        RenderPipelineDesc rpDesc;
        rpDesc.layout = pl;
        rpDesc.vertexShader = vs;
        rpDesc.fragmentShader = fs;
        rpDesc.colorTargets = Span<const ColorTargetState>(&ct, 1);
        const RenderPipelineHandle rp = device->CreateRenderPipeline(rpDesc).Value();

        const FenceHandle fence = device->CreateFence(7).Value();
        NullSurface surface(Extent2D{32, 32}, Format::BGRA8Unorm);
        SwapchainDesc swDesc;
        swDesc.surface = &surface;
        swDesc.format = Format::BGRA8Unorm;
        swDesc.imageCount = 2;
        const SwapchainHandle sw = device->CreateSwapchain(swDesc).Value();

        // 1. Live-dependency protection: parents MUST NOT be destroyed while children live.
        H_ERR(r, device->DestroyBuffer(buf), ErrorCode::InvalidState);
        H_ERR(r, device->DestroyTexture(tex), ErrorCode::InvalidState);
        H_ERR(r, device->DestroyTextureView(view), ErrorCode::InvalidState);
        H_ERR(r, device->DestroySampler(sampler), ErrorCode::InvalidState);
        H_ERR(r, device->DestroyBindGroupLayout(bgl), ErrorCode::InvalidState);
        H_ERR(r, device->DestroyShaderModule(vs), ErrorCode::InvalidState);
        H_ERR(r, device->DestroyShaderModule(fs), ErrorCode::InvalidState);
        H_ERR(r, device->DestroyPipelineLayout(pl), ErrorCode::InvalidState);

        // Swapchain cannot be destroyed while image is acquired.
        const Result<SwapchainImage> acq = device->AcquireNextImage(sw);
        H_CHECK(r, acq.IsOk());
        H_ERR(r, device->DestroySwapchain(sw), ErrorCode::InvalidState);
        const Result<SubmissionToken> tok = SubmitEmpty(*device, alloc.Context());
        H_CHECK(r, tok.IsOk());
        H_CHECK(r, device->Present(sw, acq.Value(), tok.Value()).IsOk());
        H_CHECK(r, device->WaitIdle().IsOk());

        // 2. Tear down in valid leaf-to-root order and verify double-destroy + post-destroy queries.
        H_CHECK(r, device->DestroySwapchain(sw).IsOk());
        H_ERR(r, device->DestroySwapchain(sw), ErrorCode::InvalidHandle);
        H_ERR(r, device->DestroyResource(ResourceKind::Swapchain, sw.value), ErrorCode::InvalidHandle);
        H_ERR(r, device->AcquireNextImage(sw), ErrorCode::InvalidHandle);
        H_ERR(r, device->ReconfigureSwapchain(sw, 64, 64), ErrorCode::InvalidHandle);

        H_CHECK(r, device->DestroyFence(fence).IsOk());
        H_ERR(r, device->DestroyFence(fence), ErrorCode::InvalidHandle);
        H_ERR(r, device->GetFenceValue(fence), ErrorCode::InvalidHandle);

        H_CHECK(r, device->DestroyRenderPipeline(rp).IsOk());
        H_ERR(r, device->DestroyRenderPipeline(rp), ErrorCode::InvalidHandle);
        H_ERR(r, device->GetRenderPipelineInfo(rp), ErrorCode::InvalidHandle);

        // PipelineLayout and Shaders now unblocked; BGL still blocked by BG.
        H_CHECK(r, device->DestroyPipelineLayout(pl).IsOk());
        H_ERR(r, device->DestroyPipelineLayout(pl), ErrorCode::InvalidHandle);
        H_ERR(r, device->GetPipelineLayoutGroupCount(pl), ErrorCode::InvalidHandle);
        H_ERR(r, device->GetPipelineLayoutGroup(pl, 0), ErrorCode::InvalidHandle);

        H_CHECK(r, device->DestroyShaderModule(vs).IsOk());
        H_CHECK(r, device->DestroyShaderModule(fs).IsOk());
        H_ERR(r, device->DestroyShaderModule(vs), ErrorCode::InvalidHandle);
        H_ERR(r, device->GetShaderStage(vs), ErrorCode::InvalidHandle);

        H_ERR(r, device->DestroyBindGroupLayout(bgl), ErrorCode::InvalidState); // still used by bg
        H_CHECK(r, device->DestroyBindGroup(bg).IsOk());
        H_ERR(r, device->DestroyBindGroup(bg), ErrorCode::InvalidHandle);
        H_ERR(r, device->GetBindGroupLayoutHandle(bg), ErrorCode::InvalidHandle);
        H_ERR(r, device->GetBindGroupGroup(bg), ErrorCode::InvalidHandle);
        H_ERR(r, device->GetBindGroupEntries(bg), ErrorCode::InvalidHandle);

        H_CHECK(r, device->DestroyBindGroupLayout(bgl).IsOk());
        H_ERR(r, device->DestroyBindGroupLayout(bgl), ErrorCode::InvalidHandle);

        H_CHECK(r, device->DestroySampler(sampler).IsOk());
        H_ERR(r, device->DestroySampler(sampler), ErrorCode::InvalidHandle);

        H_ERR(r, device->DestroyTexture(tex), ErrorCode::InvalidState); // still used by view
        H_CHECK(r, device->DestroyTextureView(view).IsOk());
        H_ERR(r, device->DestroyTextureView(view), ErrorCode::InvalidHandle);
        H_ERR(r, device->GetTextureViewTexture(view), ErrorCode::InvalidHandle);
        H_ERR(r, device->GetTextureViewDesc(view), ErrorCode::InvalidHandle);

        H_CHECK(r, device->DestroyTexture(tex).IsOk());
        H_ERR(r, device->DestroyTexture(tex), ErrorCode::InvalidHandle);
        H_ERR(r, device->GetTextureDesc(tex), ErrorCode::InvalidHandle);

        H_CHECK(r, device->DestroyBuffer(buf).IsOk());
        H_ERR(r, device->DestroyBuffer(buf), ErrorCode::InvalidHandle);
        H_ERR(r, device->GetBufferDesc(buf), ErrorCode::InvalidHandle);
        const u8 bytes[4] = {1, 2, 3, 4};
        H_ERR(r, device->WriteBuffer(buf, 0, Span<const u8>(bytes, 4)), ErrorCode::InvalidHandle);

        // FirstError is latched by BeginDestroy::OnDeviceError on the first stale
        // BeginDestroy target (Fence; DestroySwapchain returns InvalidHandle in its
        // pre-BeginDestroy Find check) and is never overwritten by subsequent errors.
        H_CHECK(r, device->FirstError() == ErrorCode::InvalidHandle);
        H_CHECK(r, StringView(device->FirstErrorOperation()) == StringView("Fence"));
        H_CHECK(r, device->Stats().liveResources == 0);
        H_CHECK(r, device->Stats().resourcesCreated == device->Stats().resourcesDestroyed);
    }
    r.RecordAllocator(alloc);
}

void CaseHandle02AntiAbaCrossDeviceAndMidFlightDestroy(SuiteRunner& r) {
    TrackingAllocator alloc;
    {
        auto devARes = MakeDevice(alloc.Context());
        auto devBRes = MakeDevice(alloc.Context());
        H_CHECK(r, devARes.IsOk() && devBRes.IsOk());
        Unique<NullDevice> devA = std::move(devARes.Value());
        Unique<NullDevice> devB = std::move(devBRes.Value());
        H_CHECK(r, devA->GetEpoch() != devB->GetEpoch());

        // 1. Rapid slot reuse & generation cycling (64 cycles): every old generation rejected.
        BufferHandle history[64]{};
        for (u32 i = 0; i < 64; ++i) {
            const Result<BufferHandle> h =
                    devA->CreateBuffer(MakeBufferDesc(32 + i * 4u, BufferUsage::Vertex | BufferUsage::CopyDst));
            H_CHECK(r, h.IsOk());
            history[i] = h.Value();
            H_CHECK(r, history[i].Index() == 0u);
            H_CHECK(r, history[i].Generation() == i + 1u);
            H_CHECK(r, devA->DestroyBuffer(history[i]).IsOk());
        }
        const BufferHandle liveGen65 =
                devA->CreateBuffer(MakeBufferDesc(128, BufferUsage::Vertex | BufferUsage::CopyDst | BufferUsage::CopySrc))
                        .Value();
        H_CHECK(r, liveGen65.Index() == 0u && liveGen65.Generation() == 65u);
        for (u32 i = 0; i < 64; ++i) {
            H_ERR(r, devA->GetBufferDesc(history[i]), ErrorCode::InvalidHandle);
            H_ERR(r, devA->DestroyBuffer(history[i]), ErrorCode::InvalidHandle);
        }
        // Forged handles: zero, generation 0, out-of-range slot, flipped bit, wrong ResourceKind.
        H_ERR(r, devA->GetBufferDesc(BufferHandle(0)), ErrorCode::InvalidHandle);
        H_ERR(r, devA->GetBufferDesc(BufferHandle(static_cast<u64>(devA->GetEpoch()) << kHandleEpochShift)),
              ErrorCode::InvalidHandle); // gen=0
        H_ERR(r, devA->GetBufferDesc(MakeHandle<BufferTag>(devA->GetEpoch(), 99999u, 1u)), ErrorCode::InvalidHandle);
        H_ERR(r, devA->DestroyResource(ResourceKind::Texture, liveGen65.value), ErrorCode::InvalidHandle);
        H_ERR(r, devA->DestroyResource(static_cast<ResourceKind>(200), liveGen65.value), ErrorCode::InvalidArgument);
        // Live gen 65 handle remains completely intact.
        H_CHECK(r, devA->GetBufferDesc(liveGen65).IsOk() && devA->GetBufferDesc(liveGen65).Value().size == 128u);

        // 2. Cross-device epoch isolation (devA handles passed into devB -> CrossContext).
        const TextureHandle texA =
                devA->CreateTexture(
                            MakeTexture2DDesc(16, 16, Format::RGBA8Unorm,
                                              TextureUsage::ColorAttachment | TextureUsage::Sampled | TextureUsage::CopyDst))
                        .Value();
        const TextureViewHandle viewA = devA->CreateTextureView(texA, TextureViewDesc{}).Value();
        const SamplerHandle sampA = devA->CreateSampler(SamplerDesc{}).Value();
        const ShaderModuleHandle vsA = devA->CreateShaderModule(MakeShaderDesc(ShaderStage::Vertex)).Value();
        const ShaderModuleHandle fsA = devA->CreateShaderModule(MakeShaderDesc(ShaderStage::Fragment)).Value();
        const BindGroupLayoutHandle bglA = devA->CreateBindGroupLayout(BindGroupLayoutDesc{}).Value();
        BindGroupDesc bgADesc;
        bgADesc.layout = bglA;
        const BindGroupHandle bgA = devA->CreateBindGroup(bgADesc).Value();
        const BindGroupLayoutHandle bglAList[1] = {bglA};
        PipelineLayoutDesc plADesc;
        plADesc.layouts = Span<const BindGroupLayoutHandle>(bglAList, 1);
        const PipelineLayoutHandle plA = devA->CreatePipelineLayout(plADesc).Value();
        ColorTargetState ct;
        ct.format = Format::RGBA8Unorm;
        RenderPipelineDesc rpADesc;
        rpADesc.layout = plA;
        rpADesc.vertexShader = vsA;
        rpADesc.fragmentShader = fsA;
        rpADesc.colorTargets = Span<const ColorTargetState>(&ct, 1);
        const RenderPipelineHandle rpA = devA->CreateRenderPipeline(rpADesc).Value();
        const FenceHandle fenceA = devA->CreateFence(1).Value();

        const u8 payload[4] = {9, 8, 7, 6};
        H_ERR(r, devB->GetBufferDesc(liveGen65), ErrorCode::CrossContext);
        H_ERR(r, devB->WriteBuffer(liveGen65, 0, Span<const u8>(payload, 4)), ErrorCode::CrossContext);
        H_ERR(r, devB->DestroyBuffer(liveGen65), ErrorCode::CrossContext);
        H_ERR(r, devB->CreateTextureView(texA, TextureViewDesc{}), ErrorCode::CrossContext);
        H_ERR(r, devB->GetTextureDesc(texA), ErrorCode::CrossContext);
        H_ERR(r, devB->GetTextureViewTexture(viewA), ErrorCode::CrossContext);
        H_ERR(r, devB->DestroySampler(sampA), ErrorCode::CrossContext);
        H_ERR(r, devB->GetShaderStage(vsA), ErrorCode::CrossContext);
        H_ERR(r, devB->GetBindGroupGroup(bgA), ErrorCode::CrossContext);
        H_ERR(r, devB->GetPipelineLayoutGroupCount(plA), ErrorCode::CrossContext);
        H_ERR(r, devB->GetRenderPipelineInfo(rpA), ErrorCode::CrossContext);
        H_ERR(r, devB->GetFenceValue(fenceA), ErrorCode::CrossContext);

        // CommandBuffer recorded on devA MUST fail when submitted to devB (CrossContext).
        {
            CommandEncoder encA = std::move(MakeEncoder(*devA, alloc.Context()).Value());
            RenderPassColorAttachment ca;
            ca.view = viewA;
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
            H_CHECK(r, encA.BeginRenderPass(pass).IsOk());
            H_CHECK(r, encA.SetPipeline(rpA).IsOk());
            H_CHECK(r, encA.SetBindGroup(0, bgA).IsOk());
            H_CHECK(r, encA.Draw(3, 1, 0, 0).IsOk());
            H_CHECK(r, encA.EndRenderPass().IsOk());
            Result<CommandBuffer> cmdA = encA.Finish();
            H_CHECK(r, cmdA.IsOk());
            H_ERR(r, devB->Submit(cmdA.Value()), ErrorCode::CrossContext);
            H_CHECK(r, devB->LastSubmittedToken().value == 0);
            H_CHECK(r, devB->Stats().submissionsFailed == 1 && devB->Stats().submissionsSucceeded == 0);
        }

        // 3. Mid-flight destruction: sealed CommandBuffer referencing destroyed resource MUST fail Submit.
        {
            const BufferHandle tmpBuf =
                    devA->CreateBuffer(MakeBufferDesc(64, BufferUsage::CopySrc | BufferUsage::CopyDst)).Value();
            const TextureHandle tmpTex =
                    devA->CreateTexture(MakeTexture2DDesc(16, 16, Format::RGBA8Unorm, TextureUsage::ColorAttachment))
                            .Value();
            const TextureViewHandle tmpView = devA->CreateTextureView(tmpTex, TextureViewDesc{}).Value();
            const BindGroupHandle tmpBg = devA->CreateBindGroup(bgADesc).Value();
            const RenderPipelineHandle tmpPipe = devA->CreateRenderPipeline(rpADesc).Value();

            // Case 3a: Destroy RenderPipeline after Finish() before Submit().
            CommandEncoder ePipe = std::move(MakeEncoder(*devA, alloc.Context()).Value());
            RenderPassColorAttachment ca;
            ca.view = viewA;
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
            H_CHECK(r, ePipe.BeginRenderPass(pass).IsOk());
            H_CHECK(r, ePipe.SetPipeline(tmpPipe).IsOk());
            H_CHECK(r, ePipe.SetBindGroup(0, bgA).IsOk());
            H_CHECK(r, ePipe.Draw(3, 1, 0, 0).IsOk());
            H_CHECK(r, ePipe.EndRenderPass().IsOk());
            CommandBuffer cmdPipe = std::move(ePipe.Finish().Value());
            H_CHECK(r, devA->DestroyRenderPipeline(tmpPipe).IsOk());
            H_ERR(r, devA->Submit(cmdPipe), ErrorCode::InvalidHandle);

            // Case 3b: Destroy BindGroup after Finish() before Submit().
            CommandEncoder eBg = std::move(MakeEncoder(*devA, alloc.Context()).Value());
            H_CHECK(r, eBg.BeginRenderPass(pass).IsOk());
            H_CHECK(r, eBg.SetPipeline(rpA).IsOk());
            H_CHECK(r, eBg.SetBindGroup(0, tmpBg).IsOk());
            H_CHECK(r, eBg.Draw(3, 1, 0, 0).IsOk());
            H_CHECK(r, eBg.EndRenderPass().IsOk());
            CommandBuffer cmdBg = std::move(eBg.Finish().Value());
            H_CHECK(r, devA->DestroyBindGroup(tmpBg).IsOk());
            H_ERR(r, devA->Submit(cmdBg), ErrorCode::InvalidHandle);

            // Case 3c: Destroy TextureView after Finish() before Submit().
            CommandEncoder eView = std::move(MakeEncoder(*devA, alloc.Context()).Value());
            RenderPassColorAttachment tmpCa;
            tmpCa.view = tmpView;
            RenderPassDesc tmpPass;
            tmpPass.colorAttachments = Span<const RenderPassColorAttachment>(&tmpCa, 1);
            H_CHECK(r, eView.BeginRenderPass(tmpPass).IsOk());
            H_CHECK(r, eView.EndRenderPass().IsOk());
            CommandBuffer cmdView = std::move(eView.Finish().Value());
            H_CHECK(r, devA->DestroyTextureView(tmpView).IsOk());
            H_ERR(r, devA->Submit(cmdView), ErrorCode::InvalidHandle);

            // Case 3d: Destroy Buffer referenced by Barrier after Finish() before Submit().
            CommandEncoder eBar = std::move(MakeEncoder(*devA, alloc.Context()).Value());
            Barrier bar;
            bar.kind = ResourceKind::Buffer;
            bar.handle = tmpBuf.value;
            bar.bufferOffset = 0;
            bar.bufferSize = 64;
            bar.srcStageMask = PipelineStage::Transfer;
            bar.srcAccessMask = AccessFlags::TransferWrite;
            bar.dstStageMask = PipelineStage::VertexInput;
            bar.dstAccessMask = AccessFlags::VertexBufferRead;
            H_CHECK(r, eBar.RecordBarriers(Span<const Barrier>(&bar, 1)).IsOk());
            CommandBuffer cmdBar = std::move(eBar.Finish().Value());
            H_CHECK(r, devA->DestroyBuffer(tmpBuf).IsOk());
            H_ERR(r, devA->Submit(cmdBar), ErrorCode::InvalidHandle);

            // Case 3e: Destroy Texture referenced by Barrier after Finish() before Submit().
            CommandEncoder eTexBar = std::move(MakeEncoder(*devA, alloc.Context()).Value());
            Barrier tbar;
            tbar.kind = ResourceKind::Texture;
            tbar.handle = tmpTex.value;
            tbar.oldLayout = ResourceLayout::Undefined;
            tbar.newLayout = ResourceLayout::ColorAttachment;
            tbar.srcStageMask = PipelineStage::TopOfPipe;
            tbar.dstStageMask = PipelineStage::ColorAttachmentOutput;
            tbar.dstAccessMask = AccessFlags::ColorAttachmentWrite;
            H_CHECK(r, eTexBar.RecordBarriers(Span<const Barrier>(&tbar, 1)).IsOk());
            CommandBuffer cmdTexBar = std::move(eTexBar.Finish().Value());
            H_CHECK(r, devA->DestroyTexture(tmpTex).IsOk());
            H_ERR(r, devA->Submit(cmdTexBar), ErrorCode::InvalidHandle);

            // Case 3f: Destroy pipeline / bind group mid-pass AFTER SetPipeline/SetBindGroup BEFORE Draw.
            const RenderPipelineHandle midPipe = devA->CreateRenderPipeline(rpADesc).Value();
            CommandEncoder eMid = std::move(MakeEncoder(*devA, alloc.Context()).Value());
            H_CHECK(r, eMid.BeginRenderPass(pass).IsOk());
            H_CHECK(r, eMid.SetPipeline(midPipe).IsOk());
            H_CHECK(r, eMid.SetBindGroup(0, bgA).IsOk());
            H_CHECK(r, devA->DestroyRenderPipeline(midPipe).IsOk());
            H_ERR(r, eMid.Draw(3, 1, 0, 0), ErrorCode::InvalidHandle);
            H_CHECK(r, eMid.EndRenderPass().IsOk());
        }

        // 4. Device-lost lockout across all operations.
        const Result<SubmissionToken> validTok = SubmitEmpty(*devA, alloc.Context());
        H_CHECK(r, validTok.IsOk());
        H_CHECK(r, devA->WaitIdle().IsOk());
        H_CHECK(r, devA->IsComplete(validTok.Value()) == true);

        devA->SimulateDeviceLost(ErrorCode::DeviceLost);
        H_CHECK(r, devA->IsLost() && devA->LostReason() == ErrorCode::DeviceLost);
        H_CHECK(r, devA->IsComplete(validTok.Value()) == false);
        H_ERR(r, devA->CreateBuffer(MakeBufferDesc(16, BufferUsage::Vertex)), ErrorCode::DeviceLost);
        H_ERR(r, devA->WriteBuffer(liveGen65, 0, Span<const u8>(payload, 4)), ErrorCode::DeviceLost);
        H_ERR(r, devA->DestroyBuffer(liveGen65), ErrorCode::DeviceLost);
        H_ERR(r, devA->WaitIdle(), ErrorCode::DeviceLost);
        H_ERR(r, SubmitEmpty(*devA, alloc.Context()), ErrorCode::DeviceLost);
    }
    r.RecordAllocator(alloc);
}

// ============================================================================
// DOMAIN 4: DEFERRED RECLAIM & FENCE-GATED LIFETIME GUARDS (DEFER)
// ============================================================================

void CaseDefer01MultiSubmissionFifoAndSlotReuse(SuiteRunner& r) {
    TrackingAllocator alloc;
    {
        auto devRes = MakeDevice(alloc.Context());
        H_CHECK(r, devRes.IsOk());
        Unique<NullDevice> device = std::move(devRes.Value());

        const BufferHandle r1a = device->CreateBuffer(MakeBufferDesc(16, BufferUsage::Vertex)).Value();
        const BufferHandle r1b = device->CreateBuffer(MakeBufferDesc(32, BufferUsage::Vertex)).Value();
        const BufferHandle r2a = device->CreateBuffer(MakeBufferDesc(48, BufferUsage::Vertex)).Value();
        const BufferHandle r2b = device->CreateBuffer(MakeBufferDesc(64, BufferUsage::Vertex)).Value();
        const BufferHandle r3a = device->CreateBuffer(MakeBufferDesc(80, BufferUsage::Vertex)).Value();

        const SubmissionToken t1 = SubmitEmpty(*device, alloc.Context()).Value();
        H_CHECK(r, t1.value == 1u);
        H_CHECK(r, device->DestroyBuffer(r1a).IsOk());
        H_CHECK(r, device->DestroyBuffer(r1b).IsOk());

        const SubmissionToken t2 = SubmitEmpty(*device, alloc.Context()).Value();
        H_CHECK(r, t2.value == 2u);
        H_CHECK(r, device->DestroyBuffer(r2a).IsOk());
        H_CHECK(r, device->DestroyBuffer(r2b).IsOk());

        const SubmissionToken t3 = SubmitEmpty(*device, alloc.Context()).Value();
        H_CHECK(r, t3.value == 3u);
        H_CHECK(r, device->DestroyBuffer(r3a).IsOk());

        // Immediately after Destroy*, table live count is 0, stale handles reject,
        // but backend objects remain alive (pending deferred = 5, resourcesDestroyed = 0).
        H_CHECK(r, device->LiveBufferCount() == 0u);
        H_CHECK(r, device->PendingDeferredCount() == 5u);
        H_CHECK(r, device->Stats().resourcesDestroyed == 0u);
        H_CHECK(r, device->Stats().liveResources == 5u);
        H_ERR(r, device->GetBufferDesc(r1a), ErrorCode::InvalidHandle);
        H_ERR(r, device->DestroyBuffer(r1a), ErrorCode::InvalidHandle);

        // Poll / CollectGarbage before any completion reclaims 0 objects.
        device->Poll();
        device->CollectGarbage();
        H_CHECK(r, device->PendingDeferredCount() == 5u && device->Stats().resourcesDestroyed == 0u);

        // Slot reuse WHILE r1a (slot 0, gen 1) is still pending deferred deletion!
        const BufferHandle reused = device->CreateBuffer(MakeBufferDesc(128, BufferUsage::Vertex)).Value();
        H_CHECK(r, reused.Index() == r1a.Index() && reused.Generation() == r1a.Generation() + 1u);
        H_CHECK(r, device->LiveBufferCount() == 1u);
        H_CHECK(r, device->Stats().liveResources == 6u);

        // Complete T1 -> ONLY r1a and r1b reclaimed in FIFO order; reused handle stays alive!
        device->CompleteSubmissionsUpTo(t1.value);
        H_CHECK(r, device->IsComplete(t1) && !device->IsComplete(t2) && !device->IsComplete(t3));
        H_CHECK(r, device->PendingDeferredCount() == 3u);
        H_CHECK(r, device->Stats().resourcesDestroyed == 2u);
        H_CHECK(r, device->LiveBufferCount() == 1u);
        H_CHECK(r, device->GetBufferDesc(reused).IsOk() && device->GetBufferDesc(reused).Value().size == 128u);
        H_CHECK(r, CountDestroyAuditMatches(*device, ResourceKind::Buffer, reused.value) == 0u);

        const i64 idx1a = FindDestroyAuditIndex(*device, ResourceKind::Buffer, r1a.value);
        const i64 idx1b = FindDestroyAuditIndex(*device, ResourceKind::Buffer, r1b.value);
        H_CHECK(r, idx1a >= 0 && idx1b >= 0 && idx1a < idx1b);
        H_CHECK(r, FindDestroyAuditIndex(*device, ResourceKind::Buffer, r2a.value) == -1);

        // Complete T2 -> r2a, r2b reclaimed in FIFO order.
        device->CompleteSubmissionsUpTo(t2.value);
        H_CHECK(r, device->IsComplete(t2) && !device->IsComplete(t3));
        H_CHECK(r, device->PendingDeferredCount() == 1u);
        H_CHECK(r, device->Stats().resourcesDestroyed == 4u);
        const i64 idx2a = FindDestroyAuditIndex(*device, ResourceKind::Buffer, r2a.value);
        const i64 idx2b = FindDestroyAuditIndex(*device, ResourceKind::Buffer, r2b.value);
        H_CHECK(r, idx2a > idx1b && idx2a < idx2b);
        H_CHECK(r, FindDestroyAuditIndex(*device, ResourceKind::Buffer, r3a.value) == -1);

        // Complete beyond T3 clamps to T3 and reclaims r3a.
        device->CompleteSubmissionsUpTo(t3.value + 999u);
        H_CHECK(r, device->CompletedSubmissionValue() == t3.value);
        H_CHECK(r, device->IsComplete(t3));
        H_CHECK(r, device->PendingDeferredCount() == 0u);
        H_CHECK(r, device->Stats().resourcesDestroyed == 5u);
        const i64 idx3a = FindDestroyAuditIndex(*device, ResourceKind::Buffer, r3a.value);
        H_CHECK(r, idx3a > idx2b);

        // Now destroy the reused gen-2 handle (no in-flight submissions -> immediate destroy).
        H_CHECK(r, device->DestroyBuffer(reused).IsOk());
        H_CHECK(r, device->PendingDeferredCount() == 0u);
        H_CHECK(r, CountDestroyAuditMatches(*device, ResourceKind::Buffer, reused.value) == 1u);
        H_CHECK(r, device->Stats().resourcesCreated == device->Stats().resourcesDestroyed);
        H_CHECK(r, device->Stats().liveResources == 0u);
    }
    r.RecordAllocator(alloc);
}

struct QueueCallbackLog {
    u64 ids[32]{};
    u32 count = 0;
};

void RecordQueueDestroy(void* ctx, const DeletionRecord& rec) noexcept {
    QueueCallbackLog* log = static_cast<QueueCallbackLog*>(ctx);
    if (log->count < 32u) {
        log->ids[log->count++] = rec.id;
    }
}

void CaseDefer02QueueBoundsCompactionSaturationAndUploadRing(SuiteRunner& r) {
    TrackingAllocator alloc;
    {
        // 1. Direct DeferredDeletionQueue boundary, epoch isolation, compaction & DestroyAll idempotence.
        DeferredDeletionQueue q;
        H_ERR(r, q.Initialize(AllocatorContext{}, 8), ErrorCode::InvalidArgument);
        H_ERR(r, q.Initialize(alloc.Context(), 0), ErrorCode::InvalidArgument);
        H_CHECK(r, q.Initialize(alloc.Context(), 8).IsOk());

        SubmissionToken tokE1{1, 1};
        SubmissionToken tokE2{2, 1};
        SubmissionToken wrongEpoch{999, 2};

        H_ERR(r, q.Enqueue(0, ResourceKind::Buffer, 1, 1, tokE1), ErrorCode::InvalidArgument);
        for (u64 i = 1; i <= 8; ++i) {
            const SubmissionToken tok = i <= 4 ? tokE1 : tokE2;
            H_CHECK(r, q.Enqueue(i, ResourceKind::Buffer, 100 + i, i, tok).IsOk());
        }
        // Duplicate active id & full queue both rejected cleanly.
        H_ERR(r, q.Enqueue(3, ResourceKind::Buffer, 103, 3, tokE1), ErrorCode::AlreadyExists);
        H_ERR(r, q.Enqueue(9, ResourceKind::Buffer, 109, 9, tokE1), ErrorCode::OutOfCapacity);
        H_CHECK(r, q.PendingCount() == 8u);

        // Wrong epoch token MUST NOT reclaim anything!
        QueueCallbackLog log;
        H_CHECK(r, q.CollectCompleted(wrongEpoch, &RecordQueueDestroy, &log) == 0u);
        H_CHECK(r, q.PendingCount() == 8u && log.count == 0u);

        // Collect first 4 (retireAfter=1, epoch=1).
        H_CHECK(r, q.CollectCompleted(tokE1, &RecordQueueDestroy, &log) == 4u);
        H_CHECK(r, q.PendingCount() == 4u && q.DestroyedCount() == 4u && log.count == 4u);
        H_CHECK(r, log.ids[0] == 1u && log.ids[1] == 2u && log.ids[2] == 3u && log.ids[3] == 4u);

        // Enqueue 4 more -> triggers in-place compaction without OutOfCapacity!
        for (u64 i = 9; i <= 12; ++i) {
            H_CHECK(r, q.Enqueue(i, ResourceKind::Buffer, 100 + i, i, tokE2).IsOk());
        }
        H_CHECK(r, q.PendingCount() == 8u);
        H_ERR(r, q.Enqueue(13, ResourceKind::Buffer, 113, 13, tokE2), ErrorCode::OutOfCapacity);

        // DestroyAll reclaims remaining 8 once; second DestroyAll is a no-op (0 callbacks).
        H_CHECK(r, q.DestroyAll(&RecordQueueDestroy, &log) == 8u);
        H_CHECK(r, q.DestroyAll(&RecordQueueDestroy, &log) == 0u);
        H_CHECK(r, q.PendingCount() == 0u && q.DestroyedCount() == 12u && log.count == 12u);
        for (u32 i = 0; i < 12; ++i) {
            H_CHECK(r, log.ids[i] == static_cast<u64>(i + 1u));
        }

        // 2. NullDevice transactional 256-slot deferred queue saturation guard.
        auto devRes = MakeDevice(alloc.Context(), 256);
        H_CHECK(r, devRes.IsOk());
        Unique<NullDevice> device = std::move(devRes.Value());

        BufferHandle bufs[100]{};
        TextureHandle texs[100]{};
        FenceHandle fences[60]{};
        for (u32 i = 0; i < 100; ++i) {
            bufs[i] = device->CreateBuffer(MakeBufferDesc(16, BufferUsage::Vertex)).Value();
            texs[i] = device->CreateTexture(MakeTexture2DDesc(4, 4, Format::RGBA8Unorm, TextureUsage::Sampled)).Value();
        }
        for (u32 i = 0; i < 60; ++i) {
            fences[i] = device->CreateFence(i).Value();
        }

        const SubmissionToken satTok = SubmitEmpty(*device, alloc.Context()).Value();
        for (u32 i = 0; i < 100; ++i) {
            H_CHECK(r, device->DestroyBuffer(bufs[i]).IsOk());
        }
        for (u32 i = 0; i < 100; ++i) {
            H_CHECK(r, device->DestroyTexture(texs[i]).IsOk());
        }
        for (u32 i = 0; i < 56; ++i) {
            H_CHECK(r, device->DestroyFence(fences[i]).IsOk());
        }
        H_CHECK(r, device->PendingDeferredCount() == 256u);

        // 257th destroy while queue full MUST return OutOfCapacity AND keep fence[56] alive!
        H_ERR(r, device->DestroyFence(fences[56]), ErrorCode::OutOfCapacity);
        H_CHECK(r, device->GetFenceValue(fences[56]).IsOk() && device->GetFenceValue(fences[56]).Value() == 56u);
        H_CHECK(r, device->LiveFenceCount() == 4u);

        // Drain via CompleteSubmissionsUpTo -> remaining 4 fences destroy cleanly.
        device->CompleteSubmissionsUpTo(satTok.value);
        H_CHECK(r, device->PendingDeferredCount() == 0u);
        for (u32 i = 56; i < 60; ++i) {
            H_CHECK(r, device->DestroyFence(fences[i]).IsOk());
        }
        H_CHECK(r, device->Stats().resourcesCreated == device->Stats().resourcesDestroyed &&
                           device->Stats().liveResources == 0u);

        // 3. UploadRing deferred reclaim coupled with WriteBuffer & submissions (ring = 256 bytes).
        const BufferHandle upBuf =
                device->CreateBuffer(MakeBufferDesc(256, BufferUsage::CopyDst | BufferUsage::Vertex)).Value();
        u8 chunk[64]{};
        for (u32 i = 0; i < 64; ++i) {
            chunk[i] = static_cast<u8>(i + 1u);
        }
        u32 writesBeforeFull = 0;
        for (u32 i = 0; i < 8; ++i) {
            const Result<void> wr = device->WriteBuffer(upBuf, 0, Span<const u8>(chunk, 64));
            if (wr.IsOk()) {
                ++writesBeforeFull;
            } else {
                H_ERR(r, wr, ErrorCode::OutOfCapacity);
                break;
            }
        }
        H_CHECK(r, writesBeforeFull >= 1u && writesBeforeFull <= 4u);

        // Submitting & completing reclaims UploadRing space so WriteBuffer succeeds again.
        const SubmissionToken upTok = SubmitEmpty(*device, alloc.Context()).Value();
        device->CompleteSubmissionsUpTo(upTok.value);
        H_CHECK(r, device->WriteBuffer(upBuf, 0, Span<const u8>(chunk, 64)).IsOk());
        H_CHECK(r, device->DestroyBuffer(upBuf).IsOk());
        H_CHECK(r, device->WaitIdle().IsOk());
        H_CHECK(r, device->Stats().liveResources == 0u);
    }
    r.RecordAllocator(alloc);
}

void CaseDefer03CrossThreadReleaseOwnerAndTeardownLeak(SuiteRunner& r) {
    TrackingAllocator alloc;
    {
        // 1. DeviceReleaseOwner cross-thread ownership transfer + fence-gated deferred reclaim.
        auto devRes = MakeDevice(alloc.Context());
        H_CHECK(r, devRes.IsOk());
        Unique<NullDevice> device = std::move(devRes.Value());

        constexpr u64 kOwnerThread = 1001u;
        constexpr u64 kWorkerThread = 2002u;

        DeviceReleaseOwner owner;
        H_CHECK(r, owner.Initialize(*device, kOwnerThread, alloc.Context()).IsOk());

        const BufferHandle buf = device->CreateBuffer(MakeBufferDesc(64, BufferUsage::Vertex)).Value();
        const TextureHandle tex =
                device->CreateTexture(MakeTexture2DDesc(8, 8, Format::RGBA8Unorm, TextureUsage::Sampled)).Value();

        H_CHECK(r, owner.Track(ResourceKind::Buffer, buf.value).IsOk());
        H_CHECK(r, owner.Track(ResourceKind::Texture, tex.value).IsOk());
        H_CHECK(r, owner.Retain(ResourceKind::Buffer, buf.value).IsOk());
        H_CHECK(r, owner.CpuRefCount(ResourceKind::Buffer, buf.value) == 2u);

        // First release on worker decrements refcount 2 -> 1 (Retained).
        H_CHECK(r, owner.Release(ResourceKind::Buffer, buf.value, kWorkerThread) == ReleaseDisposition::Retained);
        H_CHECK(r, owner.CpuRefCount(ResourceKind::Buffer, buf.value) == 1u);
        H_CHECK(r, device->LiveBufferCount() == 1u);

        // Submit in-flight work so flushed destroy enters deferred deletion queue.
        const SubmissionToken tok = SubmitEmpty(*device, alloc.Context()).Value();

        // Final release on worker thread transfers to owner queue (NOT destroyed yet).
        H_CHECK(r, owner.Release(ResourceKind::Buffer, buf.value, kWorkerThread) ==
                           ReleaseDisposition::DeferredToOwnerThread);
        H_CHECK(r, owner.PendingCrossThreadReleases() == 1u);
        H_CHECK(r, device->LiveBufferCount() == 1u);

        // Duplicate release after already released returns Invalid.
        H_CHECK(r, owner.Release(ResourceKind::Buffer, buf.value, kOwnerThread) == ReleaseDisposition::Invalid);

        // Flushing from non-owner thread refuses (0).
        H_CHECK(r, owner.FlushOwnerThread(kWorkerThread) == 0u);
        H_CHECK(r, owner.PendingCrossThreadReleases() == 1u);

        // Owner thread release of texture returns directly to device (deferred because tok in-flight).
        H_CHECK(r, owner.Release(ResourceKind::Texture, tex.value, kOwnerThread) ==
                           ReleaseDisposition::ReturnedToDevice);
        H_CHECK(r, device->LiveTextureCount() == 0u && device->PendingDeferredCount() == 1u);

        // Flushing on owner thread drains cross-thread release into deferred deletion queue.
        H_CHECK(r, owner.FlushOwnerThread(kOwnerThread) == 1u);
        H_CHECK(r, owner.PendingCrossThreadReleases() == 0u);
        H_CHECK(r, device->LiveBufferCount() == 0u && device->PendingDeferredCount() == 2u);

        device->CompleteSubmissionsUpTo(tok.value);
        H_CHECK(r, device->PendingDeferredCount() == 0u);
        H_CHECK(r, device->Stats().resourcesCreated == device->Stats().resourcesDestroyed &&
                           device->Stats().liveResources == 0u);
    }
    // 2. Device teardown with uncompleted submissions & pending deferred resources must leak 0 bytes.
    {
        auto devRes = MakeDevice(alloc.Context());
        H_CHECK(r, devRes.IsOk());
        Unique<NullDevice> device = std::move(devRes.Value());
        const BufferHandle a = device->CreateBuffer(MakeBufferDesc(32, BufferUsage::Vertex)).Value();
        const BufferHandle b = device->CreateBuffer(MakeBufferDesc(64, BufferUsage::Vertex)).Value();
        const SubmissionToken tok = SubmitEmpty(*device, alloc.Context()).Value();
        H_CHECK(r, tok.IsValid());
        H_CHECK(r, device->DestroyBuffer(a).IsOk());
        H_CHECK(r, device->PendingDeferredCount() == 1u && device->LiveBufferCount() == 1u);
        (void)b;
        // Destroy Unique<NullDevice> with 1 live resource and 1 pending deferred resource.
    }
    r.RecordAllocator(alloc);
}

void CaseDefer04C07LifecyclePartialFailGenExhaustAndRetry(SuiteRunner& r) {
    TrackingAllocator alloc;
    {
        auto devRes = MakeDevice(alloc.Context(), 512);
        H_CHECK(r, devRes.IsOk());
        Unique<NullDevice> device = std::move(devRes.Value());

        // 1. Last reference allocation failure: encoder content/counts/bindings preserved & retryable,
        //    plus FinishInto steady-state zero heap allocations.
        const TextureHandle texA =
                device->CreateTexture(MakeTexture2DDesc(
                                              16, 16, Format::RGBA8Unorm,
                                              TextureUsage::ColorAttachment | TextureUsage::Sampled |
                                                      TextureUsage::CopyDst))
                        .Value();
        const TextureViewHandle viewA = device->CreateTextureView(texA, TextureViewDesc{}).Value();
        const ShaderModuleHandle vs = device->CreateShaderModule(MakeShaderDesc(ShaderStage::Vertex)).Value();
        const ShaderModuleHandle fs = device->CreateShaderModule(MakeShaderDesc(ShaderStage::Fragment)).Value();
        const PipelineLayoutHandle emptyPL = device->CreatePipelineLayout(PipelineLayoutDesc{}).Value();
        ColorTargetState ct;
        ct.format = Format::RGBA8Unorm;
        RenderPipelineDesc rpDesc;
        rpDesc.layout = emptyPL;
        rpDesc.vertexShader = vs;
        rpDesc.fragmentShader = fs;
        rpDesc.colorTargets = Span<const ColorTargetState>(&ct, 1);
        const RenderPipelineHandle pipe = device->CreateRenderPipeline(rpDesc).Value();

        {
            CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context(), 16384).Value());
            RenderPassColorAttachment ca;
            ca.view = viewA;
            ca.loadOp = LoadOp::Clear;
            ca.storeOp = StoreOp::Store;
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
            H_CHECK(r, enc.BeginRenderPass(pass).IsOk());
            for (u32 i = 0; i < 127u; ++i) {
                H_CHECK(r, enc.SetPipeline(pipe).IsOk());
            }
            const u32 countBefore = enc.CommandCount();
            const size_t bytesBefore = enc.EncodedBytes().Size();
            const size_t usageBefore = enc.UsageCount();
            // Fail the reference table growth allocation (129th reference).
            alloc.FailOnAttempt(alloc.Attempts() + 1u);
            const Result<void> refOom = enc.SetPipeline(pipe);
            alloc.AllowAll();
            H_ERR(r, refOom, ErrorCode::OutOfMemory);
            H_CHECK(r, enc.CommandCount() == countBefore && enc.EncodedBytes().Size() == bytesBefore &&
                               enc.UsageCount() == usageBefore && enc.InRenderPass() &&
                               enc.CurrentPipeline() == pipe);
            // Retry succeeds on the exact same encoder.
            H_CHECK(r, enc.SetPipeline(pipe).IsOk());
            H_CHECK(r, enc.EndRenderPass().IsOk());

            // Fail FinishInto on the last array allocation (references) -> encoder stays unfinished & retryable.
            CommandBuffer reusedCmd;
            // Bytes (attempt +1), usage (attempt +2), references (attempt +3; barriers is empty so 0 alloc).
            alloc.FailOnAttempt(alloc.Attempts() + 3u);
            const Result<void> finFail = enc.FinishInto(reusedCmd);
            alloc.AllowAll();
            H_ERR(r, finFail, ErrorCode::OutOfMemory);
            H_CHECK(r, !enc.IsFinished() && !reusedCmd.IsSealed());
            // Retry FinishInto succeeds.
            H_CHECK(r, enc.FinishInto(reusedCmd).IsOk());
            H_CHECK(r, enc.IsFinished() && reusedCmd.IsSealed() && reusedCmd.CommandCount() == 130u &&
                               reusedCmd.ReferencedHandles().Size() == 129u);

            // Steady-state capacity reuse: re-initialize encoder & FinishInto reused CommandBuffer -> 0 allocs!
            const uint64_t allocsBeforeReuse = alloc.Succeeded();
            CommandEncoderDescriptor reuseDesc;
            reuseDesc.arenaCapacityBytes = 16384;
            H_CHECK(r, enc.Initialize(*device, alloc.Context(), reuseDesc).IsOk());
            H_CHECK(r, enc.BeginRenderPass(pass).IsOk());
            H_CHECK(r, enc.SetPipeline(pipe).IsOk());
            H_CHECK(r, enc.Draw(3, 1, 0, 0).IsOk());
            H_CHECK(r, enc.EndRenderPass().IsOk());
            H_CHECK(r, enc.FinishInto(reusedCmd).IsOk());
            H_CHECK(r, alloc.Succeeded() == allocsBeforeReuse);
        }

        // 2. Post-seal same-slot generation bump: destroy + re-create in same slot after Finish(),
        //    Submit MUST reject BEFORE first native command (zero commands encoded / zero draws).
        {
            const BufferHandle slotBuf1 =
                    device->CreateBuffer(MakeBufferDesc(64, BufferUsage::Vertex | BufferUsage::CopySrc)).Value();
            const BufferHandle dstBuf =
                    device->CreateBuffer(MakeBufferDesc(64, BufferUsage::CopyDst | BufferUsage::Vertex)).Value();
            CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context()).Value());
            RenderPassColorAttachment ca;
            ca.view = viewA;
            ca.loadOp = LoadOp::Clear;
            ca.storeOp = StoreOp::Store;
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
            H_CHECK(r, enc.BeginRenderPass(pass).IsOk());
            H_CHECK(r, enc.SetPipeline(pipe).IsOk());
            H_CHECK(r, enc.Draw(3, 1, 0, 0).IsOk());
            H_CHECK(r, enc.EndRenderPass().IsOk());
            H_CHECK(r, enc.CopyBufferToBuffer(slotBuf1, 0, dstBuf, 0, 32).IsOk());
            CommandBuffer sealed = std::move(enc.Finish().Value());

            H_CHECK(r, device->DestroyBuffer(slotBuf1).IsOk());
            const BufferHandle slotBuf2 =
                    device->CreateBuffer(MakeBufferDesc(64, BufferUsage::Vertex | BufferUsage::CopySrc)).Value();
            H_CHECK(r, slotBuf2.Index() == slotBuf1.Index() &&
                               slotBuf2.Generation() == slotBuf1.Generation() + 1u);

            const u64 drawsBefore = device->Stats().drawCalls;
            const u64 cmdsBefore = device->Stats().commandsEncoded;
            const u64 tokenBefore = device->LastSubmittedToken().value;
            H_ERR(r, device->Submit(sealed), ErrorCode::InvalidHandle);
            H_CHECK(r, device->Stats().drawCalls == drawsBefore && device->Stats().commandsEncoded == cmdsBefore &&
                               device->LastSubmittedToken().value == tokenBefore);
            H_CHECK(r, device->DestroyBuffer(slotBuf2).IsOk());
            H_CHECK(r, device->DestroyBuffer(dstBuf).IsOk());
        }

        // 3. Partial execution failure: invalidates affected write targets, prohibits double-send
        //    of partially executed prefix, blocks Load/Sample until full Clear, then succeeds.
        {
            CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context()).Value());
            RenderPassColorAttachment ca;
            ca.view = viewA;
            ca.loadOp = LoadOp::Clear;
            ca.storeOp = StoreOp::Store;
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
            H_CHECK(r, enc.BeginRenderPass(pass).IsOk());
            H_CHECK(r, enc.SetPipeline(pipe).IsOk());
            H_CHECK(r, enc.Draw(3, 1, 0, 0).IsOk());
            H_CHECK(r, enc.EndRenderPass().IsOk());
            CommandBuffer partialCmd = std::move(enc.Finish().Value());

            const u64 tokenBefore = device->LastSubmittedToken().value;
            device->SimulateNextSubmitPartialFailure(2u, ErrorCode::InternalError);
            H_ERR(r, device->Submit(partialCmd), ErrorCode::InternalError);
            H_CHECK(r, device->LastSubmittedToken().value == tokenBefore);
            H_CHECK(r, device->IsResourceContentsInvalidated(ResourceKind::Texture, texA.value));
            H_CHECK(r, device->IsCommandBufferPartiallyExecuted(partialCmd.Id()));

            // Re-sending the partially executed command buffer MUST be rejected.
            H_ERR(r, device->Submit(partialCmd), ErrorCode::InvalidState);

            // Loading invalidated texA in a NEW command buffer MUST be rejected before any draw.
            {
                CommandEncoder loadEnc = std::move(MakeEncoder(*device, alloc.Context()).Value());
                RenderPassColorAttachment loadCa;
                loadCa.view = viewA;
                loadCa.loadOp = LoadOp::Load;
                loadCa.storeOp = StoreOp::Store;
                RenderPassDesc loadPass;
                loadPass.colorAttachments = Span<const RenderPassColorAttachment>(&loadCa, 1);
                H_CHECK(r, loadEnc.BeginRenderPass(loadPass).IsOk());
                H_CHECK(r, loadEnc.SetPipeline(pipe).IsOk());
                H_CHECK(r, loadEnc.Draw(3, 1, 0, 0).IsOk());
                H_CHECK(r, loadEnc.EndRenderPass().IsOk());
                CommandBuffer loadCmd = std::move(loadEnc.Finish().Value());
                const u64 drawsBefore = device->Stats().drawCalls;
                H_ERR(r, device->Submit(loadCmd), ErrorCode::InvalidState);
                H_CHECK(r, device->Stats().drawCalls == drawsBefore);
            }

            // Full clear of texA succeeds, restores validity, and subsequent Load succeeds.
            {
                CommandEncoder clearEnc = std::move(MakeEncoder(*device, alloc.Context()).Value());
                H_CHECK(r, clearEnc.BeginRenderPass(pass).IsOk());
                H_CHECK(r, clearEnc.SetPipeline(pipe).IsOk());
                H_CHECK(r, clearEnc.Draw(3, 1, 0, 0).IsOk());
                H_CHECK(r, clearEnc.EndRenderPass().IsOk());
                CommandBuffer clearCmd = std::move(clearEnc.Finish().Value());
                H_CHECK(r, device->Submit(clearCmd).IsOk());
                H_CHECK(r, !device->IsResourceContentsInvalidated(ResourceKind::Texture, texA.value));
            }
            {
                CommandEncoder loadEnc2 = std::move(MakeEncoder(*device, alloc.Context()).Value());
                RenderPassColorAttachment loadCa;
                loadCa.view = viewA;
                loadCa.loadOp = LoadOp::Load;
                loadCa.storeOp = StoreOp::Store;
                RenderPassDesc loadPass;
                loadPass.colorAttachments = Span<const RenderPassColorAttachment>(&loadCa, 1);
                H_CHECK(r, loadEnc2.BeginRenderPass(loadPass).IsOk());
                H_CHECK(r, loadEnc2.EndRenderPass().IsOk());
                CommandBuffer loadCmd2 = std::move(loadEnc2.Finish().Value());
                H_CHECK(r, device->Submit(loadCmd2).IsOk());
            }
            H_CHECK(r, device->WaitIdle().IsOk());
        }

        // 4. ResourceStateTracker buffer discardContents & InvalidateResourceContents.
        {
            ResourceStateTracker tracker;
            H_CHECK(r, tracker.Initialize(alloc.Context(), 32).IsOk());
            H_CHECK(r, tracker.RegisterBuffer(0xAA01, 128).IsOk());
            H_CHECK(r, tracker.BeginScope(1).IsOk());
            H_CHECK(r, tracker.RecordUse(MakeBufferUse(0xAA01, 0, 128, PipelineStage::Transfer,
                                                       AccessFlags::TransferWrite, ResourceLayout::Undefined, true,
                                                       false, true, true))
                               .IsOk());
            H_CHECK(r, tracker.EndScope().IsOk());
            tracker.CommitSubmission();
            H_CHECK(r, tracker.IsBufferRangeValid(0xAA01, 0, 128).Value() == true);

            ResourceUse discardMid = MakeBufferUse(0xAA01, 32, 64, PipelineStage::Transfer, AccessFlags::TransferWrite,
                                                   ResourceLayout::Undefined, true, false, false, false);
            discardMid.discardContents = true;
            H_CHECK(r, tracker.BeginScope(2).IsOk() && tracker.RecordUse(discardMid).IsOk() &&
                               tracker.EndScope().IsOk());
            tracker.CommitSubmission();
            H_CHECK(r, tracker.IsBufferRangeValid(0xAA01, 0, 32).Value() == true);
            H_CHECK(r, tracker.IsBufferRangeValid(0xAA01, 96, 32).Value() == true);
            H_CHECK(r, tracker.IsBufferRangeValid(0xAA01, 32, 64).Value() == false);

            // Partial failure invalidation clears committed validity too.
            tracker.InvalidateResourceContents(ResourceKind::Buffer, 0xAA01, 0, 0);
            H_CHECK(r, tracker.IsBufferRangeValid(0xAA01, 0, 32, false).Value() == false);
            H_CHECK(r, tracker.IsBufferRangeValid(0xAA01, 96, 32, true).Value() == false);
        }

        // 5. ResourceTable generation exhaustion quarantines slot without wrap-around.
        {
            ResourceTable<BufferTag, u32> table;
            H_CHECK(r, table.Initialize(alloc.Context(), 2, 7u).IsOk());
            BufferHandle first{};
            bool allGenOk = true;
            for (u32 gen = 1u; gen <= kHandleGenerationMask; ++gen) {
                Result<BufferHandle> h = table.Add(u32(gen), gen);
                if (h.IsErr() || h.Value().Index() != 0u || h.Value().Generation() != gen) {
                    allGenOk = false;
                    break;
                }
                if (gen == 1u) {
                    first = h.Value();
                }
                ErrorCode rmErr = ErrorCode::Ok;
                u64 outId = 0;
                if (!table.Remove(h.Value(), rmErr, outId)) {
                    allGenOk = false;
                    break;
                }
            }
            H_CHECK(r, allGenOk);
            // Slot 0 reached kHandleGenerationMask (65535); next Add MUST quarantine slot 0
            // and allocate slot 1 at generation 1 instead of wrapping slot 0!
            Result<BufferHandle> nextSlot = table.Add(999u, 999u);
            H_CHECK(r, nextSlot.IsOk() && nextSlot.Value().Index() == 1u && nextSlot.Value().Generation() == 1u);
            ErrorCode staleErr = ErrorCode::Ok;
            H_CHECK(r, !table.IsAlive(first, staleErr) && staleErr == ErrorCode::InvalidHandle);
        }

        // 6. PipelineCache hit verifies dependencies and evicts destroyed pipeline.
        {
            PipelineCache cache;
            H_CHECK(r, cache.Initialize(alloc.Context(), *device).IsOk());
            const Result<RenderPipelineHandle> p1 = cache.GetOrCreate(rpDesc);
            const Result<RenderPipelineHandle> p2 = cache.GetOrCreate(rpDesc);
            H_CHECK(r, p1.IsOk() && p2.IsOk() && p1.Value() == p2.Value() && cache.Hits() == 1u &&
                               cache.Misses() == 1u);
            H_CHECK(r, device->DestroyRenderPipeline(p1.Value()).IsOk());
            const Result<RenderPipelineHandle> p3 = cache.GetOrCreate(rpDesc);
            H_CHECK(r, p3.IsOk() && p3.Value() != p1.Value() && cache.Misses() == 2u);
            H_CHECK(r, device->DestroyRenderPipeline(p3.Value()).IsOk());
        }

        // 7. Device loss -> first rebuild failure (OOM) -> clean retry succeeds & rejects old epoch.
        {
            const u32 lostEpoch = device->GetEpoch();
            device->SimulateDeviceLost(ErrorCode::DeviceLost);
            alloc.FailOnAttempt(alloc.Attempts() + 1u);
            const Result<Unique<NullDevice>> failedRebuild = MakeDevice(alloc.Context(), 512);
            alloc.AllowAll();
            H_ERR(r, failedRebuild, ErrorCode::OutOfMemory);
            const Result<Unique<NullDevice>> rebuilt = MakeDevice(alloc.Context(), 512);
            H_CHECK(r, rebuilt.IsOk() && rebuilt.Value()->GetEpoch() != lostEpoch);
            if (rebuilt.IsOk()) {
                H_ERR(r, rebuilt.Value()->GetTextureDesc(texA), ErrorCode::CrossContext);
                const Result<SubmissionToken> firstPostRecovery = SubmitEmpty(*rebuilt.Value(), alloc.Context());
                H_CHECK(r, firstPostRecovery.IsOk() && firstPostRecovery.Value().value == 1u &&
                                   firstPostRecovery.Value().epoch == rebuilt.Value()->GetEpoch());
                H_CHECK(r, rebuilt.Value()->WaitIdle().IsOk());
            }
        }
    }
    r.RecordAllocator(alloc);
}

void CaseDefer05G02BudgetedTablesBackendIsolationSamplerAndPipeline(SuiteRunner& r) {
    TrackingAllocator alloc;
    {
        // 1. Budgeted growable ResourceTable: OOM during growth preserves live entries,
        //    maxCapacity enforces hard budget, FIFO free-list preserves slot ordering.
        {
            ResourceTable<BufferTag, u32> table;
            H_ERR(r, table.Initialize(alloc.Context(), 4, 7u, 2), ErrorCode::InvalidArgument);
            H_CHECK(r, table.Initialize(alloc.Context(), 2, 7u, 4).IsOk());
            const Result<BufferHandle> h0 = table.Add(10u, 100u);
            const Result<BufferHandle> h1 = table.Add(20u, 200u);
            H_CHECK(r, h0.IsOk() && h1.IsOk() && table.LiveCount() == 2u && table.MaxCapacity() == 4u);

            // Inject OOM on growth from 2 -> 4: MUST fail cleanly and keep h0/h1 intact.
            alloc.FailOnAttempt(alloc.Attempts() + 1u);
            const Result<BufferHandle> oomAdd = table.Add(30u, 300u);
            alloc.AllowAll();
            H_ERR(r, oomAdd, ErrorCode::OutOfMemory);
            ErrorCode findErr = ErrorCode::Ok;
            const u32* v0 = table.Find(h0.Value(), findErr);
            const u32* v1 = table.Find(h1.Value(), findErr);
            H_CHECK(r, v0 != nullptr && *v0 == 10u && v1 != nullptr && *v1 == 20u && table.LiveCount() == 2u);

            // Retry growth succeeds up to budget=4; 5th exceeds budget.
            const Result<BufferHandle> h2 = table.Add(30u, 300u);
            const Result<BufferHandle> h3 = table.Add(40u, 400u);
            H_CHECK(r, h2.IsOk() && h3.IsOk() && table.LiveCount() == 4u);
            H_ERR(r, table.Add(50u, 500u), ErrorCode::OutOfCapacity);

            // FIFO slot reuse order: remove h1 then h0 -> next Add reuses h1's slot first.
            u64 outId = 0;
            H_CHECK(r, table.Remove(h1.Value(), findErr, outId) && outId == 200u);
            H_CHECK(r, table.Remove(h0.Value(), findErr, outId) && outId == 100u);
            const Result<BufferHandle> reusedFirst = table.Add(21u, 201u);
            const Result<BufferHandle> reusedSecond = table.Add(11u, 101u);
            H_CHECK(r, reusedFirst.IsOk() && reusedFirst.Value().Index() == h1.Value().Index() &&
                               reusedFirst.Value().Generation() == h1.Value().Generation() + 1u);
            H_CHECK(r, reusedSecond.IsOk() && reusedSecond.Value().Index() == h0.Value().Index() &&
                               reusedSecond.Value().Generation() == h0.Value().Generation() + 1u);
        }

        // 2. O(1) BackendObjectTable strict isolation from BeginDestroy deferred deletion.
        {
            auto devRes = MakeDevice(alloc.Context());
            H_CHECK(r, devRes.IsOk());
            Unique<NullDevice> device = std::move(devRes.Value());

            BackendObjectTable<BufferTag, u32> backendIndex;
            H_CHECK(r, backendIndex.Initialize(alloc.Context(), 2, device->GetEpoch(), 16, 8).IsOk());

            const BufferHandle bufA = device->CreateBuffer(MakeBufferDesc(32, BufferUsage::Vertex)).Value();
            u64 idA = 0;
            ErrorCode idErr = ErrorCode::Ok;
            H_CHECK(r, device->GetResourceBackendId(ResourceKind::Buffer, bufA.value, idA, idErr) && idA != 0u);
            H_CHECK(r, backendIndex.Insert(bufA, idA, u32(0xAAA1u)).IsOk());

            const SubmissionToken tok1 = SubmitEmpty(*device, alloc.Context()).Value();
            H_CHECK(r, tok1.IsValid());

            // Retire A while tok1 is in-flight, detach into retired hash table keyed by idA.
            H_CHECK(r, device->DestroyBuffer(bufA).IsOk());
            const u64 allocsBeforeRetire = alloc.Succeeded();
            H_CHECK(r, backendIndex.DetachToRetired(bufA, idA).IsOk());
            H_CHECK(r, alloc.Succeeded() == allocsBeforeRetire); // Zero-alloc retire!
            H_CHECK(r, backendIndex.LiveCount() == 0u && backendIndex.RetiredCount() == 1u);

            // Reuse logical slot 0 immediately for bufB while bufA is still pending GPU completion!
            const BufferHandle bufB = device->CreateBuffer(MakeBufferDesc(64, BufferUsage::Vertex)).Value();
            H_CHECK(r, bufB.Index() == bufA.Index() && bufB.Generation() == bufA.Generation() + 1u);
            u64 idB = 0;
            H_CHECK(r, device->GetResourceBackendId(ResourceKind::Buffer, bufB.value, idB, idErr) && idB != idA);
            H_CHECK(r, backendIndex.Insert(bufB, idB, u32(0xBBB2u)).IsOk());

            // O(1) live lookup: bufA rejected (stale gen), bufB resolves cleanly, retired A untouched!
            H_CHECK(r, backendIndex.Find(bufA) == nullptr);
            const u32* liveB = backendIndex.Find(bufB);
            const u32* retA = backendIndex.FindRetired(idA);
            H_CHECK(r, liveB != nullptr && *liveB == 0xBBB2u && retA != nullptr && *retA == 0xAAA1u);

            // Complete tok1 -> Take(bufA, idA) destroys ONLY bufA; bufB stays live and intact!
            device->CompleteSubmissionsUpTo(tok1.value);
            u32 destroyedObj = 0;
            H_CHECK(r, backendIndex.Take(bufA, idA, destroyedObj) && destroyedObj == 0xAAA1u);
            H_CHECK(r, !backendIndex.Take(bufA, idA, destroyedObj)); // Destroyed exactly once!
            H_CHECK(r, backendIndex.RetiredCount() == 0u && backendIndex.LiveCount() == 1u);
            H_CHECK(r, backendIndex.Find(bufB) != nullptr && *backendIndex.Find(bufB) == 0xBBB2u);
            H_CHECK(r, device->GetBufferDesc(bufB).IsOk() && device->GetBufferDesc(bufB).Value().size == 64u);

            // ResetForNewEpoch invalidates old-epoch lookups cleanly.
            backendIndex.ResetForNewEpoch(device->GetEpoch() + 1u);
            H_CHECK(r, backendIndex.LiveCount() == 0u && backendIndex.Find(bufB) == nullptr);
            H_ERR(r, backendIndex.Insert(bufB, idB, u32(1u)), ErrorCode::CrossContext);
            H_CHECK(r, device->DestroyBuffer(bufB).IsOk());
        }

        // 3. 65th+ active BindGroup succeeds within budget (aligned with BatchFrames2D 128+ growth).
        {
            auto devRes = MakeDevice(alloc.Context());
            H_CHECK(r, devRes.IsOk());
            Unique<NullDevice> device = std::move(devRes.Value());

            const BufferHandle ubo =
                    device->CreateBuffer(MakeBufferDesc(256, BufferUsage::Uniform | BufferUsage::CopyDst)).Value();
            BindingLayoutEntry bglEntry{};
            bglEntry.binding = 0;
            bglEntry.type = BindingType::UniformBuffer;
            bglEntry.visibility = ShaderStage::Vertex | ShaderStage::Fragment;
            BindGroupLayoutDesc bglDesc{};
            bglDesc.group = 0;
            bglDesc.entries = Span<const BindingLayoutEntry>(&bglEntry, 1);
            const BindGroupLayoutHandle bgl = device->CreateBindGroupLayout(bglDesc).Value();

            BindGroupEntry bgEntry{};
            bgEntry.binding = 0;
            bgEntry.resource = BindGroupResource::FromBuffer(ubo, 0, 256);
            BindGroupDesc bgDesc{};
            bgDesc.layout = bgl;
            bgDesc.entries = Span<const BindGroupEntry>(&bgEntry, 1);

            BindGroupHandle groups[130]{};
            bool allCreated = true;
            for (u32 i = 0; i < 130u; ++i) {
                const Result<BindGroupHandle> bg = device->CreateBindGroup(bgDesc);
                if (bg.IsErr()) {
                    allCreated = false;
                    break;
                }
                groups[i] = bg.Value();
            }
            H_CHECK(r, allCreated && device->LiveBindGroupCount() == 130u);
            H_CHECK(r, device->GetBindGroupEntries(groups[0]).IsOk() &&
                               device->GetBindGroupEntries(groups[64]).IsOk() &&
                               device->GetBindGroupEntries(groups[127]).IsOk() &&
                               device->GetBindGroupEntries(groups[129]).IsOk());
            for (u32 i = 0; i < 130u; ++i) {
                H_CHECK(r, device->DestroyBindGroup(groups[i]).IsOk());
            }
            H_CHECK(r, device->LiveBindGroupCount() == 0u);
            H_CHECK(r, device->DestroyBindGroupLayout(bgl).IsOk());
            H_CHECK(r, device->DestroyBuffer(ubo).IsOk());
        }

        // 4. CreateSampler refcounting: 1st release decrements only (bound BG stays valid),
        //    final release checks live BindGroup & deferred capacity transactionally and frees once.
        {
            auto devRes = MakeDevice(alloc.Context());
            H_CHECK(r, devRes.IsOk());
            Unique<NullDevice> device = std::move(devRes.Value());

            SamplerDesc sDesc{};
            sDesc.minFilter = FilterMode::Linear;
            sDesc.magFilter = FilterMode::Linear;
            sDesc.label = StringView("shared_a");
            const SamplerHandle s1 = device->CreateSampler(sDesc).Value();
            sDesc.label = StringView("shared_b");
            const SamplerHandle s2 = device->CreateSampler(sDesc).Value();
            H_CHECK(r, s1 == s2 && device->LiveSamplerCount() == 1u &&
                               device->Stats().samplerBackendCreates == 1u &&
                               device->GetSamplerRefCount(s1).Value() == 2u);

            BindingLayoutEntry bglEntry{};
            bglEntry.binding = 0;
            bglEntry.type = BindingType::Sampler;
            bglEntry.visibility = ShaderStage::Fragment;
            BindGroupLayoutDesc bglDesc{};
            bglDesc.group = 0;
            bglDesc.entries = Span<const BindingLayoutEntry>(&bglEntry, 1);
            const BindGroupLayoutHandle bgl = device->CreateBindGroupLayout(bglDesc).Value();
            BindGroupEntry bgEntry{};
            bgEntry.binding = 0;
            bgEntry.resource = BindGroupResource::FromSampler(s1);
            BindGroupDesc bgDesc{};
            bgDesc.layout = bgl;
            bgDesc.entries = Span<const BindGroupEntry>(&bgEntry, 1);
            const BindGroupHandle bg = device->CreateBindGroup(bgDesc).Value();

            // Releasing first reference while bound in bg MUST succeed (refCount 2 -> 1), keeping s2 alive.
            H_CHECK(r, device->DestroySampler(s1).IsOk());
            H_CHECK(r, device->LiveSamplerCount() == 1u && device->GetSamplerRefCount(s2).Value() == 1u &&
                               device->GetBindGroupEntries(bg).IsOk());

            // Final release while still bound in bg MUST fail and preserve refCount == 1.
            H_ERR(r, device->DestroySampler(s2), ErrorCode::InvalidState);
            H_CHECK(r, device->LiveSamplerCount() == 1u && device->GetSamplerRefCount(s2).Value() == 1u);

            // Destroy bg, then verify final release destroys backend sampler once.
            H_CHECK(r, device->DestroyBindGroup(bg).IsOk());
            H_CHECK(r, device->DestroyBindGroupLayout(bgl).IsOk());
            H_CHECK(r, device->DestroySampler(s2).IsOk());
            H_CHECK(r, device->LiveSamplerCount() == 0u);
            H_ERR(r, device->DestroySampler(s2), ErrorCode::InvalidHandle);
            H_CHECK(r, CountDestroyAuditMatches(*device, ResourceKind::Sampler, s1.value) == 1u);
        }

        // 5. ResourceStateTracker::UnregisterBuffer / UnregisterTexture / UnregisterResource / Reset.
        {
            ResourceStateTracker tracker;
            H_CHECK(r, tracker.Initialize(alloc.Context(), 16).IsOk());
            NormalizedTextureDesc td{};
            td.format = Format::RGBA8Unorm;
            td.extent = Extent3D{8, 8, 1};
            td.mipLevels = 1;
            td.arrayLayers = 1;
            H_CHECK(r, tracker.RegisterBuffer(0xB1, 64).IsOk());
            H_CHECK(r, tracker.RegisterBuffer(0xB2, 64).IsOk());
            H_CHECK(r, tracker.RegisterTexture(0xD1, td).IsOk());
            H_CHECK(r, tracker.RegisterTexture(0xD2, td).IsOk());
            H_CHECK(r, tracker.BufferCount() == 2u && tracker.TextureCount() == 2u);

            // Unregister refused while scope is active.
            H_CHECK(r, tracker.BeginScope(1).IsOk());
            H_CHECK(r, !tracker.UnregisterBuffer(0xB1) && !tracker.UnregisterTexture(0xD1));
            H_CHECK(r, tracker.EndScope().IsOk());

            // Unregister outside scope shrinks tables and rejects duplicate unregister.
            H_CHECK(r, tracker.UnregisterBuffer(0xB1) && !tracker.UnregisterBuffer(0xB1));
            H_CHECK(r, tracker.UnregisterResource(ResourceKind::Texture, 0xD1) &&
                               !tracker.UnregisterTexture(0xD1));
            H_CHECK(r, tracker.BufferCount() == 1u && tracker.TextureCount() == 1u &&
                               !tracker.HasResource(ResourceKind::Buffer, 0xB1) &&
                               tracker.HasResource(ResourceKind::Buffer, 0xB2) &&
                               !tracker.HasResource(ResourceKind::Texture, 0xD1) &&
                               tracker.HasResource(ResourceKind::Texture, 0xD2));

            // Reset clears all tracked state while preserving allocator for immediate reuse.
            tracker.Reset();
            H_CHECK(r, tracker.BufferCount() == 0u && tracker.TextureCount() == 0u);
            H_CHECK(r, tracker.RegisterBuffer(0xB1, 128).IsOk() && tracker.BufferCount() == 1u);
        }

        // 6. VertexFormat::Unorm8x4, real DeviceTier validation, DepthStencilState stencil ops,
        //    versioned PipelineProgramDesc v1 (1-tex/2-sampler, deep copy, canonical key & full match).
        {
            H_CHECK(r, static_cast<u8>(VertexFormat::Unorm8x4) == 8u && IsValidVertexFormat(VertexFormat::Unorm8x4) &&
                               VertexFormatComponentCount(VertexFormat::Unorm8x4) == 4u &&
                               VertexFormatByteSize(VertexFormat::Unorm8x4) == 4u &&
                               !IsVertexFormatInteger(VertexFormat::Unorm8x4) &&
                               IsVertexFormatNormalized(VertexFormat::Unorm8x4) &&
                               IsVertexFormatInteger(VertexFormat::Uint32) &&
                               !IsVertexFormatNormalized(VertexFormat::Uint32));

            auto devRes = MakeDevice(alloc.Context());
            H_CHECK(r, devRes.IsOk());
            Unique<NullDevice> device = std::move(devRes.Value());

            BindingLayoutEntry bglEntries[4]{};
            bglEntries[0] = {0, BindingType::SampledTexture, ShaderStage::Fragment, 1};
            bglEntries[1] = {1, BindingType::Sampler, ShaderStage::Fragment, 1};
            bglEntries[2] = {2, BindingType::Sampler, ShaderStage::Fragment, 1};
            bglEntries[3] = {3, BindingType::UniformBuffer, ShaderStage::Vertex | ShaderStage::Fragment, 1};
            BindGroupLayoutDesc bglDesc{};
            bglDesc.group = 0;
            bglDesc.entries = Span<const BindingLayoutEntry>(bglEntries, 4);
            const BindGroupLayoutHandle bgl = device->CreateBindGroupLayout(bglDesc).Value();
            PipelineLayoutDesc plDesc{};
            plDesc.layouts = Span<const BindGroupLayoutHandle>(&bgl, 1);
            const PipelineLayoutHandle pl = device->CreatePipelineLayout(plDesc).Value();
            const ShaderModuleHandle vs = device->CreateShaderModule(MakeShaderDesc(ShaderStage::Vertex)).Value();
            const ShaderModuleHandle fs = device->CreateShaderModule(MakeShaderDesc(ShaderStage::Fragment)).Value();

            VertexBufferLayout vb{0, 48, true};
            VertexAttribute attrs[3] = {
                    {0, 0, VertexFormat::Float32x4, 0},
                    {2, 0, VertexFormat::Unorm8x4, 24},
                    {3, 0, VertexFormat::Uint32, 28},
            };
            ColorTargetState ct{};
            ct.format = Format::RGBA8Unorm;
            ct.blend.enabled = true;
            ct.blend.color = {BlendFactor::SrcAlpha, BlendFactor::OneMinusSrcAlpha, BlendOp::Add};
            ct.blend.alpha = {BlendFactor::One, BlendFactor::OneMinusSrcAlpha, BlendOp::Add};

            RenderPipelineDesc rpDesc{};
            rpDesc.label = StringView("label_one");
            rpDesc.layout = pl;
            rpDesc.vertexShader = vs;
            rpDesc.fragmentShader = fs;
            rpDesc.vertexLayout.buffers = Span<const VertexBufferLayout>(&vb, 1);
            rpDesc.vertexLayout.attributes = Span<const VertexAttribute>(attrs, 3);
            rpDesc.colorTargets = Span<const ColorTargetState>(&ct, 1);
            rpDesc.depthStencil.format = Format::D24UnormS8Uint;
            rpDesc.depthStencil.stencilEnabled = true;
            rpDesc.depthStencil.stencilFront = {CompareOp::Equal, StencilOp::Keep, StencilOp::Keep, StencilOp::Replace};
            rpDesc.depthStencil.stencilBack = rpDesc.depthStencil.stencilFront;

            // Invalid stencil op rejected; real device tier parameter accepted.
            RenderPipelineDesc badStencil = rpDesc;
            badStencil.depthStencil.stencilFront.passOp = static_cast<StencilOp>(99);
            H_ERR(r, ValidateRenderPipelineState(badStencil, device->GetLimits(), nullptr, DeviceTier::Tier0),
                  ErrorCode::UnsupportedPlatform);

            // Versioned PipelineProgramDesc v1 validation negatives.
            PipelineProgramDesc badProg{};
            badProg.version = 99u;
            RenderPipelineDesc withProg = rpDesc;
            withProg.programDesc = &badProg;
            H_ERR(r, device->CreateRenderPipeline(withProg), ErrorCode::UnsupportedPlatform);

            badProg.version = kPipelineProgramDescVersion1;
            badProg.structSize = 8u;
            H_ERR(r, device->CreateRenderPipeline(withProg), ErrorCode::InvalidArgument);

            // ARR-01 normalizes nullptr to an empty span. Optional reflection
            // inputs are omitted on this path (also exercised by WebGL2 GL13).
            badProg.structSize = sizeof(PipelineProgramDesc);
            badProg.inputs = Span<const PipelineShaderInputDesc>(nullptr, 2);
            const PipelineKey128 safeKey = ComputeCanonicalPipelineKey(withProg);
            H_CHECK(r, safeKey.IsValid() && badProg.inputs.IsEmpty());
            const Result<RenderPipelineHandle> emptyInputs = device->CreateRenderPipeline(withProg);
            H_CHECK(r, emptyInputs.IsOk() && device->DestroyRenderPipeline(emptyInputs.Value()).IsOk());
            PipelineShaderInputDesc emptyComponents{0, ShaderScalarType::Float32, 0};
            badProg.inputs = Span<const PipelineShaderInputDesc>(&emptyComponents, 1);
            H_ERR(r, device->CreateRenderPipeline(withProg), ErrorCode::InvalidArgument);

            // Scalar mismatch (Uint32 shader input vs Float32x4 attribute) rejected.
            PipelineShaderInputDesc badInput{0, ShaderScalarType::Uint32, 4};
            badProg.inputs = Span<const PipelineShaderInputDesc>(&badInput, 1);
            H_ERR(r, device->CreateRenderPipeline(withProg), ErrorCode::InvalidArgument);

            // Valid v1 programDesc: 1 image (0,0) + 2 samplers (0,1 Nearest -> unit 0, 0,2 Linear -> unit 1) + shared UBO.
            char nearestBuf[16] = "zNearest";
            char linearBuf[16] = "aLinear";
            char uboBuf[16] = "uFrame";
            PipelineShaderInputDesc goodInputs[3] = {
                    {0, ShaderScalarType::Float32, 4},
                    {2, ShaderScalarType::Float32, 4}, // Unorm8x4 normalizes to f32x4!
                    {3, ShaderScalarType::Uint32, 1},  // Uint32 flags stays integer!
            };
            PipelineUniformBlockMapping uboBlock{};
            uboBlock.group = 0;
            uboBlock.binding = 3;
            uboBlock.bindingPoint = 0;
            uboBlock.visibility = ShaderStage::Vertex | ShaderStage::Fragment;
            uboBlock.byteSize = 96;
            uboBlock.aliasCount = 1;
            uboBlock.aliases[0] = {ShaderStage::Vertex, StringView(uboBuf, 6), false};

            PipelineUniformRangeDesc uboRange{};
            uboRange.group = 0;
            uboRange.binding = 3;
            uboRange.visibility = ShaderStage::Vertex;
            uboRange.byteOffset = 64;
            uboRange.byteSize = 32;
            uboRange.blockByteSize = 96;

            PipelineCombinedSamplerMapping dualPairs[2]{};
            dualPairs[0].imageGroup = 0;
            dualPairs[0].imageBinding = 0;
            dualPairs[0].samplerGroup = 0;
            dualPairs[0].samplerBinding = 1;
            dualPairs[0].textureUnit = 0;
            dualPairs[0].visibility = ShaderStage::Fragment;
            dualPairs[0].aliasCount = 1;
            dualPairs[0].aliases[0] = {ShaderStage::Fragment, StringView(nearestBuf, 8), false};

            dualPairs[1].imageGroup = 0;
            dualPairs[1].imageBinding = 0;
            dualPairs[1].samplerGroup = 0;
            dualPairs[1].samplerBinding = 2;
            dualPairs[1].textureUnit = 1;
            dualPairs[1].visibility = ShaderStage::Fragment;
            dualPairs[1].aliasCount = 1;
            dualPairs[1].aliases[0] = {ShaderStage::Fragment, StringView(linearBuf, 7), false};

            PipelineProgramDesc goodProg{};
            goodProg.outputOrientation = PipelineOutputOrientation::OffscreenFbo;
            goodProg.inputs = Span<const PipelineShaderInputDesc>(goodInputs, 3);
            goodProg.uniformRanges = Span<const PipelineUniformRangeDesc>(&uboRange, 1);
            goodProg.uniformBlocks = Span<const PipelineUniformBlockMapping>(&uboBlock, 1);
            goodProg.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(dualPairs, 2);

            // Out-of-bounds uniformRange (subtraction overflow guard) rejected.
            PipelineUniformRangeDesc overflowRange = uboRange;
            overflowRange.byteSize = UINT32_MAX;
            PipelineProgramDesc badRangeProg = goodProg;
            badRangeProg.uniformRanges = Span<const PipelineUniformRangeDesc>(&overflowRange, 1);
            withProg.programDesc = &badRangeProg;
            H_ERR(r, device->CreateRenderPipeline(withProg), ErrorCode::InvalidArgument);

            // R1 (#460): duplicate alias across distinct combinedSamplers, cross-kind UBO+sampler alias collision,
            // and embedded NUL in alias name must be rejected.
            {
                PipelineCombinedSamplerMapping dupPairs[2] = {dualPairs[0], dualPairs[1]};
                dupPairs[1].aliases[0].name = dupPairs[0].aliases[0].name;
                PipelineProgramDesc dupAliasProg = goodProg;
                dupAliasProg.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(dupPairs, 2);
                withProg.programDesc = &dupAliasProg;
                H_ERR(r, device->CreateRenderPipeline(withProg), ErrorCode::AlreadyExists);

                PipelineCombinedSamplerMapping crossPairs[2] = {dualPairs[0], dualPairs[1]};
                crossPairs[0].aliases[0].name = uboBlock.aliases[0].name;
                PipelineProgramDesc crossAliasProg = goodProg;
                crossAliasProg.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(crossPairs, 2);
                withProg.programDesc = &crossAliasProg;
                H_ERR(r, device->CreateRenderPipeline(withProg), ErrorCode::AlreadyExists);

                const char nulName[5] = {'u', 'A', '\0', 'B', 'C'};
                PipelineCombinedSamplerMapping nulPairs[2] = {dualPairs[0], dualPairs[1]};
                nulPairs[0].aliases[0].name = StringView(nulName, 5);
                PipelineProgramDesc nulAliasProg = goodProg;
                nulAliasProg.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(nulPairs, 2);
                withProg.programDesc = &nulAliasProg;
                H_ERR(r, device->CreateRenderPipeline(withProg), ErrorCode::InvalidArgument);
            }

            // R2 (#460): programDesc visibility exceeding BindGroupLayout entry visibility must be rejected.
            {
                PipelineCombinedSamplerMapping overVisPairs[2] = {dualPairs[0], dualPairs[1]};
                overVisPairs[0].visibility = ShaderStage::Vertex | ShaderStage::Fragment; // BGL is Fragment-only!
                PipelineProgramDesc overVisProg = goodProg;
                overVisProg.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(overVisPairs, 2);
                withProg.programDesc = &overVisProg;
                H_ERR(r, device->CreateRenderPipeline(withProg), ErrorCode::InvalidArgument);
            }

            // Create valid pipeline & wipe caller stack strings to verify deep copy!
            withProg.programDesc = &goodProg;
            const Result<RenderPipelineHandle> pDual = device->CreateRenderPipeline(withProg);
            H_CHECK(r, pDual.IsOk());
            memset(nearestBuf, 'X', sizeof(nearestBuf));
            memset(linearBuf, 'Y', sizeof(linearBuf));
            memset(uboBuf, 'Z', sizeof(uboBuf));

            const RenderPipelineInfo* info = device->GetRenderPipelineInfo(pDual.Value()).Value();
            H_CHECK(r, info != nullptr && info->hasProgramDesc && info->programDesc.combinedSamplers.Size() == 2u &&
                               info->programDesc.combinedSamplers[0].aliases[0].name.View() == StringView("zNearest") &&
                               info->programDesc.combinedSamplers[1].aliases[0].name.View() == StringView("aLinear") &&
                               info->programDesc.uniformBlocks[0].aliases[0].name.View() == StringView("uFrame"));

            // Restore strings and verify canonical key + RenderPipelineDescMatchesInfo parity:
            // - Label change & reordered attributes match!
            // - Blend change (Premul vs Alpha) and orientation change (Direct vs OffscreenFbo) do NOT match!
            memcpy(nearestBuf, "zNearest", 8);
            memcpy(linearBuf, "aLinear", 7);
            memcpy(uboBuf, "uFrame", 6);
            VertexAttribute reorderedAttrs[3] = {attrs[2], attrs[0], attrs[1]};
            RenderPipelineDesc equiv = withProg;
            equiv.label = StringView("different_label");
            equiv.vertexLayout.attributes = Span<const VertexAttribute>(reorderedAttrs, 3);
            H_CHECK(r, ComputeCanonicalPipelineKey(equiv) == ComputeCanonicalPipelineKey(withProg) &&
                               RenderPipelineDescMatchesInfo(equiv, *info));

            ColorTargetState premulCt = ct;
            premulCt.blend.color.srcFactor = BlendFactor::One;
            RenderPipelineDesc diffBlend = withProg;
            diffBlend.colorTargets = Span<const ColorTargetState>(&premulCt, 1);
            H_CHECK(r, ComputeCanonicalPipelineKey(diffBlend) != ComputeCanonicalPipelineKey(withProg) &&
                               !RenderPipelineDescMatchesInfo(diffBlend, *info));

            PipelineProgramDesc directProg = goodProg;
            directProg.outputOrientation = PipelineOutputOrientation::Direct;
            RenderPipelineDesc diffOrient = withProg;
            diffOrient.programDesc = &directProg;
            H_CHECK(r, ComputeCanonicalPipelineKey(diffOrient) != ComputeCanonicalPipelineKey(withProg) &&
                               !RenderPipelineDescMatchesInfo(diffOrient, *info));

            H_CHECK(r, device->DestroyRenderPipeline(pDual.Value()).IsOk());
            H_CHECK(r, device->DestroyShaderModule(fs).IsOk());
            H_CHECK(r, device->DestroyShaderModule(vs).IsOk());
            H_CHECK(r, device->DestroyPipelineLayout(pl).IsOk());
            H_CHECK(r, device->DestroyBindGroupLayout(bgl).IsOk());
        }

        // 7. Non-virtual DevicePreflightHandle / PreflightFrame: bad segment 1 rejects whole frame
        //    with zero UploadRing consumption and zero device writes; valid 2-segment frame reserves & releases.
        {
            auto devRes = MakeDevice(alloc.Context(), 512);
            H_CHECK(r, devRes.IsOk());
            Unique<NullDevice> device = std::move(devRes.Value());

            const DevicePreflightHandle preflight = device->GetPreflightHandle();
            H_CHECK(r, preflight.IsValid() && preflight.epoch == device->GetEpoch());

            const BufferHandle upBuf =
                    device->CreateBuffer(MakeBufferDesc(128, BufferUsage::CopyDst | BufferUsage::Vertex)).Value();
            const BufferHandle tempSrc =
                    device->CreateBuffer(MakeBufferDesc(64, BufferUsage::CopySrc | BufferUsage::Vertex)).Value();

            // Segment 0: valid empty command buffer.
            CommandEncoder enc0 = std::move(MakeEncoder(*device, alloc.Context()).Value());
            CommandBuffer seg0 = std::move(enc0.Finish().Value());
            // Segment 1: copy referencing tempSrc (which we destroy after seal!).
            CommandEncoder enc1 = std::move(MakeEncoder(*device, alloc.Context()).Value());
            H_CHECK(r, enc1.CopyBufferToBuffer(tempSrc, 0, upBuf, 0, 32).IsOk());
            CommandBuffer seg1Bad = std::move(enc1.Finish().Value());
            H_CHECK(r, device->DestroyBuffer(tempSrc).IsOk());

            PlannedSegmentDesc badSegs[2] = {{&seg0, 0u}, {&seg1Bad, 1u}};
            PlannedUploadDesc up0{};
            up0.segmentIndex = 0;
            up0.uploadIndex = 0;
            up0.commandByteOffset = kInvalidIndex32;
            up0.kind = ResourceKind::Buffer;
            up0.handleRaw = upBuf.value;
            up0.byteOffset = 0;
            up0.byteSize = 64;

            FramePreflightRequest badReq{};
            badReq.frameId = 42u;
            badReq.expectedEpoch = device->GetEpoch();
            badReq.segments = Span<const PlannedSegmentDesc>(badSegs, 2);
            badReq.uploads = Span<const PlannedUploadDesc>(&up0, 1);

            const size_t usedBefore = device->GetUploadRing().UsedBytes();
            const Result<FramePreflightResult> badRes = preflight.Preflight(badReq);
            H_CHECK(r, badRes.IsOk() && !badRes.Value().ok && badRes.Value().reservationId == 0u &&
                               badRes.Value().firstError.segmentIndex == 1u &&
                               badRes.Value().firstError.code == ErrorCode::InvalidHandle &&
                               badRes.Value().firstError.commandByteOffset == 0u &&
                               badRes.Value().firstError.resourceHandle == tempSrc.value &&
                               device->GetUploadRing().UsedBytes() == usedBefore &&
                               device->Stats().submissionsSucceeded == 0u);

            // Valid 2-segment request succeeds and enforces single active reservation until released.
            PlannedSegmentDesc goodSegs[2] = {{&seg0, 0u}, {&seg0, 1u}};
            FramePreflightRequest goodReq = badReq;
            goodReq.segments = Span<const PlannedSegmentDesc>(goodSegs, 2);
            const Result<FramePreflightResult> goodRes = preflight.Preflight(goodReq);
            H_CHECK(r, goodRes.IsOk() && goodRes.Value().ok && goodRes.Value().reservationId != 0u &&
                               goodRes.Value().reservedUploadBytes == 64u);
            H_ERR(r, preflight.Preflight(goodReq), ErrorCode::InvalidState);
            preflight.Release(goodRes.Value().reservationId);
            const Result<FramePreflightResult> retryRes = preflight.Preflight(goodReq);
            H_CHECK(r, retryRes.IsOk() && retryRes.Value().ok);
            preflight.Release(retryRes.Value().reservationId);

            // Five writes fit by byte count but the second one needs three
            // bytes of padding. Trial placement must leave no active segments.
            PlannedUploadDesc writes[5] = {up0, up0, up0, up0, up0};
            writes[0].byteSize = 1;
            writes[1].byteSize = 128;
            writes[2].byteSize = 128;
            writes[3].byteSize = 128;
            writes[4].byteSize = 127;
            writes[4].segmentIndex = 1;
            writes[4].uploadIndex = 4;
            goodReq.uploads = Span<const PlannedUploadDesc>(writes, 5);
            const Result<FramePreflightResult> padded = preflight.Preflight(goodReq);
            const UploadRing& ring = device->GetUploadRing();
            H_CHECK(r, padded.IsOk() && !padded.Value().ok &&
                               padded.Value().firstError.code == ErrorCode::OutOfCapacity &&
                               padded.Value().firstError.uploadIndex == 4u &&
                               padded.Value().firstError.segmentIndex == 1u &&
                               ring.UsedBytes() == 0 && ring.Cursor() == 0 && ring.FailureCount() == 0 &&
                               ring.InFlightCount() == 0 && ring.WrapCount() == 0);
            writes[4].byteSize = 124;
            const Result<FramePreflightResult> exact = preflight.Preflight(goodReq);
            H_CHECK(r, exact.IsOk() && exact.Value().ok && ring.UsedBytes() == 0 && ring.Cursor() == 0);
            preflight.Release(exact.Value().reservationId);

            const TextureHandle tex = device->CreateTexture(
                    MakeTexture2DDesc(16, 16, Format::RGBA8Unorm, TextureUsage::Sampled, 2, 2)).Value();
            Barrier valid{};
            valid.kind = ResourceKind::Buffer;
            valid.handle = upBuf.value;
            valid.bufferSize = 128;
            valid.srcStageMask = PipelineStage::Transfer;
            valid.srcAccessMask = AccessFlags::TransferWrite;
            valid.dstStageMask = PipelineStage::VertexInput;
            valid.dstAccessMask = AccessFlags::VertexBufferRead;
            Barrier invalid[4] = {valid, valid, valid, valid};
            invalid[0].bufferOffset = UINT64_MAX;
            for (size_t i = 1; i < 4; ++i) {
                invalid[i].kind = ResourceKind::Texture;
                invalid[i].handle = tex.value;
            }
            invalid[1].baseMipLevel = 2;
            invalid[2].layerCount = UINT32_MAX;
            invalid[3].aspect = TextureAspect::Depth;
            for (const Barrier& bad : invalid) {
                CommandEncoder encoder = std::move(MakeEncoder(*device, alloc.Context()).Value());
                H_CHECK(r, encoder.RecordBarriers(Span<const Barrier>(&valid, 1)).IsOk());
                H_CHECK(r, encoder.RecordBarriers(Span<const Barrier>(&bad, 1)).IsOk());
                CommandBuffer badTail = std::move(encoder.Finish().Value());
                goodSegs[1].commandBuffer = &badTail;
                const Result<FramePreflightResult> rejected = preflight.Preflight(goodReq);
                H_CHECK(r, rejected.IsOk() && !rejected.Value().ok &&
                                   rejected.Value().firstError.code == ErrorCode::InvalidArgument &&
                                   rejected.Value().firstError.commandByteOffset ==
                                           CommandRecordStride(sizeof(CommandBarriersPayload)) &&
                                   rejected.Value().firstError.resourceKind == bad.kind &&
                                   rejected.Value().firstError.resourceHandle == bad.handle &&
                                   ring.UsedBytes() == 0 && device->Stats().submissionsSucceeded == 0u);
            }
            H_CHECK(r, device->DestroyTexture(tex).IsOk());
            H_CHECK(r, device->DestroyBuffer(upBuf).IsOk());
        }

        // 8. Security & bounds hardening regressions (#291):
        //    epoch > kHandleEpochMask, null-Span WriteBuffer, MSAA+mipLevels=0,
        //    Cube layerCount!=6, UploadRing zero-epoch token, overlapping texture unit remap.
        {
            // Epoch > kHandleEpochMask rejected by ResourceTable, BackendObjectTable, and UploadRing.
            ResourceTable<BufferTag, u32> badTable;
            H_ERR(r, badTable.Initialize(alloc.Context(), 8, kHandleEpochMask + 1u, 16), ErrorCode::InvalidArgument);
            BackendObjectTable<BufferTag, u32> badIdx;
            H_ERR(r, badIdx.Initialize(alloc.Context(), 8, kHandleEpochMask + 1u, 16, 8), ErrorCode::InvalidArgument);
            UploadRing badRing;
            H_ERR(r, badRing.Initialize(alloc.Context(), 256, kHandleEpochMask + 1u, 4), ErrorCode::InvalidArgument);

            // UploadRing rejects non-zero value with zero epoch (prevents permanent segment leak).
            UploadRing ring;
            H_CHECK(r, ring.Initialize(alloc.Context(), 256, 3u, 4).IsOk());
            UploadAllocation ua{};
            H_ERR(r, ring.Allocate(16, 4, SubmissionToken{1u, 0u}, ua), ErrorCode::CrossContext);
            H_ERR(r, ring.Allocate(16, 4, SubmissionToken{0u, 3u}, ua), ErrorCode::InvalidArgument);
            H_CHECK(r, ring.InFlightCount() == 0u && ring.UsedBytes() == 0u);
            ring.Release();

            // MSAA + mipLevels=0 (>1x1) rejected; Cube with 12 layers rejected; unknown MemoryType rejected.
            Limits lim{};
            TextureDesc msaaMip0 = MakeTexture2DDesc(16, 16, Format::RGBA8Unorm, TextureUsage::ColorAttachment, 0, 1);
            msaaMip0.sampleCount = 4;
            NormalizedTextureDesc normTex{};
            H_ERR(r, NormalizeTextureDesc(msaaMip0, lim, normTex), ErrorCode::InvalidArgument);

            TextureDesc cube12 = MakeTexture2DDesc(16, 16, Format::RGBA8Unorm, TextureUsage::Sampled, 1, 12);
            H_CHECK(r, NormalizeTextureDesc(cube12, lim, normTex).IsOk());
            TextureViewDesc badCube{};
            badCube.viewType = TextureViewType::Cube;
            badCube.range.layerCount = 12;
            NormalizedTextureViewDesc normView{};
            H_ERR(r, NormalizeTextureViewDesc(normTex, badCube, normView), ErrorCode::InvalidArgument);
            badCube.viewType = TextureViewType::CubeArray;
            H_CHECK(r, NormalizeTextureViewDesc(normTex, badCube, normView).IsOk());

            BufferDesc badMem = MakeBufferDesc(64, BufferUsage::Vertex);
            badMem.memory = static_cast<MemoryType>(99);
            NormalizedBufferDesc normBuf{};
            H_ERR(r, NormalizeBufferDesc(badMem, lim, normBuf), ErrorCode::InvalidArgument);

            // ARR-01 canonicalizes nullptr to an empty write (GPU-01).
            auto devRes = MakeDevice(alloc.Context(), 512);
            H_CHECK(r, devRes.IsOk());
            Unique<NullDevice> device = std::move(devRes.Value());
            const BufferHandle wbBuf =
                    device->CreateBuffer(MakeBufferDesc(64, BufferUsage::CopyDst | BufferUsage::Vertex)).Value();
            const Span<const u8> emptyWrite(nullptr, 16);
            H_CHECK(r, emptyWrite.IsEmpty() && device->WriteBuffer(wbBuf, 0, emptyWrite).IsOk());
            const u8 bytes[16]{};
            H_ERR(r, device->WriteBuffer(wbBuf, 49, Span<const u8>(bytes, 16)), ErrorCode::InvalidArgument);
            H_CHECK(r, device->GetUploadRing().UsedBytes() == 0u);
            H_CHECK(r, device->DestroyBuffer(wbBuf).IsOk());

            // Logical image/sampler pairs share physical stage capacity.
            // The ninth image or sampler must still fail independently.
            BindingLayoutEntry entries[16]{};
            for (u32 i = 0; i < 16; ++i) {
                entries[i].binding = i;
                entries[i].visibility = ShaderStage::Fragment;
                entries[i].type = i < 8 ? BindingType::SampledTexture : BindingType::Sampler;
            }
            BindGroupLayoutDesc eightPairs{};
            eightPairs.entries = Span<const BindingLayoutEntry>(entries, 16);
            const Result<BindGroupLayoutHandle> paired = device->CreateBindGroupLayout(eightPairs);
            H_CHECK(r, paired.IsOk());
            entries[0].count = 2;
            H_ERR(r, device->CreateBindGroupLayout(eightPairs), ErrorCode::OutOfCapacity);
            entries[0].count = 1;
            entries[8].count = 2;
            H_ERR(r, device->CreateBindGroupLayout(eightPairs), ErrorCode::OutOfCapacity);
            H_CHECK(r, paired.IsOk() && device->DestroyBindGroupLayout(paired.Value()).IsOk());
        }
    }
    r.RecordAllocator(alloc);
}

void CaseDefer06Round6NullDeviceReleaseOwnerUploadRingAndOom(SuiteRunner& r) {
    TrackingAllocator alloc;
    {
        // 1. NullSurface zero-extent construction & Recover() state transitions.
        {
            NullSurface zeroW(Extent2D{0u, 64u}, Format::RGBA8Unorm);
            NullSurface zeroH(Extent2D{64u, 0u}, Format::RGBA8Unorm);
            H_CHECK(r, zeroW.State() == SurfaceState::Minimized && zeroH.State() == SurfaceState::Minimized);
            zeroW.Recover();
            H_CHECK(r, zeroW.State() == SurfaceState::Minimized);
            zeroW.SetExtent(64u, 64u);
            zeroW.Recover();
            H_CHECK(r, zeroW.State() == SurfaceState::Active);
            zeroW.SetLost();
            H_CHECK(r, zeroW.State() == SurfaceState::Lost);
            zeroW.SetExtent(0u, 64u);
            zeroW.Recover();
            H_CHECK(r, zeroW.State() == SurfaceState::Minimized);
        }

        // 2. NullDevice::Create guards (maxFramesInFlight == 0, invalid allocator, deterministic OOM sweep).
        {
            DeviceDesc badFrames{};
            badFrames.maxFramesInFlight = 0u;
            H_ERR(r, NullDevice::Create(alloc.Context(), badFrames), ErrorCode::InvalidArgument);
            DeviceDesc okDesc{};
            okDesc.uploadRingBytes = 512;
            H_ERR(r, NullDevice::Create(AllocatorContext{}, okDesc), ErrorCode::InvalidArgument);

            const uint64_t blocksBefore = alloc.ActiveBlocks();
            for (u64 failOffset = 1u; failOffset <= 12u; ++failOffset) {
                alloc.FailOnAttempt(alloc.Attempts() + failOffset);
                Result<Unique<NullDevice>> oomDev = NullDevice::Create(alloc.Context(), okDesc);
                alloc.AllowAll();
                if (oomDev.IsErr()) {
                    H_ERR(r, oomDev, ErrorCode::OutOfMemory);
                    H_CHECK(r, alloc.ActiveBlocks() == blocksBefore);
                } else {
                    H_CHECK(r, oomDev.Value()->WaitIdle().IsOk());
                    break;
                }
            }
            H_CHECK(r, alloc.ActiveBlocks() == blocksBefore);
        }

        // 3. SimulateNextSubmitFailure / SimulateNextSubmitPartialFailure mutual exclusion, ErrorCode::Ok normalization,
        //    and FormatTrace transactional OOM preservation.
        {
            auto devRes = MakeDevice(alloc.Context(), 512);
            H_CHECK(r, devRes.IsOk());
            Unique<NullDevice> device = std::move(devRes.Value());

            const BufferHandle b =
                    device->CreateBuffer(MakeBufferDesc(64, BufferUsage::Vertex | BufferUsage::CopyDst)).Value();
            CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context(), 4096).Value());
            CommandBuffer emptyCmd = std::move(enc.Finish().Value());

            // SimulateNextSubmitFailure(ErrorCode::Ok) normalizes to InternalError.
            device->SimulateNextSubmitFailure(ErrorCode::Ok);
            H_ERR(r, device->Submit(emptyCmd), ErrorCode::InternalError);

            // Setting partial failure overrides prior full failure; injected code resets after consumption.
            device->SimulateNextSubmitFailure(ErrorCode::DeviceLost);
            device->SimulateNextSubmitPartialFailure(0u, ErrorCode::Canceled);
            H_ERR(r, device->Submit(emptyCmd), ErrorCode::Canceled);
            // Re-submitting emptyCmd now sees partial-execution lockout; fresh command succeeds with no stale injected error!
            CommandEncoder enc2 = std::move(MakeEncoder(*device, alloc.Context(), 4096).Value());
            CommandBuffer freshCmd = std::move(enc2.Finish().Value());
            H_CHECK(r, device->Submit(freshCmd).IsOk());

            // Setting full failure overrides prior partial failure.
            device->SimulateNextSubmitPartialFailure(0u, ErrorCode::Canceled);
            device->SimulateNextSubmitFailure(ErrorCode::IOError);
            H_ERR(r, device->Submit(freshCmd), ErrorCode::IOError);
            H_CHECK(r, !device->IsCommandBufferPartiallyExecuted(freshCmd.Id()));
            H_CHECK(r, device->Submit(freshCmd).IsOk());

            // FormatTrace OOM transactional preservation: prior content in outTrace must remain intact on OOM!
            String trace(alloc.Context());
            H_CHECK(r, trace.TryAssign(StringView("PRESERVED_TRACE")));
            H_ERR(r, device->FormatTrace(AllocatorContext{}, trace), ErrorCode::InvalidArgument);
            H_CHECK(r, trace.View() == StringView("PRESERVED_TRACE"));

            alloc.FailOnAttempt(alloc.Attempts() + 1u);
            const Result<void> traceOom = device->FormatTrace(alloc.Context(), trace);
            alloc.AllowAll();
            H_ERR(r, traceOom, ErrorCode::OutOfMemory);
            H_CHECK(r, trace.View() == StringView("PRESERVED_TRACE"));

            H_CHECK(r, device->FormatTrace(alloc.Context(), trace).IsOk());
            H_CHECK(r, trace.Size() > 16u && trace.View() != StringView("PRESERVED_TRACE"));

            H_CHECK(r, device->DestroyBuffer(b).IsOk());
            H_CHECK(r, device->WaitIdle().IsOk());
        }

        // 4. DeviceReleaseOwner Round 6 hardening: malformed/cross-epoch/zero-thread guards,
        //    Initialize OOM rollback, live-dependency Release rollback & retry, and cross-thread FlushOwnerThread retry.
        {
            auto dev1Res = MakeDevice(alloc.Context(), 512);
            auto dev2Res = MakeDevice(alloc.Context(), 512);
            H_CHECK(r, dev1Res.IsOk() && dev2Res.IsOk());
            Unique<NullDevice> dev1 = std::move(dev1Res.Value());
            Unique<NullDevice> dev2 = std::move(dev2Res.Value());

            constexpr u64 kOwner = 111u;
            constexpr u64 kWorker = 222u;

            DeviceReleaseOwner owner;
            H_ERR(r, owner.Initialize(*dev1, 0u, alloc.Context()), ErrorCode::InvalidArgument);
            H_ERR(r, owner.Initialize(*dev1, kOwner, AllocatorContext{}), ErrorCode::InvalidArgument);
            H_CHECK(r, owner.Initialize(*dev1, kOwner, alloc.Context()).IsOk());

            // OOM on re-Initialize preserves existing owner state cleanly.
            alloc.FailOnAttempt(alloc.Attempts() + 1u);
            H_ERR(r, owner.Initialize(*dev2, kWorker, alloc.Context()), ErrorCode::OutOfMemory);
            alloc.AllowAll();
            H_CHECK(r, owner.OwnerThreadId() == kOwner);

            const BufferHandle buf1 = dev1->CreateBuffer(MakeBufferDesc(256, BufferUsage::Uniform)).Value();
            const BufferHandle buf2 = dev1->CreateBuffer(MakeBufferDesc(256, BufferUsage::Uniform)).Value();
            const BufferHandle bufDead = dev1->CreateBuffer(MakeBufferDesc(64, BufferUsage::Vertex)).Value();
            const BufferHandle otherDevBuf = dev2->CreateBuffer(MakeBufferDesc(64, BufferUsage::Vertex)).Value();

            // Malformed kinds/handles & cross-device epoch rejected.
            H_ERR(r, owner.Track(static_cast<ResourceKind>(99), buf1.value), ErrorCode::InvalidArgument);
            H_ERR(r, owner.Track(ResourceKind::Buffer, 0u), ErrorCode::InvalidArgument);
            H_ERR(r, owner.Track(ResourceKind::Buffer, UINT64_C(0x0000000000000001)), ErrorCode::InvalidHandle);
            H_ERR(r, owner.Track(ResourceKind::Buffer, otherDevBuf.value), ErrorCode::CrossContext);
            H_ERR(r, owner.Retain(ResourceKind::Buffer, otherDevBuf.value), ErrorCode::CrossContext);
            H_CHECK(r, owner.Release(ResourceKind::Buffer, buf1.value, 0u) == ReleaseDisposition::Invalid);
            H_CHECK(r, owner.Release(ResourceKind::Buffer, otherDevBuf.value, kOwner) == ReleaseDisposition::Invalid);
            H_CHECK(r, owner.FlushOwnerThread(0u) == 0u);
            H_CHECK(r, owner.CpuRefCount(ResourceKind::Buffer, otherDevBuf.value) == 0u);

            // Bind buf1 and buf2 into live BindGroups so DestroyResource fails InvalidState while bound!
            BindingLayoutEntry bglEntry{0, BindingType::UniformBuffer, ShaderStage::Vertex, 1};
            BindGroupLayoutDesc bglDesc{};
            bglDesc.entries = Span<const BindingLayoutEntry>(&bglEntry, 1);
            const BindGroupLayoutHandle bgl = dev1->CreateBindGroupLayout(bglDesc).Value();
            BindGroupEntry e1{0, BindGroupResource::FromBuffer(buf1, 0, 256)};
            BindGroupEntry e2{0, BindGroupResource::FromBuffer(buf2, 0, 256)};
            BindGroupDesc bg1Desc{};
            bg1Desc.layout = bgl;
            bg1Desc.entries = Span<const BindGroupEntry>(&e1, 1);
            BindGroupDesc bg2Desc{};
            bg2Desc.layout = bgl;
            bg2Desc.entries = Span<const BindGroupEntry>(&e2, 1);
            const BindGroupHandle bg1 = dev1->CreateBindGroup(bg1Desc).Value();
            const BindGroupHandle bg2 = dev1->CreateBindGroup(bg2Desc).Value();

            H_CHECK(r, owner.Track(ResourceKind::Buffer, buf1.value).IsOk());
            H_CHECK(r, owner.Track(ResourceKind::Buffer, buf2.value).IsOk());
            H_CHECK(r, owner.Track(ResourceKind::Buffer, bufDead.value).IsOk());

            // Owner-thread Release while bound fails Invalid AND restores EntryState::Active (refCount==1) for retry!
            H_CHECK(r, owner.Release(ResourceKind::Buffer, buf1.value, kOwner) == ReleaseDisposition::Invalid);
            H_CHECK(r, owner.CpuRefCount(ResourceKind::Buffer, buf1.value) == 1u && dev1->LiveBufferCount() == 3u);
            H_CHECK(r, dev1->DestroyBindGroup(bg1).IsOk());
            H_CHECK(r, owner.Release(ResourceKind::Buffer, buf1.value, kOwner) == ReleaseDisposition::ReturnedToDevice);
            H_CHECK(r, owner.CpuRefCount(ResourceKind::Buffer, buf1.value) == 0u && dev1->LiveBufferCount() == 2u);

            // Cross-thread Release while bound defers to ownerQueue; FlushOwnerThread retains retryable failure!
            H_CHECK(r, owner.Release(ResourceKind::Buffer, buf2.value, kWorker) ==
                               ReleaseDisposition::DeferredToOwnerThread);
            // Also destroy bufDead directly on dev1 then cross-thread release it -> Flush drops permanent InvalidHandle!
            H_CHECK(r, dev1->DestroyBuffer(bufDead).IsOk());
            H_CHECK(r, owner.Release(ResourceKind::Buffer, bufDead.value, kWorker) ==
                               ReleaseDisposition::DeferredToOwnerThread);
            H_CHECK(r, owner.PendingCrossThreadReleases() == 2u);

            // Flush drops bufDead (InvalidHandle) and retains buf2 (InvalidState because bg2 still live)!
            H_CHECK(r, owner.FlushOwnerThread(kOwner) == 0u);
            H_CHECK(r, owner.PendingCrossThreadReleases() == 1u && dev1->LiveBufferCount() == 1u);

            // Destroy bg2, then retry FlushOwnerThread -> succeeds and drains to 0!
            H_CHECK(r, dev1->DestroyBindGroup(bg2).IsOk());
            H_CHECK(r, owner.FlushOwnerThread(kOwner) == 1u);
            H_CHECK(r, owner.PendingCrossThreadReleases() == 0u && dev1->LiveBufferCount() == 0u);

            H_CHECK(r, dev1->DestroyBindGroupLayout(bgl).IsOk());
            H_CHECK(r, dev2->DestroyBuffer(otherDevBuf).IsOk());
            H_CHECK(r, dev1->WaitIdle().IsOk() && dev2->WaitIdle().IsOk());
        }

        // 5. UploadRing Round 6 overflow, retire/collect epoch guards, Release counter reset, and Initialize OOM rollback.
        {
            UploadRing ring;
            H_CHECK(r, ring.Initialize(alloc.Context(), 256u, 5u, 4u).IsOk());
            UploadAllocation a1{};
            H_CHECK(r, ring.Allocate(64u, 16u, SubmissionToken{1u, 5u}, a1).IsOk());
            H_CHECK(r, ring.UsedBytes() == 64u && ring.FreeBytes() == 192u && ring.InFlightCount() == 1u);

            // Transactional Initialize OOM rollback preserves existing ring buffer and active segment!
            alloc.FailOnAttempt(alloc.Attempts() + 1u);
            H_ERR(r, ring.Initialize(alloc.Context(), 512u, 6u, 8u), ErrorCode::OutOfMemory);
            alloc.AllowAll();
            H_CHECK(r, ring.CapacityBytes() == 256u && ring.DeviceEpoch() == 5u && ring.UsedBytes() == 64u &&
                               ring.InFlightCount() == 1u);

            // Allocate clears out on failure; guards against alignment overflow near SIZE_MAX, zero size, bad align.
            UploadAllocation outDirty{};
            outDirty.offset = 123u;
            outDirty.sizeBytes = 456u;
            H_ERR(r, ring.Allocate(0u, 16u, SubmissionToken{2u, 5u}, outDirty), ErrorCode::InvalidArgument);
            H_CHECK(r, outDirty.offset == 0u && outDirty.sizeBytes == 0u && outDirty.mapped == nullptr);
            H_ERR(r, ring.Allocate(16u, 0u, SubmissionToken{2u, 5u}, outDirty), ErrorCode::InvalidArgument);
            H_ERR(r, ring.Allocate(16u, 3u, SubmissionToken{2u, 5u}, outDirty), ErrorCode::InvalidArgument);
            // Alignment > 65536 (including hugeAlign) rejected InvalidArgument; max valid alignment (65536) wraps to 0
            // and fails OutOfCapacity cleanly because offset 0 is occupied by a1.
            const size_t hugeAlign = (static_cast<size_t>(1) << (sizeof(size_t) * 8u - 1u));
            H_ERR(r, ring.Allocate(16u, 131072u, SubmissionToken{2u, 5u}, outDirty), ErrorCode::InvalidArgument);
            H_ERR(r, ring.Allocate(16u, hugeAlign, SubmissionToken{2u, 5u}, outDirty), ErrorCode::InvalidArgument);
            H_ERR(r, ring.Allocate(16u, 65536u, SubmissionToken{2u, 5u}, outDirty), ErrorCode::OutOfCapacity);

            // Retire guards: zero token value (epoch 0 -> InvalidArgument, wrong epoch -> CrossContext), wrong epoch -> CrossContext, unknown offset -> NotFound.
            H_ERR(r, ring.Retire(a1.offset, SubmissionToken{0u, 0u}), ErrorCode::InvalidArgument);
            H_ERR(r, ring.Retire(a1.offset, SubmissionToken{0u, 9u}), ErrorCode::CrossContext);
            H_ERR(r, ring.Retire(a1.offset, SubmissionToken{1u, 9u}), ErrorCode::CrossContext);
            H_ERR(r, ring.Retire(128u, SubmissionToken{1u, 5u}), ErrorCode::NotFound);

            // CollectCompleted with wrong epoch does NOT reclaim segment; correct epoch reclaims cleanly.
            H_CHECK(r, ring.CollectCompleted(SubmissionToken{99u, 9u}) == 0u && ring.InFlightCount() == 1u);
            H_CHECK(r, ring.CollectCompleted(SubmissionToken{1u, 5u}) == 1u && ring.InFlightCount() == 0u &&
                               ring.UsedBytes() == 0u);

            // Release resets wrapCount & failureCount cleanly.
            H_CHECK(r, ring.FailureCount() > 0u);
            ring.Release();
            H_CHECK(r, ring.CapacityBytes() == 0u && ring.UsedBytes() == 0u && ring.FreeBytes() == 0u &&
                               ring.WrapCount() == 0u && ring.FailureCount() == 0u);
        }

        // 6. CommandEncoder::Initialize OOM rollback & IEEE-754 IsFinite clear-color/viewport check (>1e30f allowed, NaN/Inf rejected).
        {
            auto devRes = MakeDevice(alloc.Context(), 512);
            H_CHECK(r, devRes.IsOk());
            Unique<NullDevice> device = std::move(devRes.Value());

            const TextureHandle tex =
                    device->CreateTexture(MakeTexture2DDesc(16, 16, Format::RGBA8Unorm, TextureUsage::ColorAttachment))
                            .Value();
            const TextureViewHandle view = device->CreateTextureView(tex, TextureViewDesc{}).Value();

            CommandEncoder enc = std::move(MakeEncoder(*device, alloc.Context(), 4096).Value());
            // Re-Initialize with larger arena under OOM fails cleanly and leaves encoder initialized & usable!
            CommandEncoderDescriptor bigDesc{};
            bigDesc.arenaCapacityBytes = 65536;
            alloc.FailOnAttempt(alloc.Attempts() + 1u);
            H_ERR(r, enc.Initialize(*device, alloc.Context(), bigDesc), ErrorCode::OutOfMemory);
            alloc.AllowAll();

            // Large finite clear color (1e35f) is accepted by IEEE-754 bit-check; NaN and +/-Inf rejected.
            const u32 nanBits = 0x7FC00000u;
            const u32 infBits = 0x7F800000u;
            float nanF = 0.0f;
            float infF = 0.0f;
            memcpy(&nanF, &nanBits, sizeof(float));
            memcpy(&infF, &infBits, sizeof(float));

            RenderPassColorAttachment badAtt{};
            badAtt.view = view;
            badAtt.loadOp = LoadOp::Clear;
            badAtt.storeOp = StoreOp::Store;
            badAtt.clearValue = {nanF, 0.0f, 0.0f, 1.0f};
            RenderPassDesc pass{};
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&badAtt, 1);
            H_ERR(r, enc.BeginRenderPass(pass), ErrorCode::InvalidArgument);

            badAtt.clearValue = {infF, 0.0f, 0.0f, 1.0f};
            H_ERR(r, enc.BeginRenderPass(pass), ErrorCode::InvalidArgument);

            badAtt.clearValue = {1.0e35f, -1.0e35f, 0.0f, 1.0f};
            H_CHECK(r, enc.BeginRenderPass(pass).IsOk());
            H_CHECK(r, enc.EndRenderPass().IsOk());
            H_CHECK(r, enc.Finish().IsOk());

            H_CHECK(r, device->DestroyTextureView(view).IsOk());
            H_CHECK(r, device->DestroyTexture(tex).IsOk());
            H_CHECK(r, device->WaitIdle().IsOk());
        }
    }
    r.RecordAllocator(alloc);
}

} // namespace

} // namespace nova::rhi::harden

int main() {
    using namespace nova::rhi::harden;

    SuiteRunner runner;

    // Section 1: UNINIT
    runner.BeginSection();
    runner.BeginCase("UNINIT_01_buffer_intervals_and_oracle");
    CaseUninit01BufferIntervalsAndOracle(runner);
    runner.EndCase();
    runner.BeginCase("UNINIT_02_texture_subresources_discard_and_rollback");
    CaseUninit02TextureSubresourcesDiscardAndRollback(runner);
    runner.EndCase();
    const uint64_t uninitHash = runner.currentHash;

    // Section 2: FORMAT
    runner.BeginSection();
    runner.BeginCase("FORMAT_01_pass_and_pipeline_mismatch_matrix");
    CaseFormat01PassAndPipelineMismatchMatrix(runner);
    runner.EndCase();
    runner.BeginCase("FORMAT_02_descriptor_creation_and_boundary_guards");
    CaseFormat02DescriptorCreationAndBoundaryGuards(runner);
    runner.EndCase();
    runner.BeginCase("FORMAT_03_readback_overflow_and_tier_guards");
    CaseFormat03ReadbackOverflowAndTierGuards(runner);
    runner.EndCase();
    const uint64_t formatHash = runner.currentHash;

    // Section 3: HANDLE
    runner.BeginSection();
    runner.BeginCase("HANDLE_01_all_eleven_kinds_and_dependency_guards");
    CaseHandle01AllElevenKindsAndDependencyGuards(runner);
    runner.EndCase();
    runner.BeginCase("HANDLE_02_anti_aba_cross_device_and_mid_flight_destroy");
    CaseHandle02AntiAbaCrossDeviceAndMidFlightDestroy(runner);
    runner.EndCase();
    const uint64_t handleHash = runner.currentHash;

    // Section 4: DEFER
    runner.BeginSection();
    runner.BeginCase("DEFER_01_multi_submission_fifo_and_slot_reuse");
    CaseDefer01MultiSubmissionFifoAndSlotReuse(runner);
    runner.EndCase();
    runner.BeginCase("DEFER_02_queue_bounds_compaction_saturation_and_upload_ring");
    CaseDefer02QueueBoundsCompactionSaturationAndUploadRing(runner);
    runner.EndCase();
    runner.BeginCase("DEFER_03_cross_thread_release_owner_and_teardown_leak");
    CaseDefer03CrossThreadReleaseOwnerAndTeardownLeak(runner);
    runner.EndCase();
    runner.BeginCase("DEFER_04_c07_lifecycle_partial_fail_gen_exhaust_and_retry");
    CaseDefer04C07LifecyclePartialFailGenExhaustAndRetry(runner);
    runner.EndCase();
    runner.BeginCase("DEFER_05_g02_budgeted_tables_backend_isolation_sampler_and_pipeline");
    CaseDefer05G02BudgetedTablesBackendIsolationSamplerAndPipeline(runner);
    runner.EndCase();
    runner.BeginCase("DEFER_06_round6_null_device_release_owner_upload_ring_and_oom");
    CaseDefer06Round6NullDeviceReleaseOwnerUploadRingAndOom(runner);
    runner.EndCase();
    const uint64_t deferHash = runner.currentHash;

    uint64_t overallHash = kFnvOffsetBasis;
    overallHash = MixHash(overallHash, uninitHash);
    overallHash = MixHash(overallHash, formatHash);
    overallHash = MixHash(overallHash, handleHash);
    overallHash = MixHash(overallHash, deferHash);
    overallHash = MixHash(overallHash, runner.totalChecks);
    overallHash = MixHash(overallHash, runner.totalFailures);

    printf("SUMMARY cases=%llu failed_cases=%llu checks=%llu failures=%llu allocs=%llu frees=%llu leaks=%llu "
           "uninit_hash=%016llx format_hash=%016llx handle_hash=%016llx defer_hash=%016llx overall_hash=%016llx\n",
           static_cast<unsigned long long>(runner.totalCases),
           static_cast<unsigned long long>(runner.failedCases),
           static_cast<unsigned long long>(runner.totalChecks),
           static_cast<unsigned long long>(runner.totalFailures),
           static_cast<unsigned long long>(runner.totalAllocs),
           static_cast<unsigned long long>(runner.totalFrees),
           static_cast<unsigned long long>(runner.totalLeaks),
           static_cast<unsigned long long>(uninitHash),
           static_cast<unsigned long long>(formatHash),
           static_cast<unsigned long long>(handleHash),
           static_cast<unsigned long long>(deferHash),
           static_cast<unsigned long long>(overallHash));

    return (runner.totalFailures == 0 && runner.totalLeaks == 0) ? 0 : 1;
}

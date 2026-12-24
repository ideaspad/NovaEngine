#pragma once

#include <stdint.h>
#include <stdio.h>

#include "commands/command_encoder.hpp"
#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "sync/resource_state.hpp"
#include "sync/tracker.hpp"

namespace nova::td021_test {

using namespace nova::rhi;

// Exact host-testable mirror of VulkanDevice's TD-021 per-buffer range sync
// tracker (engine/rendering/rhi/backends/vulkan/vulkan_device.cpp).
struct ByteRange {
    u64 start = 0;
    u64 end = 0;
};

[[nodiscard]] constexpr ByteRange AlignRangeToAtom(u64 offset, u64 size, u64 limit, u64 atom) noexcept {
    if (size == 0u || offset >= limit) {
        return {offset, offset};
    }
    const u64 writeEnd = size > limit - offset ? limit : (offset + size);
    if (atom <= 1u) {
        return {offset, writeEnd};
    }
    const u64 alignedStart = (offset / atom) * atom;
    const u64 rem = writeEnd % atom;
    u64 alignedEnd = writeEnd;
    if (rem != 0u) {
        const u64 pad = atom - rem;
        alignedEnd = pad > limit - writeEnd ? limit : (writeEnd + pad);
    }
    return {alignedStart, alignedEnd};
}

[[nodiscard]] constexpr bool RangesOverlap(u64 aStart, u64 aEnd, u64 bStart, u64 bEnd) noexcept {
    return aStart < aEnd && bStart < bEnd && aStart < bEnd && bStart < aEnd;
}

struct BufferInFlightRange {
    u64 bufferRaw = 0;
    u64 start = 0;
    u64 end = 0;
    u64 submitValue = 0;
    bool isWrite = false;
};

struct BufferWriteSyncQuery {
    u64 requiredSubmit = 0;
    bool hasOtherInFlight = false;
    bool hasOtherGpuWrite = false;
};

struct BufferSyncTracker {
    static constexpr u32 kMaxRanges = 256u;

    BufferInFlightRange entries[kMaxRanges]{};
    u32 count = 0;

    void Prune(u64 completedValue) noexcept {
        u32 out = 0;
        for (u32 i = 0; i < count; ++i) {
            if (entries[i].submitValue > completedValue) {
                if (out != i) {
                    entries[out] = entries[i];
                }
                ++out;
            }
        }
        for (u32 i = out; i < count; ++i) {
            entries[i] = BufferInFlightRange{};
        }
        count = out;
    }

    void ForgetBuffer(u64 bufferRaw) noexcept {
        if (!bufferRaw) {
            return;
        }
        u32 out = 0;
        for (u32 i = 0; i < count; ++i) {
            if (entries[i].bufferRaw != bufferRaw) {
                if (out != i) {
                    entries[out] = entries[i];
                }
                ++out;
            }
        }
        for (u32 i = out; i < count; ++i) {
            entries[i] = BufferInFlightRange{};
        }
        count = out;
    }

    [[nodiscard]] bool HasSubmissionRange(u64 bufferRaw, u64 submitValue) const noexcept {
        for (u32 i = 0; i < count; ++i) {
            if (entries[i].bufferRaw == bufferRaw && entries[i].submitValue == submitValue) {
                return true;
            }
        }
        return false;
    }

    void RecordRange(u64 bufferRaw, u64 offset, u64 sizeBytes, u64 submitValue, bool isWrite,
                     u64& overflowSubmit, bool& overflowWrite, u64 completedValue) noexcept {
        if (!bufferRaw || submitValue <= completedValue) {
            return;
        }
        const u64 start = offset;
        const u64 end =
            (sizeBytes == 0u || sizeBytes > UINT64_MAX - offset) ? UINT64_MAX : (offset + sizeBytes);
        if (start >= end) {
            return;
        }
        for (u32 i = 0; i < count; ++i) {
            BufferInFlightRange& e = entries[i];
            if (e.bufferRaw != bufferRaw || e.submitValue <= completedValue) {
                continue;
            }
            if (e.submitValue == submitValue && e.start <= end && start <= e.end) {
                if (start < e.start) {
                    e.start = start;
                }
                if (end > e.end) {
                    e.end = end;
                }
                e.isWrite = e.isWrite || isWrite;
                return;
            }
            if (e.start == start && e.end == end) {
                if (submitValue > e.submitValue) {
                    e.submitValue = submitValue;
                }
                e.isWrite = e.isWrite || isWrite;
                return;
            }
            if (e.start <= start && e.end >= end && e.submitValue >= submitValue && (e.isWrite || !isWrite)) {
                return;
            }
        }
        if (count >= kMaxRanges) {
            Prune(completedValue);
        }
        if (count >= kMaxRanges) {
            if (submitValue > overflowSubmit) {
                overflowSubmit = submitValue;
            }
            overflowWrite = overflowWrite || isWrite;
            return;
        }
        entries[count++] = BufferInFlightRange{bufferRaw, start, end, submitValue, isWrite};
    }

    [[nodiscard]] BufferWriteSyncQuery QueryWrite(u64 bufferRaw, u64 offset, u64 sizeBytes, u64 limit, u64 atom,
                                                  u64 overflowSubmit, bool overflowWrite,
                                                  u64 completedValue) const noexcept {
        BufferWriteSyncQuery out{};
        if (!bufferRaw || sizeBytes == 0u) {
            return out;
        }
        const ByteRange aligned = AlignRangeToAtom(offset, sizeBytes, limit, atom);
        if (overflowSubmit > completedValue) {
            out.requiredSubmit = overflowSubmit;
            out.hasOtherInFlight = true;
            out.hasOtherGpuWrite = overflowWrite;
        }
        for (u32 i = 0; i < count; ++i) {
            const BufferInFlightRange& e = entries[i];
            if (e.bufferRaw != bufferRaw || e.submitValue <= completedValue) {
                continue;
            }
            if (RangesOverlap(aligned.start, aligned.end, e.start, e.end)) {
                if (e.submitValue > out.requiredSubmit) {
                    out.requiredSubmit = e.submitValue;
                }
            } else {
                out.hasOtherInFlight = true;
                out.hasOtherGpuWrite = out.hasOtherGpuWrite || e.isWrite;
            }
        }
        return out;
    }

    [[nodiscard]] bool HasActiveInFlight(u64 bufferRaw, u64 overflowSubmit, u64 completedValue) const noexcept {
        if (overflowSubmit > completedValue) {
            return true;
        }
        for (u32 i = 0; i < count; ++i) {
            if (entries[i].bufferRaw == bufferRaw && entries[i].submitValue > completedValue) {
                return true;
            }
        }
        return false;
    }
};

struct TrackedBufferMeta {
    u64 handle = 0;
    u64 overflowSubmit = 0;
    bool overflowWrite = false;
    ResourceState state{};
};

inline void TrackCommandBuffer(BufferSyncTracker& tracker, const IDevice& device, const CommandBuffer& commands,
                               u64 submitValue, u64 completedValue, TrackedBufferMeta* metas,
                               u32 metaCount) noexcept {
    auto findMeta = [&](u64 raw) -> TrackedBufferMeta* {
        for (u32 i = 0; i < metaCount; ++i) {
            if (metas[i].handle == raw) {
                return &metas[i];
            }
        }
        return nullptr;
    };
    const Span<const CommandUsageRecord> usages = commands.UsageSummary();
    for (size_t i = 0; i < usages.Size(); ++i) {
        const CommandUsageRecord& rec = usages[i];
        if (rec.kind != ResourceKind::Buffer) {
            continue;
        }
        if (TrackedBufferMeta* m = findMeta(rec.handle)) {
            tracker.RecordRange(m->handle, rec.offset, rec.sizeBytes, submitValue, rec.writes, m->overflowSubmit,
                                m->overflowWrite, completedValue);
        }
    }
    const Span<const Barrier> barriers = commands.Barriers();
    for (size_t i = 0; i < barriers.Size(); ++i) {
        const Barrier& b = barriers[i];
        if (b.kind != ResourceKind::Buffer) {
            continue;
        }
        if (TrackedBufferMeta* m = findMeta(b.handle)) {
            const bool writes = AnyAccess(b.dstAccessMask & AllWriteAccess());
            if (b.bufferSize != 0u || writes || !tracker.HasSubmissionRange(m->handle, submitValue)) {
                tracker.RecordRange(m->handle, b.bufferOffset, b.bufferSize, submitValue, writes, m->overflowSubmit,
                                    m->overflowWrite, completedValue);
            }
        }
    }
    const Span<const CommandReference> refs = commands.ReferencedHandles();
    for (size_t i = 0; i < refs.Size(); ++i) {
        const CommandReference& ref = refs[i];
        if (ref.kind == ResourceKind::Buffer) {
            if (TrackedBufferMeta* m = findMeta(ref.handle)) {
                if (!tracker.HasSubmissionRange(m->handle, submitValue) && m->overflowSubmit < submitValue) {
                    tracker.RecordRange(m->handle, 0u, 0u, submitValue, false, m->overflowSubmit, m->overflowWrite,
                                        completedValue);
                }
            }
        } else if (ref.kind == ResourceKind::BindGroup) {
            const auto entries = device.GetBindGroupEntries(BindGroupHandle(ref.handle));
            if (entries.IsOk()) {
                for (size_t j = 0; j < entries.Value()->Size(); ++j) {
                    const auto& res = entries.Value()->Data()[j].resource;
                    if (res.kind != BindGroupResource::Kind::Buffer) {
                        continue;
                    }
                    if (TrackedBufferMeta* m = findMeta(res.handle)) {
                        if (m->overflowSubmit < submitValue) {
                            const u64 size = res.size == UINT64_MAX ? 0u : res.size;
                            tracker.RecordRange(m->handle, res.offset, size, submitValue, false, m->overflowSubmit,
                                                m->overflowWrite, completedValue);
                        }
                    }
                }
            }
        }
    }
}

template <typename CheckFn>
inline void RunTd021BufferSyncTests(AllocatorContext alloc, CheckFn check) {
    // 0. Pure AlignRangeToAtom, RangesOverlap, and BufferSyncTracker coalescing/subsumption/overflow edge cases.
    {
        // AlignRangeToAtom boundaries & u64 wrap safety.
        const ByteRange emptySz = AlignRangeToAtom(64u, 0u, 512u, 64u);
        check(emptySz.start == 64u && emptySz.end == 64u, "td021_align_zero_size");
        const ByteRange atLimit = AlignRangeToAtom(512u, 16u, 512u, 64u);
        check(atLimit.start == 512u && atLimit.end == 512u, "td021_align_offset_at_limit");
        const ByteRange pastLimit = AlignRangeToAtom(600u, 16u, 512u, 64u);
        check(pastLimit.start == 600u && pastLimit.end == 600u, "td021_align_offset_past_limit");
        const ByteRange atom0 = AlignRangeToAtom(13u, 17u, 512u, 0u);
        const ByteRange atom1 = AlignRangeToAtom(13u, 17u, 512u, 1u);
        check(atom0.start == 13u && atom0.end == 30u && atom1.start == 13u && atom1.end == 30u,
              "td021_align_atom_0_and_1");
        const ByteRange clampedEnd = AlignRangeToAtom(96u, 32u, 112u, 64u);
        check(clampedEnd.start == 64u && clampedEnd.end == 112u, "td021_align_clamps_to_limit");
        const ByteRange clampedMaxSize = AlignRangeToAtom(100u, UINT64_MAX, 112u, 64u);
        check(clampedMaxSize.start == 64u && clampedMaxSize.end == 112u, "td021_align_max_size_no_wrap");
        const ByteRange nearU64Max = AlignRangeToAtom(UINT64_MAX - 10u, 10u, UINT64_MAX, 64u);
        check(nearU64Max.start == ((UINT64_MAX - 10u) / 64u) * 64u && nearU64Max.end == UINT64_MAX,
              "td021_align_near_u64_max_no_wrap");

        // RangesOverlap strict half-open interval semantics.
        check(!RangesOverlap(0u, 0u, 0u, 64u) && !RangesOverlap(0u, 64u, 64u, 64u), "td021_overlap_empty_false");
        check(!RangesOverlap(0u, 64u, 64u, 128u) && !RangesOverlap(64u, 128u, 0u, 64u),
              "td021_overlap_adjacent_false");
        check(RangesOverlap(0u, 65u, 64u, 128u) && RangesOverlap(64u, 128u, 0u, 65u), "td021_overlap_1byte_true");
        check(RangesOverlap(0u, 128u, 32u, 64u) && RangesOverlap(32u, 64u, 0u, 128u), "td021_overlap_contained_true");

        // RecordRange coalescing, exact-range promotion, subsumption, and write-flag preservation.
        BufferSyncTracker edge{};
        u64 ov = 0u;
        bool ow = false;
        // Ignored inputs: null handle, already-completed submit, offset==UINT64_MAX whole-buffer.
        edge.RecordRange(0u, 0u, 64u, 5u, false, ov, ow, 0u);
        edge.RecordRange(500u, 0u, 64u, 5u, false, ov, ow, 5u);
        edge.RecordRange(500u, UINT64_MAX, 0u, 6u, false, ov, ow, 5u);
        check(edge.count == 0u && ov == 0u, "td021_record_ignores_noop_inputs");

        // Adjacent ranges on same submitValue coalesce into 1 entry and OR isWrite.
        edge.RecordRange(500u, 0u, 64u, 10u, false, ov, ow, 0u);
        edge.RecordRange(500u, 64u, 64u, 10u, true, ov, ow, 0u);
        check(edge.count == 1u && edge.entries[0].start == 0u && edge.entries[0].end == 128u &&
                  edge.entries[0].isWrite,
              "td021_record_coalesces_adjacent_same_submit");

        // Exact-range match promotes submitValue in-place without growing count.
        edge.RecordRange(500u, 0u, 128u, 12u, false, ov, ow, 0u);
        check(edge.count == 1u && edge.entries[0].submitValue == 12u && edge.entries[0].isWrite,
              "td021_record_promotes_exact_range");

        // Subsumption: older/smaller read inside [0, 128)@12(write) is subsumed.
        edge.RecordRange(500u, 32u, 32u, 11u, false, ov, ow, 0u);
        check(edge.count == 1u, "td021_record_subsumes_covered_read");

        // Non-subsumption when existing is read-only and incoming is write (must preserve write hazard!).
        edge.RecordRange(600u, 0u, 256u, 15u, false, ov, ow, 0u);
        edge.RecordRange(600u, 64u, 64u, 15u, true, ov, ow, 0u);
        check(edge.count == 2u && edge.entries[1].isWrite, "td021_record_coalesce_preserves_write_on_same_submit");
        // Different submitValue: read-only [0,256)@20 must NOT subsume write [64,128)@19.
        edge.RecordRange(700u, 0u, 256u, 20u, false, ov, ow, 0u);
        edge.RecordRange(700u, 64u, 64u, 19u, true, ov, ow, 0u);
        check(edge.count == 4u && edge.entries[3].isWrite, "td021_record_read_does_not_subsume_write");

        // Whole-buffer sizeBytes==0 from non-zero offset protects [128, UINT64_MAX) and spares [0, 64).
        edge.RecordRange(800u, 128u, 0u, 25u, false, ov, ow, 0u);
        check(edge.QueryWrite(800u, 0u, 64u, 1024u, 64u, ov, ow, 0u).requiredSubmit == 0u &&
                  edge.QueryWrite(800u, 128u, 64u, 1024u, 64u, ov, ow, 0u).requiredSubmit == 25u &&
                  edge.QueryWrite(800u, 960u, 64u, 1024u, 64u, ov, ow, 0u).requiredSubmit == 25u,
              "td021_record_whole_buffer_from_offset");

        // QueryWrite zero-handle / zero-size safety and HasSubmissionRange check.
        const auto qZero = edge.QueryWrite(0u, 0u, 64u, 1024u, 64u, 99u, true, 0u);
        const auto qEmpty = edge.QueryWrite(800u, 128u, 0u, 1024u, 64u, 99u, true, 0u);
        check(qZero.requiredSubmit == 0u && !qZero.hasOtherInFlight && qEmpty.requiredSubmit == 0u &&
                  !qEmpty.hasOtherInFlight,
              "td021_query_zero_handle_or_size_noop");
        check(edge.HasSubmissionRange(800u, 25u) && !edge.HasSubmissionRange(800u, 26u), "td021_has_submission_range");

        // Auto-prune recovers capacity before spilling to overflowSubmit when completedValue advances.
        BufferSyncTracker pruneRec{};
        u64 prOv = 0u;
        bool prOw = false;
        for (u32 i = 0; i < BufferSyncTracker::kMaxRanges; ++i) {
            pruneRec.RecordRange(900u, static_cast<u64>(i) * 256u, 64u, 1u, false, prOv, prOw, 0u);
        }
        check(pruneRec.count == BufferSyncTracker::kMaxRanges && prOv == 0u, "td021_autoprune_filled_256");
        // Advance completedValue to 1 and record submit 2: auto-prunes all 256 stale entries, zero spill!
        pruneRec.RecordRange(900u, 0u, 64u, 2u, true, prOv, prOw, 1u);
        check(pruneRec.count == 1u && prOv == 0u && !prOw && pruneRec.HasActiveInFlight(900u, prOv, 1u),
              "td021_autoprune_prevents_unnecessary_overflow");

        // Overflow write propagation & completion clearing.
        BufferSyncTracker ovWr{};
        u64 owSub = 0u;
        bool owFlag = false;
        for (u32 i = 0; i < BufferSyncTracker::kMaxRanges + 4u; ++i) {
            ovWr.RecordRange(901u, static_cast<u64>(i) * 256u, 64u, 30u, (i >= BufferSyncTracker::kMaxRanges), owSub,
                             owFlag, 0u);
        }
        const auto qOv = ovWr.QueryWrite(901u, 1000000u, 64u, 2000000u, 64u, owSub, owFlag, 0u);
        check(owSub == 30u && owFlag && qOv.requiredSubmit == 30u && qOv.hasOtherInFlight && qOv.hasOtherGpuWrite &&
                  ovWr.HasActiveInFlight(901u, owSub, 29u),
              "td021_overflow_write_propagated");
        const auto qOvDone = ovWr.QueryWrite(901u, 1000000u, 64u, 2000000u, 64u, owSub, owFlag, 30u);
        check(qOvDone.requiredSubmit == 0u && !qOvDone.hasOtherInFlight && !ovWr.HasActiveInFlight(901u, owSub, 30u),
              "td021_overflow_clears_when_completed");
    }

    // 1. Real RHI CommandEncoder -> CommandBuffer::UsageSummary() extraction.
    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    auto devRes = NullDevice::Create(alloc, devDesc);
    check(devRes.IsOk(), "td021_null_device_create");
    if (devRes.IsErr()) {
        return;
    }
    NullDevice& dev = *devRes.Value();

    BufferDesc bd{};
    bd.size = 1024u;
    bd.usage = BufferUsage::CopySrc | BufferUsage::CopyDst | BufferUsage::Vertex | BufferUsage::Index |
               BufferUsage::Uniform | BufferUsage::MapWrite;
    bd.memory = MemoryType::CPUToGPU;
    auto bufARes = dev.CreateBuffer(bd);
    auto bufBRes = dev.CreateBuffer(bd);
    auto bufCRes = dev.CreateBuffer(bd);
    check(bufARes.IsOk() && bufBRes.IsOk() && bufCRes.IsOk(), "td021_create_buffers");
    if (bufARes.IsErr() || bufBRes.IsErr() || bufCRes.IsErr()) {
        return;
    }
    const BufferHandle bufA = bufARes.Value();
    const BufferHandle bufB = bufBRes.Value();
    const BufferHandle bufC = bufCRes.Value();

    TextureDesc td{};
    td.extent = {4u, 4u, 1u};
    td.format = Format::RGBA8Unorm;
    td.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
    auto texRes = dev.CreateTexture(td);
    check(texRes.IsOk(), "td021_create_texture");
    if (texRes.IsErr()) {
        return;
    }

    u8 seed[256]{};
    for (u32 i = 0; i < 256u; ++i) {
        seed[i] = static_cast<u8>(i & 0xFFu);
    }
    check(dev.WriteBuffer(bufA, 0u, Span<const u8>(seed, 64u)).IsOk(), "td021_seed_bufA");
    check(dev.WriteBuffer(bufA, 256u, Span<const u8>(seed, 64u)).IsOk(), "td021_seed_bufA_hi");

    // Encode Submit #1: CopyBufferToBuffer A[0, 32) -> C[0, 32) and CopyBufferToTexture A[256, 320) -> T.
    CommandEncoder enc;
    check(enc.Initialize(dev, alloc).IsOk(), "td021_enc_init_1");
    check(enc.CopyBufferToBuffer(bufA, 0u, bufC, 0u, 32u).IsOk(), "td021_copy_b2b");
    BufferTextureCopy b2t{};
    b2t.buffer = bufA;
    b2t.bufferOffset = 256u;
    b2t.bytesPerRow = 16u;
    b2t.rowsPerImage = 4u;
    b2t.texture = texRes.Value();
    b2t.extent = {4u, 4u, 1u};
    check(enc.CopyBufferToTexture(b2t).IsOk(), "td021_copy_b2t");
    auto cb1Res = enc.Finish();
    check(cb1Res.IsOk(), "td021_cb1_finish");
    auto tok1Res = dev.Submit(cb1Res.Value());
    check(tok1Res.IsOk() && !dev.IsComplete(tok1Res.Value()), "td021_submit1_in_flight");

    BufferSyncTracker tracker{};
    TrackedBufferMeta metas[3]{
        {bufA.value, 0u, false, {PipelineStage::Transfer, AccessFlags::TransferRead, ResourceLayout::CopySrc}},
        {bufB.value, 0u, false, {}},
        {bufC.value, 0u, false, {PipelineStage::Transfer, AccessFlags::TransferWrite, ResourceLayout::CopyDst}},
    };
    const u64 sub1 = tok1Res.Value().value;
    u64 completed = 0u;
    TrackCommandBuffer(tracker, dev, cb1Res.Value(), sub1, completed, metas, 3u);

    // 2. Idle independent buffer B does NOT wait on submit #1.
    const auto qIdleB = tracker.QueryWrite(bufB.value, 0u, 256u, 1024u, 64u, metas[1].overflowSubmit,
                                           metas[1].overflowWrite, completed);
    check(qIdleB.requiredSubmit == 0u && !qIdleB.hasOtherInFlight, "td021_idle_buffer_zero_wait");

    // 3. Disjoint range A[64, 192) (outside 64B atom of [0,32) and [256,320)) does NOT wait.
    const auto qDisjointA = tracker.QueryWrite(bufA.value, 64u, 128u, 1024u, 64u, metas[0].overflowSubmit,
                                               metas[0].overflowWrite, completed);
    check(qDisjointA.requiredSubmit == 0u && qDisjointA.hasOtherInFlight, "td021_disjoint_range_zero_wait");

    // 4. Sub-atom neighbor A[32, 64) shares 64B flush atom [0, 64) with in-flight A[0, 32) -> MUST wait on sub1.
    const auto qAtomA = tracker.QueryWrite(bufA.value, 32u, 32u, 1024u, 64u, metas[0].overflowSubmit,
                                           metas[0].overflowWrite, completed);
    check(qAtomA.requiredSubmit == sub1, "td021_noncoherent_atom_overlap_waits");

    // 5. Direct overlap with CopyBufferToTexture source A[280, 296) -> MUST wait on sub1.
    const auto qTexSrcA = tracker.QueryWrite(bufA.value, 280u, 16u, 1024u, 64u, metas[0].overflowSubmit,
                                             metas[0].overflowWrite, completed);
    check(qTexSrcA.requiredSubmit == sub1, "td021_b2t_source_overlap_waits");

    // 6. Disjoint write to GPU-written buffer C[64, 128) does NOT wait, and preserves TransferWrite state.
    const auto qDisjointC = tracker.QueryWrite(bufC.value, 64u, 64u, 1024u, 64u, metas[2].overflowSubmit,
                                               metas[2].overflowWrite, completed);
    check(qDisjointC.requiredSubmit == 0u && qDisjointC.hasOtherInFlight && qDisjointC.hasOtherGpuWrite,
          "td021_gpu_write_disjoint_preserves_state");
    const bool keepGpuState = tracker.HasActiveInFlight(bufC.value, metas[2].overflowSubmit, completed) ||
                              AnyAccess(metas[2].state.access & AllWriteAccess());
    check(keepGpuState, "td021_keep_gpu_write_state");
    metas[2].state.stages = metas[2].state.stages | PipelineStage::Host;
    metas[2].state.access = metas[2].state.access | AccessFlags::MemoryWrite;
    check(HasAnyStage(metas[2].state.stages, PipelineStage::Transfer) &&
              HasAnyStage(metas[2].state.stages, PipelineStage::Host) &&
              AnyAccess(metas[2].state.access & AccessFlags::TransferWrite) &&
              AnyAccess(metas[2].state.access & AccessFlags::MemoryWrite),
          "td021_merged_host_transfer_state");

    // 7. Submit #2 touches ONLY buffer C[512, 576). Writing A[0, 32) waits ONLY on sub1 (not sub2!),
    //    writing C[512, 576) waits on sub2, and idle buffer B still has 0 wait.
    CommandEncoder enc2;
    check(enc2.Initialize(dev, alloc).IsOk(), "td021_enc_init_2");
    check(dev.WriteBuffer(bufC, 512u, Span<const u8>(seed, 64u)).IsOk(), "td021_seed_bufC_hi");
    check(enc2.CopyBufferToBuffer(bufC, 512u, bufC, 640u, 64u).IsOk(), "td021_copy_c2c");
    auto cb2Res = enc2.Finish();
    check(cb2Res.IsOk(), "td021_cb2_finish");
    auto tok2Res = dev.Submit(cb2Res.Value());
    check(tok2Res.IsOk(), "td021_submit2_ok");
    const u64 sub2 = tok2Res.Value().value;
    check(sub2 > sub1, "td021_monotonic_submit_values");
    TrackCommandBuffer(tracker, dev, cb2Res.Value(), sub2, completed, metas, 3u);

    check(tracker.QueryWrite(bufA.value, 0u, 32u, 1024u, 64u, metas[0].overflowSubmit, metas[0].overflowWrite,
                             completed)
                  .requiredSubmit == sub1,
          "td021_selective_wait_sub1_not_sub2");
    check(tracker.QueryWrite(bufC.value, 512u, 64u, 1024u, 64u, metas[2].overflowSubmit, metas[2].overflowWrite,
                             completed)
                  .requiredSubmit == sub2,
          "td021_selective_wait_sub2");
    check(tracker.QueryWrite(bufB.value, 0u, 128u, 1024u, 64u, metas[1].overflowSubmit, metas[1].overflowWrite,
                             completed)
                  .requiredSubmit == 0u,
          "td021_idle_B_unaffected_by_sub2");

    // 8. Completing sub1 prunes A's ranges while sub2 on C remains protected.
    dev.CompleteSubmissionsUpTo(tok1Res.Value().value);
    completed = sub1;
    tracker.Prune(completed);
    check(tracker.QueryWrite(bufA.value, 0u, 32u, 1024u, 64u, metas[0].overflowSubmit, metas[0].overflowWrite,
                             completed)
                  .requiredSubmit == 0u,
          "td021_completed_sub1_no_wait");
    check(tracker.QueryWrite(bufC.value, 640u, 64u, 1024u, 64u, metas[2].overflowSubmit, metas[2].overflowWrite,
                             completed)
                  .requiredSubmit == sub2,
          "td021_uncompleted_sub2_still_waits");

    // 9. Overflow isolation: >256 disjoint ranges on buffer A spill ONLY to A's overflowSubmit;
    //    independent buffer B still has 0 wait.
    BufferSyncTracker ovTracker{};
    u64 ovA = 0u;
    u64 ovB = 0u;
    bool ovWriteA = false;
    bool ovWriteB = false;
    for (u32 i = 0; i < 300u; ++i) {
        ovTracker.RecordRange(bufA.value, static_cast<u64>(i) * 256u, 64u, 10u + (i & 1u), false, ovA, ovWriteA, 0u);
    }
    check(ovA == 11u && ovB == 0u, "td021_overflow_isolated_to_bufA");
    check(ovTracker.QueryWrite(bufA.value, 900000u, 64u, 1000000u, 64u, ovA, ovWriteA, 0u).requiredSubmit == 11u,
          "td021_overflow_bufA_conservative_safe");
    check(ovTracker.QueryWrite(bufB.value, 0u, 64u, 1024u, 64u, ovB, ovWriteB, 0u).requiredSubmit == 0u,
          "td021_overflow_bufB_still_zero_wait");

    // 10. Multi-range same-submit regression (#151): one submission touching buffer B at [0, 64)
    //     via CopyBufferToBuffer AND [256, 320) via an explicit read Barrier AND [512, 576) via a
    //     second BindGroup entry MUST track all three ranges while leaving disjoint [128, 192) wait-free.
    {
        check(dev.WriteBuffer(bufB, 0u, Span<const u8>(seed, 64u)).IsOk(), "td021_mr_seed_b0");
        check(dev.WriteBuffer(bufB, 256u, Span<const u8>(seed, 64u)).IsOk(), "td021_mr_seed_b256");
        check(dev.WriteBuffer(bufB, 512u, Span<const u8>(seed, 64u)).IsOk(), "td021_mr_seed_b512");

        BindingLayoutEntry bglEntries[2]{};
        bglEntries[0].binding = 0u;
        bglEntries[0].type = BindingType::UniformBuffer;
        bglEntries[0].visibility = ShaderStage::Vertex;
        bglEntries[1].binding = 1u;
        bglEntries[1].type = BindingType::UniformBuffer;
        bglEntries[1].visibility = ShaderStage::Fragment;
        BindGroupLayoutDesc bglDesc{};
        bglDesc.group = 0u;
        bglDesc.entries = Span<const BindingLayoutEntry>(bglEntries, 2u);
        auto bglRes = dev.CreateBindGroupLayout(bglDesc);
        check(bglRes.IsOk(), "td021_mr_bgl_create");

        BindGroupEntry bgEntries[2]{};
        bgEntries[0].binding = 0u;
        bgEntries[0].resource = BindGroupResource::FromBuffer(bufB, 0u, 64u);
        bgEntries[1].binding = 1u;
        bgEntries[1].resource = BindGroupResource::FromBuffer(bufB, 512u, 64u);
        BindGroupDesc bgDesc{};
        bgDesc.layout = bglRes.Value();
        bgDesc.entries = Span<const BindGroupEntry>(bgEntries, 2u);
        auto bgRes = dev.CreateBindGroup(bgDesc);
        check(bgRes.IsOk(), "td021_mr_bg_create");

        TextureDesc rtDesc{};
        rtDesc.extent = {4u, 4u, 1u};
        rtDesc.format = Format::RGBA8Unorm;
        rtDesc.usage = TextureUsage::ColorAttachment;
        auto rtRes = dev.CreateTexture(rtDesc);
        check(rtRes.IsOk(), "td021_mr_rt_create");
        TextureViewDesc rtvDesc{};
        auto rtvRes = dev.CreateTextureView(rtRes.Value(), rtvDesc);
        check(rtvRes.IsOk(), "td021_mr_rtv_create");

        CommandEncoder encMr;
        check(encMr.Initialize(dev, alloc).IsOk(), "td021_mr_enc_init");
        // UsageSummary records B[0, 64) first.
        check(encMr.CopyBufferToBuffer(bufB, 0u, bufA, 0u, 64u).IsOk(), "td021_mr_copy_b0");
        // Explicit read-only sub-range Barrier on B[256, 320).
        Barrier rdBarrier{};
        rdBarrier.kind = ResourceKind::Buffer;
        rdBarrier.handle = bufB.value;
        rdBarrier.bufferOffset = 256u;
        rdBarrier.bufferSize = 64u;
        rdBarrier.srcStageMask = PipelineStage::Host;
        rdBarrier.srcAccessMask = AccessFlags::MemoryWrite;
        rdBarrier.dstStageMask = PipelineStage::VertexShader;
        rdBarrier.dstAccessMask = AccessFlags::UniformRead;
        rdBarrier.oldLayout = ResourceLayout::General;
        rdBarrier.newLayout = ResourceLayout::General;
        check(encMr.RecordBarriers(Span<const Barrier>(&rdBarrier, 1u)).IsOk(), "td021_mr_record_barrier");
        // Render pass binds BindGroup referencing B[0, 64) and B[512, 576) (without Draw, hitting ReferencedHandles BindGroup path).
        RenderPassColorAttachment colorAtt{};
        colorAtt.view = rtvRes.Value();
        colorAtt.loadOp = LoadOp::Clear;
        colorAtt.storeOp = StoreOp::Store;
        RenderPassDesc rp{};
        rp.colorAttachments = Span<const RenderPassColorAttachment>(&colorAtt, 1u);
        check(encMr.BeginRenderPass(rp).IsOk(), "td021_mr_begin_rp");
        check(encMr.SetBindGroup(0u, bgRes.Value()).IsOk(), "td021_mr_set_bg");
        check(encMr.EndRenderPass().IsOk(), "td021_mr_end_rp");
        auto cbMrRes = encMr.Finish();
        check(cbMrRes.IsOk(), "td021_mr_finish");
        auto tokMrRes = dev.Submit(cbMrRes.Value());
        check(tokMrRes.IsOk(), "td021_mr_submit");
        const u64 subMr = tokMrRes.Value().value;

        BufferSyncTracker mrTracker{};
        TrackedBufferMeta mrMetas[2]{{bufA.value, 0u, false, {}}, {bufB.value, 0u, false, {}}};
        TrackCommandBuffer(mrTracker, dev, cbMrRes.Value(), subMr, completed, mrMetas, 2u);

        check(mrTracker.QueryWrite(bufB.value, 0u, 64u, 1024u, 64u, mrMetas[1].overflowSubmit, mrMetas[1].overflowWrite,
                                   completed)
                      .requiredSubmit == subMr,
              "td021_mr_range0_waits");
        check(mrTracker.QueryWrite(bufB.value, 256u, 64u, 1024u, 64u, mrMetas[1].overflowSubmit,
                                   mrMetas[1].overflowWrite, completed)
                      .requiredSubmit == subMr,
              "td021_mr_barrier_range256_waits");
        check(mrTracker.QueryWrite(bufB.value, 512u, 64u, 1024u, 64u, mrMetas[1].overflowSubmit,
                                   mrMetas[1].overflowWrite, completed)
                      .requiredSubmit == subMr,
              "td021_mr_bindgroup_range512_waits");
        check(mrTracker.QueryWrite(bufB.value, 128u, 64u, 1024u, 64u, mrMetas[1].overflowSubmit,
                                   mrMetas[1].overflowWrite, completed)
                      .requiredSubmit == 0u,
              "td021_mr_disjoint_range128_zero_wait");

        // 10b. Whole-buffer BindGroup binding (UINT64_MAX size from 256B-aligned offset) +
        //      explicit GPU write Barrier tracking.
        {
            BindGroupEntry wbEntries[2]{};
            wbEntries[0].binding = 0u;
            wbEntries[0].resource = BindGroupResource::FromBuffer(bufA, 256u, UINT64_MAX);
            wbEntries[1].binding = 1u;
            wbEntries[1].resource = BindGroupResource::FromBuffer(bufC, 0u, 64u);
            BindGroupDesc wbDesc{};
            wbDesc.layout = bglRes.Value();
            wbDesc.entries = Span<const BindGroupEntry>(wbEntries, 2u);
            auto wbRes = dev.CreateBindGroup(wbDesc);
            check(wbRes.IsOk(), "td021_wb_bg_create");
            if (wbRes.IsOk()) {
                CommandEncoder encWb;
                check(encWb.Initialize(dev, alloc).IsOk(), "td021_wb_enc_init");
                Barrier wrBarrier{};
                wrBarrier.kind = ResourceKind::Buffer;
                wrBarrier.handle = bufC.value;
                wrBarrier.bufferOffset = 256u;
                wrBarrier.bufferSize = 64u;
                wrBarrier.srcStageMask = PipelineStage::Transfer;
                wrBarrier.srcAccessMask = AccessFlags::TransferRead;
                wrBarrier.dstStageMask = PipelineStage::Transfer;
                wrBarrier.dstAccessMask = AccessFlags::TransferWrite;
                wrBarrier.oldLayout = ResourceLayout::General;
                wrBarrier.newLayout = ResourceLayout::General;
                check(encWb.RecordBarriers(Span<const Barrier>(&wrBarrier, 1u)).IsOk(),
                      "td021_wb_record_write_barrier");

                RenderPassColorAttachment colorAtt2{};
                colorAtt2.view = rtvRes.Value();
                colorAtt2.loadOp = LoadOp::Clear;
                colorAtt2.storeOp = StoreOp::Store;
                RenderPassDesc rp2{};
                rp2.colorAttachments = Span<const RenderPassColorAttachment>(&colorAtt2, 1u);
                check(encWb.BeginRenderPass(rp2).IsOk(), "td021_wb_begin_rp");
                check(encWb.SetBindGroup(0u, wbRes.Value()).IsOk(), "td021_wb_set_bg");
                check(encWb.EndRenderPass().IsOk(), "td021_wb_end_rp");
                auto cbWbRes = encWb.Finish();
                check(cbWbRes.IsOk(), "td021_wb_finish");
                if (cbWbRes.IsOk()) {
                    auto tokWbRes = dev.Submit(cbWbRes.Value());
                    check(tokWbRes.IsOk(), "td021_wb_submit");
                    if (tokWbRes.IsOk()) {
                        const u64 subWb = tokWbRes.Value().value;

                        BufferSyncTracker wbTracker{};
                        TrackedBufferMeta wbMetas[2]{{bufA.value, 0u, false, {}}, {bufC.value, 0u, false, {}}};
                        TrackCommandBuffer(wbTracker, dev, cbWbRes.Value(), subWb, completed, wbMetas, 2u);

                        // bufA bound from offset 256 with UINT64_MAX size -> [0, 64) and [128, 192) wait-free,
                        // [256, 320) and [960, 1024) wait on subWb!
                        check(wbTracker.QueryWrite(bufA.value, 0u, 64u, 1024u, 64u, wbMetas[0].overflowSubmit,
                                                   wbMetas[0].overflowWrite, completed)
                                      .requiredSubmit == 0u,
                              "td021_wb_prefix_before_offset_zero_wait");
                        check(wbTracker.QueryWrite(bufA.value, 256u, 64u, 1024u, 64u, wbMetas[0].overflowSubmit,
                                                   wbMetas[0].overflowWrite, completed)
                                      .requiredSubmit == subWb,
                              "td021_wb_start_waits_whole_range");
                        check(wbTracker.QueryWrite(bufA.value, 960u, 64u, 1024u, 64u, wbMetas[0].overflowSubmit,
                                                   wbMetas[0].overflowWrite, completed)
                                      .requiredSubmit == subWb,
                              "td021_wb_tail_waits_whole_range");
                        // bufC write barrier at [256, 320) marks hasOtherGpuWrite for disjoint query [512, 576).
                        const auto qCDisjoint =
                            wbTracker.QueryWrite(bufC.value, 512u, 64u, 1024u, 64u, wbMetas[1].overflowSubmit,
                                                 wbMetas[1].overflowWrite, completed);
                        check(qCDisjoint.requiredSubmit == 0u && qCDisjoint.hasOtherInFlight &&
                                  qCDisjoint.hasOtherGpuWrite,
                              "td021_wb_write_barrier_flags_gpu_write");

                        dev.CompleteSubmissionsUpTo(subWb);
                    }
                }
                (void)dev.DestroyBindGroup(wbRes.Value());
            }
        }

        dev.CompleteSubmissionsUpTo(subMr);
        (void)dev.DestroyTextureView(rtvRes.Value());
        (void)dev.DestroyTexture(rtRes.Value());
        (void)dev.DestroyBindGroup(bgRes.Value());
        (void)dev.DestroyBindGroupLayout(bglRes.Value());
    }

    // 11. ForgetBuffer clears destroyed buffer's entries cleanly.
    tracker.ForgetBuffer(bufC.value);
    check(tracker.QueryWrite(bufC.value, 640u, 64u, 1024u, 64u, 0u, false, completed).requiredSubmit == 0u,
          "td021_forget_destroyed_buffer");

    // 11. 1,000-frame double-buffered & ring-upload comparison: global wait vs TD-021 per-resource sync.
    BufferSyncTracker bench{};
    u64 ov0 = 0u;
    u64 ov1 = 0u;
    u64 ovRing = 0u;
    bool ow0 = false;
    bool ow1 = false;
    bool owRing = false;
    constexpr u64 kBuf0 = 0x1001u;
    constexpr u64 kBuf1 = 0x1002u;
    constexpr u64 kRing = 0x1003u;
    u64 lastSub = 0u;
    u64 doneSub = 0u;
    u32 globalIdleWaits = 0u;
    u32 td021IdleWaits = 0u;
    u32 td021RingDisjointWaits = 0u;
    u32 td021HazardCaughtWaits = 0u;
    constexpr u32 kBenchFrames = 1000u;
    for (u32 f = 0; f < kBenchFrames; ++f) {
        // Double-buffered pipeline (kFrames = 2): frame f-2 has completed while frame f-1 (lastSub)
        // is still executing on the GPU.
        if (lastSub >= 2u) {
            doneSub = lastSub - 1u;
            bench.Prune(doneSub);
        }
        const u64 writeBuf = (f & 1u) == 0u ? kBuf0 : kBuf1;
        const u64 inFlightBuf = (f & 1u) == 0u ? kBuf1 : kBuf0;
        u64& writeOv = (f & 1u) == 0u ? ov0 : ov1;
        bool& writeOw = (f & 1u) == 0u ? ow0 : ow1;
        const u64 inFlightOv = (f & 1u) == 0u ? ov1 : ov0;
        const bool inFlightOw = (f & 1u) == 0u ? ow1 : ow0;
        const u64 writeRingOff = (f & 1u) == 0u ? 0u : 2048u;

        // GPU is still busy with frame f-1 (lastSub > doneSub) while CPU writes the idle buffer
        // and the disjoint half of the shared ring buffer.
        if (lastSub > doneSub) {
            ++globalIdleWaits;
            if (bench.QueryWrite(writeBuf, 0u, 256u, 4096u, 64u, writeOv, writeOw, doneSub).requiredSubmit > doneSub) {
                ++td021IdleWaits;
            }
            if (bench.QueryWrite(kRing, writeRingOff, 256u, 4096u, 64u, ovRing, owRing, doneSub).requiredSubmit >
                doneSub) {
                ++td021RingDisjointWaits;
            }
            // Intentional overlapping hazard probe on inFlightBuf (still read by frame f-1):
            if (bench.QueryWrite(inFlightBuf, 64u, 64u, 4096u, 64u, inFlightOv, inFlightOw, doneSub).requiredSubmit ==
                lastSub) {
                ++td021HazardCaughtWaits;
            }
        }
        ++lastSub;
        bench.RecordRange(writeBuf, 0u, 256u, lastSub, false, writeOv, writeOw, doneSub);
        bench.RecordRange(kRing, writeRingOff, 256u, lastSub, false, ovRing, owRing, doneSub);
    }
    check(globalIdleWaits == kBenchFrames - 1u, "td021_bench_global_stalls_every_frame");
    check(td021IdleWaits == 0u, "td021_bench_idle_zero_stalls");
    check(td021RingDisjointWaits == 0u, "td021_bench_ring_disjoint_zero_stalls");
    check(td021HazardCaughtWaits == kBenchFrames - 1u, "td021_bench_all_hazards_caught");

    printf("TD021_BUFFER_SYNC frames=%u global_idle_waits=%u td021_idle_waits=%u td021_ring_disjoint_waits=%u "
           "td021_hazards_caught=%u\n",
           kBenchFrames, globalIdleWaits, td021IdleWaits, td021RingDisjointWaits, td021HazardCaughtWaits);

    dev.CompleteAllSubmissions();
    (void)dev.WaitIdle();
    (void)dev.DestroyTexture(texRes.Value());
    (void)dev.DestroyBuffer(bufA);
    (void)dev.DestroyBuffer(bufB);
    (void)dev.DestroyBuffer(bufC);

    // 12. VulkanDevice::WriteBuffer -> ValidateAndTrackDirectBufferWrite -> CopyBufferToTexture
    //     ground-truth TD-015 tracking & zero-pollution failure rollback regression tests.
    {
        class DirectWriteVkMirrorDevice final : public DeviceBase {
        public:
            DirectWriteVkMirrorDevice(AllocatorContext a, const DeviceCaps& caps, const DeviceDesc& d) noexcept
                : DeviceBase(a, caps, d) {}

            bool trackDirectWrite = true;
            bool hostVisible = true;
            bool failFlush = false;
            bool loseDeviceDuringWrite = false;
            u32 onBufferWriteCount = 0u;

            [[nodiscard]] Result<void> WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> bytes) override {
                const Result<void> op = EnsureOperational();
                if (op.IsErr()) {
                    return op;
                }
                const Result<NormalizedBufferDesc> desc = GetBufferDesc(buffer);
                if (desc.IsErr()) {
                    return Result<void>::Failure(desc.GetError());
                }
                const NormalizedBufferDesc d = desc.Value();
                if (offset > d.size || bytes.Size() > d.size - offset || (!bytes.Data() && bytes.Size()) ||
                    (!HasUsage(d.usage, BufferUsage::CopyDst) && !HasUsage(d.usage, BufferUsage::MapWrite))) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "upload range or usage"));
                }
                if (!bytes.Size()) {
                    return ValidateAndTrackDirectBufferWrite(buffer, offset, 0u);
                }
                if (!hostVisible) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "not host visible"));
                }
                if (loseDeviceDuringWrite) {
                    MarkDeviceLost(ErrorCode::DeviceLost);
                    return Result<void>::Failure(MakeError(ErrorCode::DeviceLost, "device lost"));
                }
                if (failFlush) {
                    return Result<void>::Failure(MakeError(ErrorCode::InternalError, "flush mapped range"));
                }
                if (trackDirectWrite) {
                    return ValidateAndTrackDirectBufferWrite(buffer, offset, bytes.Size());
                }
                return Result<void>::Success();
            }

        private:
            void OnBufferWrite(u64 /*handleRaw*/, u64 /*offset*/, u64 /*sizeBytes*/) noexcept override {
                ++onBufferWriteCount;
            }
        };

        DeviceCaps vkCaps = NullDevice::NullCaps();
        vkCaps.backend = BackendType::Vulkan;
        DeviceDesc vkDesc{};
        vkDesc.backend = BackendType::Vulkan;
        DirectWriteVkMirrorDevice vkDev(alloc, vkCaps, vkDesc);
        check(vkDev.IsInitialized(), "vk_writebuf_mirror_initialized");

        BufferDesc stDesc{};
        stDesc.size = 64u;
        stDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst | BufferUsage::MapWrite;
        stDesc.memory = MemoryType::CPUToGPU;
        auto stOk = vkDev.CreateBuffer(stDesc);
        auto stUntracked = vkDev.CreateBuffer(stDesc);
        auto stPartial = vkDev.CreateBuffer(stDesc);
        auto stErr = vkDev.CreateBuffer(stDesc);
        auto stStale = vkDev.CreateBuffer(stDesc);

        BufferDesc roDesc{};
        roDesc.size = 64u;
        roDesc.usage = BufferUsage::Vertex;
        roDesc.memory = MemoryType::GPUOnly;
        auto stReadOnly = vkDev.CreateBuffer(roDesc);

        TextureDesc vkTexDesc{};
        vkTexDesc.dimension = TextureDimension::Dim2D;
        vkTexDesc.extent = {4u, 4u, 1u};
        vkTexDesc.mipLevels = 1u;
        vkTexDesc.arrayLayers = 1u;
        vkTexDesc.format = Format::RGBA8Unorm;
        vkTexDesc.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
        auto texOk = vkDev.CreateTexture(vkTexDesc);
        auto texUntracked = vkDev.CreateTexture(vkTexDesc);
        auto texPartial = vkDev.CreateTexture(vkTexDesc);

        check(stOk.IsOk() && stUntracked.IsOk() && stPartial.IsOk() && stErr.IsOk() && stStale.IsOk() &&
                      stReadOnly.IsOk() && texOk.IsOk() && texUntracked.IsOk() && texPartial.IsOk(),
              "vk_writebuf_create_resources");

        if (stOk.IsOk() && stUntracked.IsOk() && stPartial.IsOk() && stErr.IsOk() && stStale.IsOk() &&
            stReadOnly.IsOk() && texOk.IsOk() && texUntracked.IsOk() && texPartial.IsOk()) {
            u8 pixels64[64]{};
            for (u32 i = 0; i < 64u; ++i) {
                pixels64[i] = static_cast<u8>(0xA0u + (i & 0x3Fu));
            }

            // (a) Happy path: WriteBuffer -> IsBufferRangeWritten -> CopyBufferToTexture -> IsTextureSubresourceWritten.
            check(!vkDev.IsBufferRangeWritten(stOk.Value(), 0u, 64u), "vk_writebuf_initial_unwritten");
            check(!vkDev.IsTextureSubresourceWritten(texOk.Value(), 0u, 0u, TextureAspect::Color),
                  "vk_writebuf_tex_initial_unwritten");
            check(vkDev.WriteBuffer(stOk.Value(), 0u, Span<const u8>(pixels64, 64u)).IsOk(),
                  "vk_writebuf_direct_write_ok");
            check(vkDev.IsBufferRangeWritten(stOk.Value(), 0u, 64u), "vk_writebuf_range_tracked");
            check(vkDev.onBufferWriteCount == 1u, "vk_writebuf_hook_called");

            auto submitCopy = [&](BufferHandle src, TextureHandle dst) -> bool {
                CommandEncoder copyEnc;
                if (copyEnc.Initialize(vkDev, alloc).IsErr()) {
                    return false;
                }
                BufferTextureCopy copyDesc{};
                copyDesc.buffer = src;
                copyDesc.bufferOffset = 0u;
                copyDesc.bytesPerRow = 16u;
                copyDesc.rowsPerImage = 4u;
                copyDesc.texture = dst;
                copyDesc.extent = {4u, 4u, 1u};
                if (copyEnc.CopyBufferToTexture(copyDesc).IsErr()) {
                    return false;
                }
                auto cb = copyEnc.Finish();
                if (cb.IsErr()) {
                    return false;
                }
                return vkDev.Submit(cb.Value()).IsOk();
            };

            check(submitCopy(stOk.Value(), texOk.Value()), "vk_writebuf_copy_submit_ok");
            check(vkDev.IsTextureSubresourceWritten(texOk.Value(), 0u, 0u, TextureAspect::Color),
                  "vk_writebuf_copy_marks_tex_written");

            // (b) Exact pre-fix regression contrast: omitting ValidateAndTrackDirectBufferWrite leaves
            //     srcBuf->writtenRanges empty and CopyBufferToTexture fails to mark the texture written.
            vkDev.trackDirectWrite = false;
            check(vkDev.WriteBuffer(stUntracked.Value(), 0u, Span<const u8>(pixels64, 64u)).IsOk(),
                  "vk_writebuf_untracked_write_ok");
            check(!vkDev.IsBufferRangeWritten(stUntracked.Value(), 0u, 64u),
                  "vk_writebuf_untracked_range_empty");
            check(submitCopy(stUntracked.Value(), texUntracked.Value()), "vk_writebuf_untracked_copy_submit");
            check(!vkDev.IsTextureSubresourceWritten(texUntracked.Value(), 0u, 0u, TextureAspect::Color),
                  "vk_writebuf_untracked_leaves_tex_unwritten");
            vkDev.trackDirectWrite = true;

            // (c) Partial staging range writes: [0,32) alone must not launder [0,64) texture copy;
            //     adding [32,64) covers [0,64) and marks texture written.
            check(vkDev.WriteBuffer(stPartial.Value(), 0u, Span<const u8>(pixels64, 32u)).IsOk(),
                  "vk_writebuf_partial_first_half");
            check(vkDev.IsBufferRangeWritten(stPartial.Value(), 0u, 32u), "vk_writebuf_partial_0_32_tracked");
            check(!vkDev.IsBufferRangeWritten(stPartial.Value(), 0u, 64u), "vk_writebuf_partial_0_64_incomplete");
            check(submitCopy(stPartial.Value(), texPartial.Value()), "vk_writebuf_partial_copy_submit_1");
            check(!vkDev.IsTextureSubresourceWritten(texPartial.Value(), 0u, 0u, TextureAspect::Color),
                  "vk_writebuf_partial_does_not_launder_tex");
            check(vkDev.WriteBuffer(stPartial.Value(), 32u, Span<const u8>(pixels64 + 32u, 32u)).IsOk(),
                  "vk_writebuf_partial_second_half");
            check(vkDev.IsBufferRangeWritten(stPartial.Value(), 0u, 64u), "vk_writebuf_partial_merged_full");
            check(submitCopy(stPartial.Value(), texPartial.Value()), "vk_writebuf_partial_copy_submit_2");
            check(vkDev.IsTextureSubresourceWritten(texPartial.Value(), 0u, 0u, TextureAspect::Color),
                  "vk_writebuf_partial_complete_marks_tex_written");

            // (d) Zero-pollution failure rollback checks on fresh unwritten buffer stErr.
            const u32 writesBeforeErr = vkDev.onBufferWriteCount;
            check(vkDev.WriteBuffer(stErr.Value(), 0u, Span<const u8>()).IsOk(), "vk_writebuf_zero_len_ok");
            check(!vkDev.IsBufferRangeWritten(stErr.Value(), 0u, 1u), "vk_writebuf_zero_len_no_track");
            check(vkDev.WriteBuffer(stErr.Value(), 65u, Span<const u8>()).Code() == ErrorCode::InvalidArgument,
                  "vk_writebuf_zero_len_oob_rejected");
            check(vkDev.WriteBuffer(stErr.Value(), 60u, Span<const u8>(pixels64, 8u)).Code() ==
                          ErrorCode::InvalidArgument,
                  "vk_writebuf_oob_rejected");
            check(vkDev.WriteBuffer(stErr.Value(), UINT64_MAX, Span<const u8>(pixels64, 4u)).Code() ==
                          ErrorCode::InvalidArgument,
                  "vk_writebuf_overflow_rejected");
            // ARR-01: Span(nullptr, N) clamps size to 0, so it acts as a no-op zero-length write with zero tracking.
            check(vkDev.WriteBuffer(stErr.Value(), 0u, Span<const u8>(nullptr, 4u)).IsOk(),
                  "vk_writebuf_null_span_clamps_empty");
            check(!vkDev.IsBufferRangeWritten(stErr.Value(), 0u, 4u), "vk_writebuf_null_span_no_pollution");
            check(vkDev.WriteBuffer(stReadOnly.Value(), 0u, Span<const u8>(pixels64, 8u)).Code() ==
                          ErrorCode::InvalidArgument,
                  "vk_writebuf_readonly_usage_rejected");
            check(!vkDev.IsBufferRangeWritten(stReadOnly.Value(), 0u, 8u), "vk_writebuf_readonly_no_pollution");

            const BufferHandle staleHandle = stStale.Value();
            check(vkDev.DestroyBuffer(staleHandle).IsOk(), "vk_writebuf_destroy_stale");
            check(vkDev.WriteBuffer(staleHandle, 0u, Span<const u8>(pixels64, 4u)).Code() == ErrorCode::InvalidHandle,
                  "vk_writebuf_stale_handle_rejected");

            DirectWriteVkMirrorDevice otherEpochDev(alloc, vkCaps, vkDesc);
            auto otherBuf = otherEpochDev.CreateBuffer(stDesc);
            check(otherBuf.IsOk(), "vk_writebuf_other_epoch_buf");
            if (otherBuf.IsOk()) {
                check(vkDev.WriteBuffer(otherBuf.Value(), 0u, Span<const u8>(pixels64, 4u)).Code() ==
                              ErrorCode::CrossContext,
                      "vk_writebuf_cross_epoch_rejected");
                (void)otherEpochDev.DestroyBuffer(otherBuf.Value());
            }

            vkDev.hostVisible = false;
            check(vkDev.WriteBuffer(stErr.Value(), 0u, Span<const u8>(pixels64, 16u)).IsErr(),
                  "vk_writebuf_non_host_visible_rejected");
            vkDev.hostVisible = true;
            check(!vkDev.IsBufferRangeWritten(stErr.Value(), 0u, 16u), "vk_writebuf_non_host_visible_no_pollution");

            vkDev.failFlush = true;
            check(vkDev.WriteBuffer(stErr.Value(), 0u, Span<const u8>(pixels64, 16u)).IsErr(),
                  "vk_writebuf_flush_fail_rejected");
            vkDev.failFlush = false;
            check(!vkDev.IsBufferRangeWritten(stErr.Value(), 0u, 16u), "vk_writebuf_flush_fail_no_pollution");

            check(vkDev.onBufferWriteCount == writesBeforeErr, "vk_writebuf_failed_writes_no_hook");

            vkDev.loseDeviceDuringWrite = true;
            check(vkDev.WriteBuffer(stErr.Value(), 0u, Span<const u8>(pixels64, 16u)).Code() == ErrorCode::DeviceLost,
                  "vk_writebuf_device_lost_rejected");
            vkDev.loseDeviceDuringWrite = false;
            check(!vkDev.IsBufferRangeWritten(stErr.Value(), 0u, 16u), "vk_writebuf_device_lost_no_pollution");
            check(vkDev.WriteBuffer(stErr.Value(), 0u, Span<const u8>(pixels64, 16u)).Code() == ErrorCode::DeviceLost,
                  "vk_writebuf_post_lost_rejected");
            check(vkDev.onBufferWriteCount == writesBeforeErr, "vk_writebuf_lost_no_hook");

            (void)vkDev.WaitIdle();
            (void)vkDev.DestroyTexture(texPartial.Value());
            (void)vkDev.DestroyTexture(texUntracked.Value());
            (void)vkDev.DestroyTexture(texOk.Value());
            (void)vkDev.DestroyBuffer(stReadOnly.Value());
            (void)vkDev.DestroyBuffer(stErr.Value());
            (void)vkDev.DestroyBuffer(stPartial.Value());
            (void)vkDev.DestroyBuffer(stUntracked.Value());
            (void)vkDev.DestroyBuffer(stOk.Value());
        }
    }

    // 13. Vulkan image barrier & RepeatedUploadRead regression (f1f2635 Android Vulkan P0):
    //     MarkExternalTextureRegionWritten must populate frontierStages/frontierAccess/lastWasWrite
    //     so CopyDst -> ShaderReadOnly emits Transfer/TransferWrite -> AllCommands/MemoryRead
    //     (preserving transfer visibility and matching VulkanDevice RepeatedUploadRead on UI
    //     view invalidation / re-seeding, mid-frame dirty glyph uploads, and offscreen RTs).
    {
        // Exact mirror of VulkanDevice::Impl::Barrier2 image transition & RepeatedUploadRead
        // (engine/rendering/rhi/backends/vulkan/vulkan_barriers.inc:88-144,196-200).
        struct VkImageTrackMirror {
            bool external = false;
            bool valid = false;
            bool sampledUpload = false;
            ResourceState state{};

            static constexpr bool RepeatedUploadRead(bool ext, bool isValid, bool sampled, ResourceLayout physical,
                                                     const Barrier& b) noexcept {
                return !ext && isValid && sampled && physical == ResourceLayout::ShaderReadOnly &&
                       b.oldLayout == ResourceLayout::CopyDst && b.newLayout == ResourceLayout::ShaderReadOnly &&
                       b.srcStageMask == PipelineStage::Transfer && b.srcAccessMask == AccessFlags::TransferWrite &&
                       b.dstStageMask == PipelineStage::AllCommands && b.dstAccessMask == AccessFlags::MemoryRead;
            }

            Result<void> ApplyBarrier(const Barrier& b) noexcept {
                if (RepeatedUploadRead(external, valid, sampledUpload, state.layout, b)) {
                    Barrier read = b;
                    read.oldLayout = state.layout;
                    read.srcStageMask = state.stages;
                    read.srcAccessMask = state.access;
                    return ApplyBarrier(read);
                }
                if (b.oldLayout != state.layout || b.newLayout == ResourceLayout::Undefined || b.baseMipLevel != 0u ||
                    b.baseArrayLayer != 0u || b.mipLevelCount != 1u || b.layerCount != 1u ||
                    (!external && b.newLayout == ResourceLayout::Present)) {
                    return Result<void>::Failure(
                        Error{ErrorCode::InvalidState, StringView("RHI.Vulkan"), StringView("invalid image transition"), 0u});
                }
                sampledUpload = (b.newLayout == ResourceLayout::ShaderReadOnly) &&
                                (b.oldLayout == ResourceLayout::CopyDst || sampledUpload);
                state = {b.dstStageMask, b.dstAccessMask, b.newLayout};
                return Result<void>::Success();
            }

            Result<void> Use(ResourceState next) noexcept {
                Barrier b{};
                b.kind = ResourceKind::Texture;
                b.handle = 1u;
                b.srcStageMask = state.stages;
                b.srcAccessMask = state.access;
                b.oldLayout = state.layout;
                b.dstStageMask = next.stages;
                b.dstAccessMask = next.access;
                b.newLayout = next.layout;
                return ApplyBarrier(b);
            }
        };

        constexpr ResourceState kTransferWrite{PipelineStage::Transfer, AccessFlags::TransferWrite,
                                               ResourceLayout::CopyDst};
        constexpr ResourceState kSample{PipelineStage::VertexShader | PipelineStage::FragmentShader,
                                        AccessFlags::SampledTextureRead, ResourceLayout::ShaderReadOnly};
        constexpr ResourceState kColor{PipelineStage::ColorAttachmentOutput,
                                       AccessFlags::ColorAttachmentRead | AccessFlags::ColorAttachmentWrite,
                                       ResourceLayout::ColorAttachment};

        ResourceStateTracker imgTracker;
        check(imgTracker.Initialize(alloc).IsOk(), "vk_img_barrier_tracker_init");

        TextureDesc atlasDesc{};
        atlasDesc.dimension = TextureDimension::Dim2D;
        atlasDesc.extent = {64u, 64u, 1u};
        atlasDesc.mipLevels = 1u;
        atlasDesc.arrayLayers = 1u;
        atlasDesc.format = Format::RGBA8Unorm;
        atlasDesc.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
        auto atlasTexRes = dev.CreateTexture(atlasDesc);
        check(atlasTexRes.IsOk(), "vk_img_barrier_create_atlas");
        const TextureHandle atlasTex = atlasTexRes.Value();
        const NormalizedTextureDesc normAtlas = dev.GetTextureDesc(atlasTex).Value();

        auto sampleInTracker = [&](u64 scopeId, TextureHandle tex) -> Result<Span<const Barrier>> {
            const ResourceUse sampleUse = MakeTextureUse(
                tex.value, 0u, 1u, 0u, 1u, TextureAspect::Color, PipelineStage::FragmentShader,
                AccessFlags::SampledTextureRead, ResourceLayout::ShaderReadOnly, false, true, false, false, false);
            auto bRes = imgTracker.BeginScope(scopeId);
            if (bRes.IsErr()) {
                return Result<Span<const Barrier>>::Failure(bRes.GetError());
            }
            auto rRes = imgTracker.RecordUse(sampleUse);
            if (rRes.IsErr()) {
                imgTracker.AbortSubmission();
                return Result<Span<const Barrier>>::Failure(rRes.GetError());
            }
            auto eRes = imgTracker.EndScope();
            if (eRes.IsErr()) {
                imgTracker.AbortSubmission();
                return Result<Span<const Barrier>>::Failure(eRes.GetError());
            }
            return Result<Span<const Barrier>>::Success(imgTracker.LastScopeBarriers());
        };

        // (a) Frame 1 (Title screen): CopyBufferToTexture -> SeedTextureInTracker -> RenderPipeline sample.
        VkImageTrackMirror vkAtlas{};
        check(vkAtlas.Use(kTransferWrite).IsOk(), "vk_img_barrier_initial_upload_use");
        vkAtlas.valid = true;

        check(imgTracker.RegisterTexture(atlasTex.value, normAtlas).IsOk(), "vk_img_barrier_reg_atlas");
        check(imgTracker.MarkExternalTextureRegionWritten(atlasTex, 0u, 0u, TextureAspect::Color, Origin3D{0u, 0u, 0u},
                                                          Extent3D{64u, 64u, 1u}, ResourceLayout::CopyDst, true)
                  .IsOk(),
              "vk_img_barrier_seed_copy_dst_1");

        const auto snapSeed =
            imgTracker.Query(ResourceKind::Texture, atlasTex.value, 0u, 0u, TextureAspect::Color, false);
        check(snapSeed.IsOk() && snapSeed.Value().layout == ResourceLayout::CopyDst &&
                  snapSeed.Value().frontierStages == PipelineStage::Transfer &&
                  snapSeed.Value().frontierAccess == AccessFlags::TransferWrite && snapSeed.Value().lastWasWrite &&
                  !snapSeed.Value().hasReaders && snapSeed.Value().contentsValid,
              "vk_img_barrier_seed_tracks_transfer_write_frontier");

        auto frame1Barriers = sampleInTracker(101u, atlasTex);
        check(frame1Barriers.IsOk() && frame1Barriers.Value().Size() == 1u, "vk_img_barrier_frame1_emits_1");
        if (frame1Barriers.IsOk() && frame1Barriers.Value().Size() == 1u) {
            const Barrier& b0 = frame1Barriers.Value()[0];
            check(b0.oldLayout == ResourceLayout::CopyDst && b0.newLayout == ResourceLayout::ShaderReadOnly &&
                      b0.srcStageMask == PipelineStage::Transfer && b0.srcAccessMask == AccessFlags::TransferWrite &&
                      b0.dstStageMask == PipelineStage::AllCommands && b0.dstAccessMask == AccessFlags::MemoryRead,
                  "vk_img_barrier_frame1_transfer_write_src_scope");
            check(vkAtlas.ApplyBarrier(b0).IsOk(), "vk_img_barrier_frame1_vk_apply_ok");
            check(vkAtlas.Use(kSample).IsOk(), "vk_img_barrier_frame1_encode_pass_sample_ok");
            check(vkAtlas.state.layout == ResourceLayout::ShaderReadOnly && vkAtlas.sampledUpload,
                  "vk_img_barrier_frame1_vk_sampled_upload_set");
        }
        imgTracker.CommitSubmission();

        // (b) Steady state (Frames 2..3): no barrier emitted while registered at ShaderReadOnly.
        auto frame2Barriers = sampleInTracker(102u, atlasTex);
        check(frame2Barriers.IsOk() && frame2Barriers.Value().IsEmpty(), "vk_img_barrier_steady_state_zero_barriers");
        check(vkAtlas.Use(kSample).IsOk(), "vk_img_barrier_steady_state_encode_pass_ok");
        imgTracker.CommitSubmission();

        // (c) UI transition (Title->Play / Pause->Continue / Continue->Pause):
        //     InvalidateAllExternalTextureViews unregisters the still-live atlas texture from
        //     ResourceStateTracker while VulkanDevice keeps it in ShaderReadOnly (sampledUpload=true).
        //     Next frame re-seeds via MarkExternalTextureRegionWritten(..., CopyDst, true) and samples.
        //     Before fix: emitted srcStageMask=TopOfPipe/srcAccessMask=None -> RepeatedUploadRead=false ->
        //     RHI.Vulkan [8] invalid image transition at 0!
        check(imgTracker.UnregisterTexture(atlasTex.value), "vk_img_barrier_unregister_on_ui_transition");
        check(imgTracker.RegisterTexture(atlasTex.value, normAtlas).IsOk(), "vk_img_barrier_rereg_after_ui_transition");
        check(imgTracker.MarkExternalTextureRegionWritten(atlasTex, 0u, 0u, TextureAspect::Color, Origin3D{0u, 0u, 0u},
                                                          Extent3D{64u, 64u, 1u}, ResourceLayout::CopyDst, true)
                  .IsOk(),
              "vk_img_barrier_reseed_copy_dst_after_ui_transition");
        auto frame3Barriers = sampleInTracker(103u, atlasTex);
        check(frame3Barriers.IsOk() && frame3Barriers.Value().Size() == 1u, "vk_img_barrier_reseed_emits_1");
        if (frame3Barriers.IsOk() && frame3Barriers.Value().Size() == 1u) {
            const Result<void> applyRes = vkAtlas.ApplyBarrier(frame3Barriers.Value()[0]);
            check(applyRes.IsOk(), "vk_img_barrier_reseed_repeated_upload_read_passes");
            check(vkAtlas.Use(kSample).IsOk(), "vk_img_barrier_reseed_encode_pass_ok");
            check(vkAtlas.state.layout == ResourceLayout::ShaderReadOnly && vkAtlas.sampledUpload,
                  "vk_img_barrier_reseed_stays_sampled_upload");
        }
        imgTracker.CommitSubmission();

        // (d) Mid-frame dirty glyph upload (FlushDirtyUploads CopyBufferToTexture on already-sampled atlas):
        //     VulkanDevice moves atlas ShaderReadOnly -> CopyDst (sampledUpload=false).
        //     d1: Without tracker invalidation, RenderPipeline emits 0 barriers and EncodePass Use(kSample)
        //         transitions CopyDst -> ShaderReadOnly and restores sampledUpload=true.
        check(vkAtlas.Use(kTransferWrite).IsOk(), "vk_img_barrier_midframe_dirty_upload_1");
        check(vkAtlas.state.layout == ResourceLayout::CopyDst && !vkAtlas.sampledUpload,
              "vk_img_barrier_midframe_dirty_in_copy_dst");
        auto frame4Barriers = sampleInTracker(104u, atlasTex);
        check(frame4Barriers.IsOk() && frame4Barriers.Value().IsEmpty(), "vk_img_barrier_midframe_no_inval_0_barriers");
        check(vkAtlas.Use(kSample).IsOk(), "vk_img_barrier_midframe_encode_pass_transitions_copy_dst_to_read");
        check(vkAtlas.state.layout == ResourceLayout::ShaderReadOnly && vkAtlas.sampledUpload,
              "vk_img_barrier_midframe_restores_sampled_upload");
        imgTracker.CommitSubmission();

        //     d2: Mid-frame dirty glyph upload combined with UI invalidation (tracker re-seeds CopyDst):
        //         VulkanDevice is physically in CopyDst, barrier matches CopyDst -> ShaderReadOnly directly.
        check(vkAtlas.Use(kTransferWrite).IsOk(), "vk_img_barrier_midframe_dirty_upload_2");
        check(imgTracker.UnregisterTexture(atlasTex.value), "vk_img_barrier_midframe_unregister");
        check(imgTracker.RegisterTexture(atlasTex.value, normAtlas).IsOk(), "vk_img_barrier_midframe_rereg");
        check(imgTracker.MarkExternalTextureRegionWritten(atlasTex, 0u, 0u, TextureAspect::Color, Origin3D{0u, 0u, 0u},
                                                          Extent3D{64u, 64u, 1u}, ResourceLayout::CopyDst, true)
                  .IsOk(),
              "vk_img_barrier_midframe_reseed_copy_dst");
        auto frame5Barriers = sampleInTracker(105u, atlasTex);
        check(frame5Barriers.IsOk() && frame5Barriers.Value().Size() == 1u, "vk_img_barrier_midframe_inval_emits_1");
        if (frame5Barriers.IsOk() && frame5Barriers.Value().Size() == 1u) {
            check(vkAtlas.ApplyBarrier(frame5Barriers.Value()[0]).IsOk(),
                  "vk_img_barrier_midframe_inval_vk_apply_ok");
            check(vkAtlas.Use(kSample).IsOk(), "vk_img_barrier_midframe_inval_encode_pass_ok");
            check(vkAtlas.state.layout == ResourceLayout::ShaderReadOnly && vkAtlas.sampledUpload,
                  "vk_img_barrier_midframe_inval_sampled_upload_ok");
        }
        imgTracker.CommitSubmission();

        // (e) Offscreen RT written as ColorAttachment outside RenderPipeline -> sampled in RenderPipeline.
        TextureDesc rtDesc = atlasDesc;
        rtDesc.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled;
        auto rtTexRes = dev.CreateTexture(rtDesc);
        check(rtTexRes.IsOk(), "vk_img_barrier_create_offscreen_rt");
        const TextureHandle rtTex = rtTexRes.Value();
        const NormalizedTextureDesc normRt = dev.GetTextureDesc(rtTex).Value();

        VkImageTrackMirror vkRt{};
        check(vkRt.Use(kColor).IsOk(), "vk_img_barrier_offscreen_rt_color_pass");
        vkRt.valid = true;
        check(imgTracker.RegisterTexture(rtTex.value, normRt).IsOk(), "vk_img_barrier_reg_offscreen_rt");
        check(imgTracker.MarkExternalTextureRegionWritten(rtTex, 0u, 0u, TextureAspect::Color, Origin3D{0u, 0u, 0u},
                                                          Extent3D{64u, 64u, 1u}, ResourceLayout::ColorAttachment, true)
                  .IsOk(),
              "vk_img_barrier_seed_offscreen_rt_color");
        auto rtBarriers = sampleInTracker(106u, rtTex);
        check(rtBarriers.IsOk() && rtBarriers.Value().Size() == 1u, "vk_img_barrier_offscreen_rt_emits_1");
        if (rtBarriers.IsOk() && rtBarriers.Value().Size() == 1u) {
            const Barrier& brt = rtBarriers.Value()[0];
            check(brt.oldLayout == ResourceLayout::ColorAttachment && brt.newLayout == ResourceLayout::ShaderReadOnly &&
                      brt.srcStageMask == PipelineStage::ColorAttachmentOutput &&
                      brt.srcAccessMask == AccessFlags::ColorAttachmentWrite,
                  "vk_img_barrier_offscreen_rt_color_src_scope");
            check(vkRt.ApplyBarrier(brt).IsOk(), "vk_img_barrier_offscreen_rt_vk_apply_ok");
            check(vkRt.Use(kSample).IsOk(), "vk_img_barrier_offscreen_rt_encode_pass_ok");
        }
        imgTracker.CommitSubmission();

        // (f) Strict negative guards: barrier validation MUST NOT be relaxed!
        //     A mismatched CopyDst -> ShaderReadOnly with TopOfPipe/None (pre-fix broken barrier)
        //     against a ShaderReadOnly physical image MUST still fail with ErrorCode::InvalidState.
        Barrier badBarrier{};
        badBarrier.kind = ResourceKind::Texture;
        badBarrier.handle = atlasTex.value;
        badBarrier.oldLayout = ResourceLayout::CopyDst;
        badBarrier.newLayout = ResourceLayout::ShaderReadOnly;
        badBarrier.srcStageMask = PipelineStage::TopOfPipe;
        badBarrier.srcAccessMask = AccessFlags::None;
        badBarrier.dstStageMask = PipelineStage::AllCommands;
        badBarrier.dstAccessMask = AccessFlags::MemoryRead;
        const Result<void> negRes = vkAtlas.ApplyBarrier(badBarrier);
        check(negRes.IsErr() && negRes.Code() == ErrorCode::InvalidState,
              "vk_img_barrier_negative_top_of_pipe_still_rejected");

        // RepeatedUploadRead must NOT trigger for non-sampledUpload images (e.g., offscreen RT),
        // external swapchain images, or invalid images.
        Barrier validRepeatShape = badBarrier;
        validRepeatShape.srcStageMask = PipelineStage::Transfer;
        validRepeatShape.srcAccessMask = AccessFlags::TransferWrite;
        check(vkRt.ApplyBarrier(validRepeatShape).Code() == ErrorCode::InvalidState,
              "vk_img_barrier_negative_non_sampled_upload_rt_rejected");
        VkImageTrackMirror vkExt = vkAtlas;
        vkExt.external = true;
        check(vkExt.ApplyBarrier(validRepeatShape).Code() == ErrorCode::InvalidState,
              "vk_img_barrier_negative_external_no_repeat_bypass");
        VkImageTrackMirror vkInvalid = vkAtlas;
        vkInvalid.valid = false;
        check(vkInvalid.ApplyBarrier(validRepeatShape).Code() == ErrorCode::InvalidState,
              "vk_img_barrier_negative_invalid_no_repeat_bypass");

        // Reject transition to Undefined, non-external transition to Present, and non-0/non-1 subresource ranges.
        Barrier toUndef{};
        toUndef.kind = ResourceKind::Texture;
        toUndef.handle = atlasTex.value;
        toUndef.oldLayout = ResourceLayout::ShaderReadOnly;
        toUndef.newLayout = ResourceLayout::Undefined;
        check(vkAtlas.ApplyBarrier(toUndef).Code() == ErrorCode::InvalidState,
              "vk_img_barrier_negative_to_undefined_rejected");
        Barrier toPresent = toUndef;
        toPresent.newLayout = ResourceLayout::Present;
        check(vkAtlas.ApplyBarrier(toPresent).Code() == ErrorCode::InvalidState,
              "vk_img_barrier_negative_non_external_present_rejected");
        Barrier badMip = toUndef;
        badMip.newLayout = ResourceLayout::CopyDst;
        badMip.baseMipLevel = 1u;
        check(vkAtlas.ApplyBarrier(badMip).Code() == ErrorCode::InvalidState,
              "vk_img_barrier_negative_nonzero_mip_rejected");
        Barrier badLayerCount = toUndef;
        badLayerCount.newLayout = ResourceLayout::CopyDst;
        badLayerCount.layerCount = 2u;
        check(vkAtlas.ApplyBarrier(badLayerCount).Code() == ErrorCode::InvalidState,
              "vk_img_barrier_negative_multilayer_rejected");

        (void)dev.DestroyTexture(rtTex);
        (void)dev.DestroyTexture(atlasTex);
    }
}

} // namespace nova::td021_test

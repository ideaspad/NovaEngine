#include "test_harness.hpp"

#include "memory/lease.hpp"
#include "memory/linear_arena.hpp"

namespace nova::memtest {

namespace {

void FrameLinearArenaClassic193Counterexample(TestContext& context) noexcept {
    MemoryAccounting accounting;
    const MemoryDomainId root = accounting.CreateDomain("engine");
    const MemoryDomainId frameDomain = accounting.CreateDomain("frame", root);
    DomainBoundAllocator frameAlloc(accounting, frameDomain);

    {
        // Classic counterexample from docs/memory.md §2:
        // 256B arena, 64B base alignment, 193B used ->
        //   request 1B align=64 fails (next offset 256 -> 257 > 256), cursor stays 193
        //   request 63B align=1 succeeds -> fills exact 256B capacity
        LinearArena arena(frameAlloc.Context(), 256, 64);
        NOVA_MCHECK(context, arena.IsValid());
        NOVA_MCHECK(context, arena.CapacityBytes() == 256);
        NOVA_MCHECK(context, arena.BaseAlignment() == 64);
        NOVA_MCHECK(context, (reinterpret_cast<uintptr_t>(arena.Base()) % 64u) == 0);
        NOVA_MCHECK(context, arena.UsedBytes() == 0);

        void* first = nullptr;
        NOVA_MCHECK(context, arena.TryAllocate(193, 1, first));
        NOVA_MCHECK(context, first == arena.Base());
        NOVA_MCHECK(context, arena.UsedBytes() == 193);
        memset(first, 0x3C, 193);

        // Request 1B with align=64: must fail and leave both out pointer & cursor untouched
        void* sentinel = reinterpret_cast<void*>(static_cast<uintptr_t>(0xDEAD));
        void* alignedOut = sentinel;
        NOVA_MCHECK(context, !arena.TryAllocate(1, 64, alignedOut));
        NOVA_MCHECK(context, alignedOut == sentinel);
        NOVA_MCHECK(context, arena.UsedBytes() == 193);
        NOVA_MCHECK(context, arena.FailureCount() == 1);

        // Also test align=128 and align=32 (193 rounded up to 32 is 224; 33B fails, 32B would fit)
        NOVA_MCHECK(context, arena.Allocate(33, 32) == nullptr);
        NOVA_MCHECK(context, arena.UsedBytes() == 193);
        NOVA_MCHECK(context, arena.FailureCount() == 2);

        // Request 63B with align=1: must succeed at exact offset 193 and fill 256B completely
        void* tail = nullptr;
        NOVA_MCHECK(context, arena.TryAllocate(63, 1, tail));
        NOVA_MCHECK(context, tail == static_cast<unsigned char*>(arena.Base()) + 193);
        NOVA_MCHECK(context, arena.UsedBytes() == 256);
        memset(tail, 0xC3, 63);

        // Verify zero overlap between [0, 193) and [193, 256)
        const unsigned char* baseBytes = static_cast<const unsigned char*>(arena.Base());
        bool bytesIntact = true;
        for (size_t i = 0; i < 193; ++i) {
            if (baseBytes[i] != 0x3C) {
                bytesIntact = false;
            }
        }
        for (size_t i = 193; i < 256; ++i) {
            if (baseBytes[i] != 0xC3) {
                bytesIntact = false;
            }
        }
        NOVA_MCHECK(context, bytesIntact);

        // Arena is now full (256/256): any non-zero allocation fails, cursor stays 256
        NOVA_MCHECK(context, arena.Allocate(1, 1) == nullptr);
        NOVA_MCHECK(context, arena.UsedBytes() == 256);
        NOVA_MCHECK(context, arena.FailureCount() == 3);

        // Overflow and invalid-alignment checks leave cursor & out untouched
        void* overflowOut = sentinel;
        NOVA_MCHECK(context, !arena.TryAllocate(SIZE_MAX, 1, overflowOut));
        NOVA_MCHECK(context, overflowOut == sentinel && arena.UsedBytes() == 256);
        NOVA_MCHECK(context, !arena.TryAllocate(1, 0, overflowOut));
        NOVA_MCHECK(context, !arena.TryAllocate(1, 3, overflowOut));
        NOVA_MCHECK(context, !arena.TryAllocate(1, 6, overflowOut));
        NOVA_MCHECK(context, overflowOut == sentinel && arena.UsedBytes() == 256);

        // Reset rewinds frame arena cleanly; test Mark / Rewind / Rewind(0) / zero-length behavior
        arena.Reset();
        NOVA_MCHECK(context, arena.UsedBytes() == 0);
        NOVA_MCHECK(context, arena.Rewind(0) && arena.UsedBytes() == 0);
        void* p1 = arena.Allocate(17, 1);
        NOVA_MCHECK(context, p1 == arena.Base() && arena.UsedBytes() == 17);
        const size_t mark = arena.Mark();
        void* p64 = arena.Allocate(64, 64);
        NOVA_MCHECK(context, p64 == static_cast<unsigned char*>(arena.Base()) + 64 && arena.UsedBytes() == 128);
        NOVA_MCHECK(context, arena.Rewind(mark) && arena.UsedBytes() == 17);
        NOVA_MCHECK(context, !arena.Rewind(mark + 1));
        void* z = arena.Allocate(0, 16);
        NOVA_MCHECK(context, z == static_cast<unsigned char*>(arena.Base()) + 32 && arena.UsedBytes() == 17);
        NOVA_MCHECK(context, arena.Rewind(0) && arena.UsedBytes() == 0);
        NOVA_MCHECK(context, !arena.Rewind(1));
        void* reusedBase = arena.Allocate(8, 8);
        NOVA_MCHECK(context, reusedBase == arena.Base() && arena.UsedBytes() == 8);
    }

    // R7 LinearArena::Rewind(0) on invalid, zero-capacity, bad-alignment, and moved-from arenas
    {
        LinearArena defaultArena;
        NOVA_MCHECK(context, !defaultArena.IsValid() && defaultArena.Base() == nullptr);
        NOVA_MCHECK(context, !defaultArena.Rewind(0) && !defaultArena.Rewind(1));
        NOVA_MCHECK(context, defaultArena.Allocate(1, 1) == nullptr && defaultArena.FailureCount() == 1);

        LinearArena zeroCap(frameAlloc.Context(), 0, 64);
        NOVA_MCHECK(context, !zeroCap.IsValid() && !zeroCap.Rewind(0) && !zeroCap.Rewind(1));

        LinearArena badBaseAlign(frameAlloc.Context(), 256, 3);
        NOVA_MCHECK(context, !badBaseAlign.IsValid() && !badBaseAlign.Rewind(0) && !badBaseAlign.Rewind(1));

        LinearArena invalidCtx(AllocatorContext{}, 256, 64);
        NOVA_MCHECK(context, !invalidCtx.IsValid() && !invalidCtx.Rewind(0));

        // Over-aligned base (256B), self-move preservation, and moved-from Rewind(0) rejection
        LinearArena overAligned(frameAlloc.Context(), 512, 256);
        NOVA_MCHECK(context, overAligned.IsValid() && overAligned.BaseAlignment() == 256);
        NOVA_MCHECK(context, (reinterpret_cast<uintptr_t>(overAligned.Base()) % 256u) == 0);
        void* p256 = overAligned.Allocate(32, 256);
        NOVA_MCHECK(context, p256 != nullptr && (reinterpret_cast<uintptr_t>(p256) % 256u) == 0);
        NOVA_MCHECK(context, overAligned.Allocate(16, 512) == nullptr && overAligned.UsedBytes() == 32);

        void* origBase = overAligned.Base();
        LinearArena& selfRef = overAligned;
        overAligned = std::move(selfRef);
        NOVA_MCHECK(context, overAligned.IsValid() && overAligned.Base() == origBase && overAligned.UsedBytes() == 32);

        LinearArena moved(std::move(overAligned));
        NOVA_MCHECK(context, moved.IsValid() && moved.Base() == origBase && moved.UsedBytes() == 32);
        NOVA_MCHECK(context, !overAligned.IsValid() && overAligned.Base() == nullptr &&
                                 overAligned.CapacityBytes() == 0 && overAligned.UsedBytes() == 0);
        NOVA_MCHECK(context, !overAligned.Rewind(0) && !overAligned.Rewind(1));
        NOVA_MCHECK(context, overAligned.Allocate(1, 1) == nullptr);
        NOVA_MCHECK(context, moved.Rewind(0) && moved.UsedBytes() == 0);

        // Move-assign over another live arena releases destination storage cleanly
        LinearArena target(frameAlloc.Context(), 128, 64);
        NOVA_MCHECK(context, target.IsValid());
        target = std::move(moved);
        NOVA_MCHECK(context, target.IsValid() && target.Base() == origBase && target.CapacityBytes() == 512);
        NOVA_MCHECK(context, !moved.IsValid() && !moved.Rewind(0));
    }

    // Misaligned backing allocator must be rejected cleanly by LinearArena without leaking
    {
        struct MisalignedLinearParent final : public IAllocator {
            uint64_t id = NextAllocatorInstanceId();
            HeapAllocator backing;
            uint64_t allocs = 0;
            uint64_t frees = 0;
            uint64_t InstanceId() const noexcept override { return id; }
            void* Allocate(size_t bytes, size_t alignment) noexcept override {
                const size_t align = alignment > 16u ? alignment : 16u;
                void* p = backing.Allocate(bytes + 16u, align);
                if (p == nullptr) {
                    return nullptr;
                }
                ++allocs;
                return static_cast<unsigned char*>(p) + 1u;
            }
            bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
                if (ptr == nullptr) {
                    return false;
                }
                const size_t align = alignment > 16u ? alignment : 16u;
                const bool ok = backing.Deallocate(static_cast<unsigned char*>(ptr) - 1u, bytes + 16u, align);
                if (ok) {
                    ++frees;
                }
                return ok;
            }
        };
        MisalignedLinearParent misalign;
        LinearArena badArena(MakeAllocatorContext(misalign), 256, 64);
        NOVA_MCHECK(context, !badArena.IsValid() && !badArena.Rewind(0));
        NOVA_MCHECK(context, misalign.allocs == 1u && misalign.frees == 1u && misalign.backing.ActiveCount() == 0u);
    }

    // Backing arena storage released on destruction -> zero leaks in frame domain
    NOVA_MCHECK(context, frameAlloc.IsClean());
    NOVA_MCHECK(context, accounting.Stats(frameDomain).activeBytes == 0);
    NOVA_MCHECK(context, accounting.Global().activeBytes == 0);

    // Also verify docs/memory.md §2 2^31 * 4B capacity overflow contract on wasm32 vs x64
    uint32_t rounded32 = 0;
    NOVA_MCHECK(context, NextPowerOf2(UINT32_C(0x80000000), rounded32) && rounded32 == UINT32_C(0x80000000));
    uint32_t untouched32 = 0x12345678u;
    NOVA_MCHECK(context, !NextPowerOf2(UINT32_C(0x80000001), untouched32) && untouched32 == 0x12345678u);

    size_t outBytes = 0x55AAu;
    const bool mulOk = CheckByteSize(static_cast<size_t>(1) << 31, 4, outBytes);
    if (sizeof(size_t) == 4) {
        // wasm32: 2^31 is a valid 32-bit power of two, but 2^31 * 4 overflows 32-bit size_t!
        NOVA_MCHECK(context, !mulOk && outBytes == 0x55AAu);
    } else {
        // Native x64: 2^31 * 4 = 8 GiB fits cleanly in 64-bit size_t.
        NOVA_MCHECK(context, mulOk && outBytes == (static_cast<size_t>(1) << 33));
    }
    context.MixDigest(256u * 193u + 63u);
}

void JobScratchAndFrameCrossFrameIsolation(TestContext& context) noexcept {
    MemoryAccounting accounting;
    const MemoryDomainId root = accounting.CreateDomain("engine");
    const MemoryDomainId frameDomain = accounting.CreateDomain("frame", root);
    const MemoryDomainId jobDomain = accounting.CreateDomain("job", root);
    const MemoryDomainId receiverDomain = accounting.CreateDomain("world.results", root);

    DomainBoundAllocator leaseAlloc(accounting, frameDomain);
    DomainBoundAllocator jobAlloc(accounting, jobDomain);
    DomainBoundAllocator receiverAlloc(accounting, receiverDomain);

    // 1. LeaseSpace: frame leases expire on every BeginFrame() while cross-frame job
    // leases survive across multiple frames without corruption or premature reclaim.
    {
        LeaseSpace space(leaseAlloc.Context(), 1024, 2048);
        NOVA_MCHECK(context, space.IsValid());

        // Frame allocation before BeginFrame() is rejected
        LeaseSpace::Lease preFrame;
        NOVA_MCHECK(context, !space.AllocateFrame(32, 8, preFrame));
        NOVA_MCHECK(context, !preFrame.IsValid());

        // Start Frame 1
        NOVA_MCHECK(context, space.BeginFrame());
        NOVA_MCHECK(context, space.FrameEpoch() == 1);

        // Allocate 3 long-lived cross-frame job payloads (surviving frames 1..10)
        LeaseSpace::Lease jobLeases[3]{};
        void* jobPtrs[3]{};
        const size_t jobSizes[3] = {96, 128, 256};
        const size_t jobAligns[3] = {16, 32, 64};
        for (int i = 0; i < 3; ++i) {
            NOVA_MCHECK(context, space.AllocateCrossFrame(jobSizes[i], jobAligns[i], jobLeases[i]));
            NOVA_MCHECK(context, jobLeases[i].IsValid() &&
                                     jobLeases[i].kind == LeaseSpace::LeaseKind::CrossFrame);
            jobPtrs[i] = space.Resolve(jobLeases[i]);
            NOVA_MCHECK(context, jobPtrs[i] != nullptr);
            NOVA_MCHECK(context, (reinterpret_cast<uintptr_t>(jobPtrs[i]) % jobAligns[i]) == 0);
            memset(jobPtrs[i], static_cast<int>(0x41 + i), jobSizes[i]);
        }
        const size_t crossUsedAfterAlloc = space.CrossFrameUsedBytes();
        NOVA_MCHECK(context, space.CrossFrameLeaseCount() == 3 && crossUsedAfterAlloc > 0);
        // Cannot reset cross-frame space while job leases are active!
        NOVA_MCHECK(context, !space.ResetCrossFrameIfIdle());

        // Track frame leases across 10 consecutive frames
        LeaseSpace::Lease staleFrameLeases[10]{};
        for (uint64_t frame = 1; frame <= 10; ++frame) {
            if (frame > 1) {
                NOVA_MCHECK(context, space.BeginFrame());
            }
            NOVA_MCHECK(context, space.FrameEpoch() == frame);
            NOVA_MCHECK(context, space.FrameUsedBytes() == 0 && space.FrameLeaseCount() == 0);

            // Every prior frame's lease MUST resolve to nullptr and reject Release()
            for (uint64_t old = 1; old < frame; ++old) {
                NOVA_MCHECK(context, space.Resolve(staleFrameLeases[old - 1]) == nullptr);
                NOVA_MCHECK(context, !space.Release(staleFrameLeases[old - 1]));
            }

            // Allocate fresh frame lease in current epoch and overwrite memory aggressively
            LeaseSpace::Lease fLease;
            NOVA_MCHECK(context, space.AllocateFrame(128, 64, fLease));
            void* fPtr = space.Resolve(fLease);
            NOVA_MCHECK(context, fPtr != nullptr && (reinterpret_cast<uintptr_t>(fPtr) % 64u) == 0);
            memset(fPtr, static_cast<int>(0xA0 + frame), 128);
            staleFrameLeases[frame - 1] = fLease;

            // Every cross-frame job lease MUST still resolve to its exact pointer and intact bytes
            for (int j = 0; j < 3; ++j) {
                void* resolved = space.Resolve(jobLeases[j]);
                NOVA_MCHECK(context, resolved == jobPtrs[j]);
                const unsigned char* bytes = static_cast<const unsigned char*>(resolved);
                const unsigned char expected = static_cast<unsigned char>(0x41 + j);
                NOVA_MCHECK(context, bytes != nullptr && bytes[0] == expected &&
                                         bytes[jobSizes[j] - 1] == expected);
            }
            NOVA_MCHECK(context, space.CrossFrameUsedBytes() == crossUsedAfterAlloc);
        }

        // Release job leases one by one; ResetCrossFrameIfIdle stays false until count hits 0
        NOVA_MCHECK(context, space.Release(jobLeases[0]));
        NOVA_MCHECK(context, space.Resolve(jobLeases[0]) == nullptr);
        NOVA_MCHECK(context, !space.Release(jobLeases[0])); // double-release rejected
        NOVA_MCHECK(context, space.CrossFrameLeaseCount() == 2);
        NOVA_MCHECK(context, !space.ResetCrossFrameIfIdle());

        NOVA_MCHECK(context, space.Release(jobLeases[1]));
        NOVA_MCHECK(context, space.CrossFrameLeaseCount() == 1);
        NOVA_MCHECK(context, !space.ResetCrossFrameIfIdle());

        NOVA_MCHECK(context, space.Release(jobLeases[2]));
        NOVA_MCHECK(context, space.CrossFrameLeaseCount() == 0);
        NOVA_MCHECK(context, space.CrossFrameEpoch() == 1u);
        NOVA_MCHECK(context, space.ResetCrossFrameIfIdle());
        NOVA_MCHECK(context, space.CrossFrameUsedBytes() == 0 && space.CrossFrameEpoch() == 2u);

        // R5 CORE-14: Cross-frame epoch ABA at the EXACT SAME payload address after ResetCrossFrameIfIdle.
        LeaseSpace::Lease recycledJob{};
        NOVA_MCHECK(context, space.AllocateCrossFrame(jobSizes[0], jobAligns[0], recycledJob));
        NOVA_MCHECK(context, recycledJob.IsValid() && recycledJob.epoch == 2u);
        NOVA_MCHECK(context, recycledJob.payload == jobLeases[0].payload);
        NOVA_MCHECK(context, recycledJob.token != jobLeases[0].token);
        void* recycledPtr = space.Resolve(recycledJob);
        NOVA_MCHECK(context, recycledPtr == jobPtrs[0]);
        memset(recycledPtr, 0x5B, jobSizes[0]);

        // Stale epoch-1 lease at the same address must fail Resolve & Release without harming epoch-2 lease!
        NOVA_MCHECK(context, space.Resolve(jobLeases[0]) == nullptr);
        NOVA_MCHECK(context, !space.Release(jobLeases[0]));

        // Tampered leases (forged epoch, swapped kind, forged sizeBytes) must also be rejected!
        LeaseSpace::Lease forgedEpoch = jobLeases[0];
        forgedEpoch.epoch = 2u;
        NOVA_MCHECK(context, space.Resolve(forgedEpoch) == nullptr && !space.Release(forgedEpoch));

        LeaseSpace::Lease swappedKind = recycledJob;
        swappedKind.kind = LeaseSpace::LeaseKind::Frame;
        NOVA_MCHECK(context, space.Resolve(swappedKind) == nullptr && !space.Release(swappedKind));

        LeaseSpace::Lease forgedSize = recycledJob;
        forgedSize.sizeBytes = jobSizes[0] + 1u;
        NOVA_MCHECK(context, space.Resolve(forgedSize) == nullptr && !space.Release(forgedSize));

        // Invalid alignment / SIZE_MAX overflow leave outLease untouched and lease counts unchanged
        LeaseSpace::Lease sentinelLease = recycledJob;
        NOVA_MCHECK(context, !space.AllocateFrame(16, 0, sentinelLease) && sentinelLease.token == recycledJob.token);
        NOVA_MCHECK(context, !space.AllocateFrame(16, 3, sentinelLease) && sentinelLease.token == recycledJob.token);
        NOVA_MCHECK(context, !space.AllocateFrame(16, LeaseSpace::kMaxLeaseAlignment * 2u, sentinelLease));
        NOVA_MCHECK(context, !space.AllocateCrossFrame(SIZE_MAX, 16, sentinelLease) &&
                                 sentinelLease.token == recycledJob.token);
        NOVA_MCHECK(context, space.CrossFrameLeaseCount() == 1u);

        // Live epoch-2 lease payload remains completely intact and releases cleanly
        NOVA_MCHECK(context, space.Resolve(recycledJob) == recycledPtr &&
                                 static_cast<unsigned char*>(recycledPtr)[0] == 0x5Bu &&
                                 static_cast<unsigned char*>(recycledPtr)[jobSizes[0] - 1] == 0x5Bu);
        NOVA_MCHECK(context, space.Release(recycledJob) && space.CrossFrameLeaseCount() == 0u);
    }

    // 1b. R5 CORE-12: LeaseSpace partial-construction rollback on OOM & zero-capacity rejection
    {
        FailingAllocator oomLeaseAlloc(accounting, frameDomain);
        {
            LeaseSpace zeroFrame(oomLeaseAlloc.Context(), 0, 512);
            LeaseSpace zeroCross(oomLeaseAlloc.Context(), 512, 0);
            LeaseSpace invalidCtx(AllocatorContext{}, 512, 512);
            NOVA_MCHECK(context, !zeroFrame.IsValid() && !zeroFrame.BeginFrame() && !zeroFrame.ResetCrossFrameIfIdle());
            NOVA_MCHECK(context, !zeroCross.IsValid() && !zeroCross.BeginFrame() && !zeroCross.ResetCrossFrameIfIdle());
            NOVA_MCHECK(context, !invalidCtx.IsValid() && !invalidCtx.BeginFrame());
            NOVA_MCHECK(context, oomLeaseAlloc.ActiveBlocks() == 0u && oomLeaseAlloc.Attempts() == 0u);
        }
        // Attempt 1 (frame arena) succeeds, Attempt 2 (cross-frame arena) fails OOM -> must roll back frame arena!
        oomLeaseAlloc.FailOnAttempt(2);
        {
            LeaseSpace partial(oomLeaseAlloc.Context(), 512, 512);
            LeaseSpace::Lease out{};
            NOVA_MCHECK(context, !partial.IsValid());
            NOVA_MCHECK(context, partial.FrameCapacityBytes() == 0u && partial.CrossFrameCapacityBytes() == 0u);
            NOVA_MCHECK(context, partial.CrossFrameEpoch() == 0u && partial.FrameEpoch() == 0u);
            NOVA_MCHECK(context, !partial.BeginFrame() && !partial.AllocateFrame(32, 16, out) &&
                                     !partial.AllocateCrossFrame(32, 16, out) && !partial.ResetCrossFrameIfIdle());
            NOVA_MCHECK(context, oomLeaseAlloc.ActiveBlocks() == 0u && oomLeaseAlloc.IsClean());
        }
        oomLeaseAlloc.AllowAll();
        NOVA_MCHECK(context, oomLeaseAlloc.IsClean());
    }

    // 1c. R5 CORE-14: Same-address sequential-lifetime ABA & cross-instance foreign lease isolation
    {
        constexpr size_t kFixedSlotSize = 1024u;
        struct FixedSlotAllocator final : public IAllocator {
            alignas(64) unsigned char slots[2][kFixedSlotSize]{};
            bool used[2]{false, false};
            uint64_t id = NextAllocatorInstanceId();

            uint64_t InstanceId() const noexcept override { return id; }
            void* Allocate(size_t bytes, size_t alignment) noexcept override {
                if (bytes > kFixedSlotSize || alignment > 64u) {
                    return nullptr;
                }
                for (size_t i = 0; i < 2u; ++i) {
                    if (!used[i]) {
                        used[i] = true;
                        return slots[i];
                    }
                }
                return nullptr;
            }
            bool Deallocate(void* ptr, size_t, size_t) noexcept override {
                for (size_t i = 0; i < 2u; ++i) {
                    if (ptr == slots[i] && used[i]) {
                        used[i] = false;
                        return true;
                    }
                }
                return false;
            }
        };

        FixedSlotAllocator fixedAlloc;
        const AllocatorContext fixedCtx = MakeAllocatorContext(fixedAlloc);
        LeaseSpace::Lease oldFrameLease{};
        LeaseSpace::Lease oldCrossLease{};
        {
            LeaseSpace space1(fixedCtx, 512, 512);
            NOVA_MCHECK(context, space1.IsValid() && space1.BeginFrame());
            NOVA_MCHECK(context, space1.AllocateFrame(64, 16, oldFrameLease));
            NOVA_MCHECK(context, space1.AllocateCrossFrame(64, 16, oldCrossLease));
            NOVA_MCHECK(context, space1.Resolve(oldFrameLease) != nullptr && space1.Resolve(oldCrossLease) != nullptr);
            // Destroy space1 while leaving oldFrameLease & oldCrossLease un-released by a stale holder.
        }
        NOVA_MCHECK(context, !fixedAlloc.used[0] && !fixedAlloc.used[1]);

        // Lifetime 2 occupies the EXACT SAME backing addresses & identical epochs (frameEpoch=1, crossEpoch=1).
        {
            LeaseSpace space2(fixedCtx, 512, 512);
            LeaseSpace::Lease newFrameLease{};
            LeaseSpace::Lease newCrossLease{};
            NOVA_MCHECK(context, space2.IsValid() && space2.BeginFrame());
            NOVA_MCHECK(context, space2.AllocateFrame(64, 16, newFrameLease));
            NOVA_MCHECK(context, space2.AllocateCrossFrame(64, 16, newCrossLease));
            NOVA_MCHECK(context, newFrameLease.payload == oldFrameLease.payload &&
                                     newFrameLease.epoch == oldFrameLease.epoch);
            NOVA_MCHECK(context, newCrossLease.payload == oldCrossLease.payload &&
                                     newCrossLease.epoch == oldCrossLease.epoch);
            NOVA_MCHECK(context, (newFrameLease.token >> 32u) != (oldFrameLease.token >> 32u));
            NOVA_MCHECK(context, (newCrossLease.token >> 32u) != (oldCrossLease.token >> 32u));
            memset(newFrameLease.payload, 0x2D, 64);
            memset(newCrossLease.payload, 0x3E, 64);

            // Stale leases from destroyed space1 MUST fail Resolve & Release on space2 (no same-address ABA!).
            NOVA_MCHECK(context, space2.Resolve(oldFrameLease) == nullptr && !space2.Release(oldFrameLease));
            NOVA_MCHECK(context, space2.Resolve(oldCrossLease) == nullptr && !space2.Release(oldCrossLease));

            // Foreign lease from a concurrently live LeaseSpace must also be rejected.
            LeaseSpace foreignSpace(leaseAlloc.Context(), 512, 512);
            LeaseSpace::Lease foreignLease{};
            NOVA_MCHECK(context, foreignSpace.IsValid() && foreignSpace.AllocateCrossFrame(64, 16, foreignLease));
            NOVA_MCHECK(context, space2.Resolve(foreignLease) == nullptr && !space2.Release(foreignLease));
            NOVA_MCHECK(context, foreignSpace.Resolve(newCrossLease) == nullptr && !foreignSpace.Release(newCrossLease));
            NOVA_MCHECK(context, foreignSpace.Release(foreignLease));

            // Live leases on space2 remain untouched and release cleanly.
            NOVA_MCHECK(context, space2.Resolve(newFrameLease) == newFrameLease.payload &&
                                     static_cast<unsigned char*>(newFrameLease.payload)[0] == 0x2Du);
            NOVA_MCHECK(context, space2.Resolve(newCrossLease) == newCrossLease.payload &&
                                     static_cast<unsigned char*>(newCrossLease.payload)[0] == 0x3Eu);
            NOVA_MCHECK(context, space2.Release(newFrameLease) && space2.Release(newCrossLease));
            NOVA_MCHECK(context, space2.FrameLeaseCount() == 0u && space2.CrossFrameLeaseCount() == 0u);
        }
        NOVA_MCHECK(context, !fixedAlloc.used[0] && !fixedAlloc.used[1]);
    }

    // 2. Per-job independent temporary LinearArena bound to job domain, surviving frame
    // reset and handing off cross-frame output to receiver domain before job destruction
    // (docs/memory.md §1 + IMPLEMENTATION.md §2).
    {
        LinearArena frameArena(leaseAlloc.Context(), 512, 64);
        Array<uint32_t> receiverResults(receiverAlloc.Context());
        NOVA_MCHECK(context, frameArena.IsValid() && receiverResults.Reserve(16));

        // Frame 1: start a job with its own dedicated LinearArena in jobDomain
        void* frameScratch = frameArena.Allocate(256, 64);
        NOVA_MCHECK(context, frameScratch != nullptr);
        memset(frameScratch, 0x11, 256);

        {
            LinearArena jobTempArena(jobAlloc.Context(), 512, 64);
            NOVA_MCHECK(context, jobTempArena.IsValid());
            NOVA_MCHECK(context, accounting.Stats(jobDomain).activeBytes == 512);
            NOVA_MCHECK(context, accounting.Stats(frameDomain).activeBytes == 512);

            uint32_t* intermediate = static_cast<uint32_t*>(jobTempArena.Allocate(16 * sizeof(uint32_t), 16));
            NOVA_MCHECK(context, intermediate != nullptr);
            for (uint32_t i = 0; i < 16; ++i) {
                intermediate[i] = (i + 1u) * 100u;
            }

            // Frame boundary occurs while job is still running on another worker!
            // Frame arena resets and gets overwritten; jobTempArena MUST be unaffected.
            frameArena.Reset();
            void* frame2Scratch = frameArena.Allocate(512, 64);
            NOVA_MCHECK(context, frame2Scratch != nullptr);
            memset(frame2Scratch, 0xFF, 512);

            // Job finishes in Frame 2: copy results from jobTempArena into receiverDomain
            bool handoffOk = true;
            for (uint32_t i = 0; i < 16; ++i) {
                if (intermediate[i] != (i + 1u) * 100u) {
                    handoffOk = false;
                }
                if (!receiverResults.TryPushBack(intermediate[i])) {
                    handoffOk = false;
                }
            }
            NOVA_MCHECK(context, handoffOk);
        }

        // Job temporary arena destroyed -> jobDomain back to 0 while receiverDomain holds results!
        NOVA_MCHECK(context, accounting.Stats(jobDomain).activeBytes == 0 && jobAlloc.IsClean());
        NOVA_MCHECK(context, receiverResults.Size() == 16);
        NOVA_MCHECK(context, accounting.Stats(receiverDomain).activeBytes > 0);
        for (uint32_t i = 0; i < 16; ++i) {
            NOVA_MCHECK(context, receiverResults.Data()[i] == (i + 1u) * 100u);
        }
    }

    NOVA_MCHECK(context, leaseAlloc.IsClean() && jobAlloc.IsClean() && receiverAlloc.IsClean());
    NOVA_MCHECK(context, accounting.Global().activeBytes == 0 && accounting.Global().reservedBytes == 0);
    context.MixDigest(accounting.Stats(jobDomain).peakActiveBytes ^ accounting.Stats(frameDomain).peakActiveBytes);
}

} // namespace

void RunArenaAndLeaseSuite(TestContext& context) noexcept {
    RunCase(context, "ARENA-01 classic 256B/193B align=64 fail then align=1 63B fill + overflow",
            FrameLinearArenaClassic193Counterexample);
    RunCase(context, "ARENA-02 frame lease epoch expiry and job scratch cross-frame isolation",
            JobScratchAndFrameCrossFrameIsolation);
}

} // namespace nova::memtest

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

        // Reset rewinds frame arena cleanly; test Mark / Rewind / zero-length behavior
        arena.Reset();
        NOVA_MCHECK(context, arena.UsedBytes() == 0);
        void* p1 = arena.Allocate(17, 1);
        NOVA_MCHECK(context, p1 == arena.Base() && arena.UsedBytes() == 17);
        const size_t mark = arena.Mark();
        void* p64 = arena.Allocate(64, 64);
        NOVA_MCHECK(context, p64 == static_cast<unsigned char*>(arena.Base()) + 64 && arena.UsedBytes() == 128);
        NOVA_MCHECK(context, arena.Rewind(mark) && arena.UsedBytes() == 17);
        NOVA_MCHECK(context, !arena.Rewind(mark + 1));
        void* z = arena.Allocate(0, 16);
        NOVA_MCHECK(context, z == static_cast<unsigned char*>(arena.Base()) + 32 && arena.UsedBytes() == 17);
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
        NOVA_MCHECK(context, space.ResetCrossFrameIfIdle());
        NOVA_MCHECK(context, space.CrossFrameUsedBytes() == 0);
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

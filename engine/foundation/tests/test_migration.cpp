#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "test_harness.hpp"
#include "../accounting/memory_accounting.hpp"
#include "../foundation.hpp"
#include "../memory/allocator.hpp"
#include "../sequence/array.hpp"
#include "../sequence/queue.hpp"
#include "../sequence/span.hpp"
#include "../text/string_name.hpp"

namespace nova::test {

namespace {

// Independent reference implementation of the upstream nearest-power-of-two
// algorithm (probes/foundation bounded_queue.h RoundCapacity).
bool ReferenceRoundCapacity(uint32_t count, uint32_t& result) noexcept {
    if (count > (UINT32_C(1) << 31)) {
        return false;
    }
    if (count == 0) {
        result = 0;
        return true;
    }
    uint32_t value = 1;
    while (value < count) {
        value <<= 1;
    }
    result = value;
    return true;
}

template <uint32_t Capacity>
uint32_t RunQueueReferenceDifferential(TestContext& context) {
    Queue<int, Capacity> queue;
    int model[Capacity];
    uint32_t head = 0;
    uint32_t count = 0;
    uint32_t digest = 2166136261u;
    bool ok = queue.Capacity() == Capacity;
    uint32_t expectedPhysical = 1;
    while (expectedPhysical < Capacity) {
        expectedPhysical <<= 1;
    }
    if (queue.PhysicalSlots() != expectedPhysical) {
        ok = false;
    }
    for (uint32_t round = 0; round < 1024; ++round) {
        const int batch[2] = {static_cast<int>(round * 2 + 1), static_cast<int>(round * 2 + 2)};
        const bool modelAccept = count + 2 <= Capacity;
        const bool queueAccept = queue.TryWrite(batch, 2);
        if (modelAccept != queueAccept) {
            ok = false;
        }
        if (modelAccept) {
            model[(head + count) % Capacity] = batch[0];
            model[(head + count + 1) % Capacity] = batch[1];
            count += 2;
        }
        const uint32_t reads = (round % 3 == 2) ? 2u : 1u;
        for (uint32_t r = 0; r < reads; ++r) {
            int value = -1;
            const bool readOk = queue.TryRead(value);
            if (count > 0) {
                const int expected = model[head];
                head = (head + 1) % Capacity;
                --count;
                if (!readOk || value != expected) {
                    ok = false;
                }
                digest = (digest ^ static_cast<uint32_t>(value)) * 16777619u;
            } else if (readOk) {
                ok = false;
            }
        }
    }
    while (count > 0) {
        int value = 0;
        const int expected = model[head];
        head = (head + 1) % Capacity;
        --count;
        if (!queue.TryRead(value) || value != expected) {
            ok = false;
        }
        digest = (digest ^ static_cast<uint32_t>(value)) * 16777619u;
    }
    if (!queue.IsEmpty()) {
        ok = false;
    }
    NOVA_CHECK(context, ok);
    return digest;
}

void MigrationCapacityRoundingDifferential(TestContext& context) {
    bool allMatch = true;
    for (uint32_t count = 0; count <= 4096; ++count) {
        uint32_t actual = 777;
        const bool actualOk = NextPowerOf2(count, actual);
        uint32_t expected = 555;
        const bool expectedOk = ReferenceRoundCapacity(count, expected);
        if (actualOk != expectedOk || (actualOk && actual != expected)) {
            allMatch = false;
        }
        if (!actualOk && actual != 777) {
            allMatch = false;
        }
    }
    NOVA_CHECK(context, allMatch);
    struct BoundaryCase {
        uint32_t input;
        bool ok;
        uint32_t output;
    };
    const BoundaryCase boundaries[] = {
        {0, true, 0},
        {1, true, 1},
        {5, true, 8},
        {UINT32_C(0x80000000), true, UINT32_C(0x80000000)},
        {UINT32_C(0x80000001), false, 0},
        {UINT32_MAX, false, 0},
    };
    for (size_t i = 0; i < sizeof(boundaries) / sizeof(boundaries[0]); ++i) {
        uint32_t output = 999;
        const bool ok = NextPowerOf2(boundaries[i].input, output);
        NOVA_CHECK(context, ok == boundaries[i].ok);
        if (ok) {
            NOVA_CHECK(context, output == boundaries[i].output);
        } else {
            NOVA_CHECK(context, output == 999);
        }
    }
    uint32_t rounded = 0;
    NOVA_CHECK(context, NextPowerOf2(UINT32_C(0x80000000), rounded));
    NOVA_CHECK(context, rounded == UINT32_C(0x80000000));
    size_t bytes = 1234;
    const bool bytesOk = CheckByteSize(static_cast<size_t>(1) << 31, 4, bytes);
    if (sizeof(size_t) == 4) {
        NOVA_CHECK(context, !bytesOk);
        NOVA_CHECK(context, bytes == 1234);
    } else {
        NOVA_CHECK(context, bytesOk);
        NOVA_CHECK(context, bytes == (static_cast<size_t>(1) << 33));
    }
    size_t alignedBytes = 1234;
    const bool alignedOk = CheckAlignedByteSize(static_cast<size_t>(1) << 31, 4, 16, alignedBytes);
    if (sizeof(size_t) == 4) {
        NOVA_CHECK(context, !alignedOk && alignedBytes == 1234);
    } else {
        NOVA_CHECK(context, alignedOk && alignedBytes == (static_cast<size_t>(1) << 33));
    }
    TestAllocator allocator;
    allocator.FailAll();
    NOVA_CHECK(context, allocator.Context().AllocateRaw(static_cast<size_t>(1) << 31, 4) == nullptr);
    NOVA_CHECK(context, allocator.Failures() == 1 && allocator.ActiveBlocks() == 0);
}

void MigrationQueueReferenceDifferential(TestContext& context) {
    Queue<int, 5> queue;
    NOVA_CHECK(context, queue.PhysicalSlots() == 8 && queue.Capacity() == 5);
    const int four[4] = {1, 2, 3, 4};
    NOVA_CHECK(context, queue.TryWrite(four, 4));
    const int two[2] = {5, 6};
    NOVA_CHECK(context, !queue.TryWrite(two, 2));
    int value = 0;
    const int expected[4] = {1, 2, 3, 4};
    for (int i = 0; i < 4; ++i) {
        NOVA_CHECK(context, queue.TryRead(value) && value == expected[i]);
    }
    NOVA_CHECK(context, queue.IsEmpty());
    NOVA_CHECK(context, !queue.TryRead(value));
    NOVA_CHECK(context, queue.TryWrite(two, 2));
    NOVA_CHECK(context, queue.TryRead(value) && value == 5);
    NOVA_CHECK(context, queue.TryRead(value) && value == 6);
    NOVA_CHECK(context, !queue.TryRead(value));

    const uint32_t digest1 = RunQueueReferenceDifferential<1>(context);
    const uint32_t digest5 = RunQueueReferenceDifferential<5>(context);
    const uint32_t digest8 = RunQueueReferenceDifferential<8>(context);
    NOVA_CHECK(context, digest1 == 2166136261u);
    NOVA_CHECK(context, digest5 != digest8);
}

void MigrationNoGlobalCouplingAndDeclaredDiffs(TestContext& context) {
    NOVA_CHECK(context, FoundationVersionTag() != nullptr);
    NOVA_CHECK(context, FoundationVersionTag() != nullptr &&
                           strcmp(FoundationVersionTag(), "nova-foundation-0.1") == 0);
    Span<int> emptySpan;
    Span<int> slice;
    NOVA_CHECK(context, !emptySpan.TrySubspan(1, 0, slice));
    NOVA_CHECK(context, emptySpan.Subspan(0, 0).Data() == nullptr && emptySpan.Subspan(0, 0).IsEmpty());

    TestAllocator allocatorA;
    TestAllocator allocatorB;
    void* blockA = allocatorA.Context().AllocateRaw(32, 8);
    NOVA_CHECK(context, blockA != nullptr && allocatorA.ActiveBlocks() == 1 && allocatorB.ActiveBlocks() == 0);
    NOVA_CHECK(context, !allocatorB.Context().DeallocateRaw(blockA, 32, 8));
    NOVA_CHECK(context, allocatorA.ActiveBlocks() == 1 && allocatorB.ActiveBlocks() == 0);
    NOVA_CHECK(context, allocatorA.Context().DeallocateRaw(blockA, 32, 8));
    NOVA_CHECK(context, allocatorA.ActiveBlocks() == 0);

    StringName nameA;
    StringName nameB;
    {
        StringInternTable tableA(allocatorA.Context());
        StringInternTable tableB(allocatorB.Context());
        NOVA_CHECK(context, tableA.TryIntern(StringView("shared"), nameA));
        NOVA_CHECK(context, tableB.TryIntern(StringView("shared"), nameB));
        NOVA_CHECK(context, nameA.Index() == nameB.Index());
        NOVA_CHECK(context, nameA != nameB);
        tableA.Clear();
        NOVA_CHECK(context, tableA.Count() == 0);
        NOVA_CHECK(context, !tableA.Find(StringView("shared")).IsValid());
        NOVA_CHECK(context, tableB.Count() == 1);
        NOVA_CHECK(context, tableB.Find(StringView("shared")) == nameB);
        NOVA_CHECK(context, nameB.View() == StringView("shared"));
    }
    NOVA_CHECK(context, allocatorA.ActiveBlocks() == 0 && allocatorB.ActiveBlocks() == 0);

    Pcg32 streamA(99, 1);
    Pcg32 streamB(99, 1);
    for (int i = 0; i < 4; ++i) {
        NOVA_CHECK(context, streamA.NextU32() == streamB.NextU32());
    }
    MemoryAccounting accountingA;
    MemoryAccounting accountingB;
    const MemoryDomainId domainA = accountingA.CreateDomain("A");
    const MemoryDomainId domainB = accountingB.CreateDomain("B");
    NOVA_CHECK(context, accountingA.OnAllocate(domainA, 100, 100));
    NOVA_CHECK(context, accountingA.Global().activeBytes == 100 && accountingB.Global().activeBytes == 0);
    NOVA_CHECK(context, accountingB.OnAllocate(domainB, 50, 50));
    NOVA_CHECK(context, accountingA.Global().activeBytes == 100 && accountingB.Global().activeBytes == 50);

    {
        TestAllocator arrayAllocator;
        Array<int> array(arrayAllocator.Context());
        NOVA_CHECK(context, array.Reserve(3));
        NOVA_CHECK(context, array.TryPushBack(10) && array.TryPushBack(20) && array.TryPushBack(30));
        SwapRemoveResult removed;
        NOVA_CHECK(context, array.TrySwapRemove(0, removed));
        NOVA_CHECK(context, removed.moved && removed.movedFrom == 2 && removed.movedTo == 0);
        NOVA_CHECK(context, array.Size() == 2 && array.Data()[0] == 30 && array.Data()[1] == 20);
        NOVA_CHECK(context, array.TrySwapRemove(1, removed) && !removed.moved);
    }
    Queue<int, 5> queue;
    const int four[4] = {1, 2, 3, 4};
    NOVA_CHECK(context, queue.TryWrite(four, 4));
    const int two[2] = {5, 6};
    NOVA_CHECK(context, !queue.TryWrite(two, 2));
    int value = 0;
    for (int i = 0; i < 4; ++i) {
        NOVA_CHECK(context, queue.TryRead(value) && value == four[i]);
    }
    NOVA_CHECK(context, queue.TryWrite(two, 2));
    NOVA_CHECK(context, queue.TryRead(value) && value == 5);
    NOVA_CHECK(context, queue.TryRead(value) && value == 6);
    NOVA_CHECK(context, !queue.TryRead(value));
}

} // namespace

void RunMigrationTests(TestContext& context) {
    RunCase(context, "MIG-01/04 capacity rounding differential and overflow separation",
            MigrationCapacityRoundingDifferential);
    RunCase(context, "MIG-04 ring buffer differential reference model", MigrationQueueReferenceDifferential);
    RunCase(context, "MIG-02/04 no global coupling and declared differences", MigrationNoGlobalCouplingAndDeclaredDiffs);
}

} // namespace nova::test

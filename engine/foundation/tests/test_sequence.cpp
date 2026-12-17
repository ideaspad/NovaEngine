#include <stddef.h>
#include <stdint.h>
#include <utility>

#include "test_harness.hpp"
#include "../sequence/array.hpp"
#include "../sequence/callback.hpp"
#include "../sequence/error.hpp"
#include "../sequence/fixed_array.hpp"
#include "../sequence/optional.hpp"
#include "../sequence/queue.hpp"
#include "../sequence/small_vector.hpp"
#include "../sequence/snapshot.hpp"
#include "../sequence/span.hpp"

namespace nova::test {

struct MoveConstructOnly {
    int value;
    AllocatorContext allocator{};
    uint64_t* buffer = nullptr;
    inline static int live = 0;
    inline static int destroyed = 0;
    inline static int failValue = -1;

    explicit MoveConstructOnly(int initial, AllocatorContext alloc = {}) noexcept : value(initial), allocator(alloc) {
        ++live;
        if (allocator.IsValid()) {
            void* mem = allocator.AllocateRaw(sizeof(uint64_t), alignof(uint64_t));
            if (mem != nullptr) {
                buffer = static_cast<uint64_t*>(mem);
                *buffer = static_cast<uint64_t>(initial) * UINT64_C(0x10001);
            }
        }
    }
    MoveConstructOnly(const MoveConstructOnly&) = delete;
    MoveConstructOnly& operator=(const MoveConstructOnly&) = delete;
    MoveConstructOnly& operator=(MoveConstructOnly&&) = delete;
    MoveConstructOnly(MoveConstructOnly&& other) noexcept
        : value(other.value), allocator(other.allocator), buffer(other.buffer) {
        other.value = -1;
        other.buffer = nullptr;
        ++live;
    }
    ~MoveConstructOnly() {
        if (buffer != nullptr && allocator.IsValid()) {
            (void)allocator.DeallocateRaw(buffer, sizeof(uint64_t), alignof(uint64_t));
            buffer = nullptr;
        }
        --live;
        ++destroyed;
    }
};

static_assert(!std::is_copy_constructible_v<MoveConstructOnly>);
static_assert(!std::is_nothrow_move_assignable_v<MoveConstructOnly>);
static_assert(std::is_nothrow_move_constructible_v<MoveConstructOnly>);

static_assert(!detail::CanRepresentQueueCapacity(0, sizeof(int)));
static_assert(detail::CanRepresentQueueCapacity(1, sizeof(int)));
static_assert(detail::CanRepresentQueueCapacity(5, sizeof(int)));
static_assert(!detail::CanRepresentQueueCapacity(UINT32_C(0x80000001), sizeof(uint8_t)));
static_assert(!detail::CanRepresentQueueCapacity(UINT32_MAX, sizeof(uint8_t)));
static_assert(sizeof(size_t) == 4 ? !detail::CanRepresentQueueCapacity(UINT32_C(0x80000000), sizeof(uint32_t))
                                  : detail::CanRepresentQueueCapacity(UINT32_C(0x80000000), sizeof(uint32_t)));

} // namespace nova::test

namespace nova {

template <>
struct ArrayRelocator<test::MoveConstructOnly> {
    using Element = test::MoveConstructOnly;

    static bool MoveConstruct(Element* destination, Element& source) noexcept {
        if (source.value == Element::failValue) {
            return false;
        }
        ::new (static_cast<void*>(destination)) Element(std::move(source));
        return true;
    }
    static void Destroy(Element* object) noexcept { object->~Element(); }
};

} // namespace nova

namespace nova::test {

namespace {

void RollbackWithoutMoveAssignment(TestContext& context) {
    TestAllocator containerAlloc;
    TestAllocator payloadAlloc;
    auto check = [&](auto& values, size_t initialCap) {
        MoveConstructOnly::live = 0;
        MoveConstructOnly::destroyed = 0;
        MoveConstructOnly::failValue = -1;
        NOVA_CHECK(context, values.Reserve(initialCap));
        const uint64_t containerAttemptsAfterReserve = containerAlloc.Attempts();
        for (int i = 0; i < 5; ++i) {
            NOVA_CHECK(context, values.TryEmplaceBack((i + 1) * 10, payloadAlloc.Context()));
        }
        // In-capacity appends must perform zero container heap allocations.
        NOVA_CHECK(context, containerAlloc.Attempts() == containerAttemptsAfterReserve);
        NOVA_CHECK(context, !values.TryEmplaceBack(60, payloadAlloc.Context()));
        NOVA_CHECK(context, containerAlloc.Attempts() == containerAttemptsAfterReserve);

        const auto* data = values.Data();
        const auto generation = values.StorageGeneration();
        const auto capacity = values.Capacity();
        const auto containerBlocks = containerAlloc.ActiveBlocks();
        const auto payloadBlocks = payloadAlloc.ActiveBlocks();
        uint64_t* origBufs[5] = {};
        for (int i = 0; i < 5; ++i) {
            origBufs[i] = data[i].buffer;
            NOVA_CHECK(context, origBufs[i] != nullptr);
        }

        // Inject failures on first (k=1 / 10), middle (k=3 / 30), and last (k=5 / 50).
        const int failValues[3] = {10, 30, 50};
        const int expectedRolledBack[3] = {0, 2, 4};
        for (int idx = 0; idx < 3; ++idx) {
            const int destroyedBefore = MoveConstructOnly::destroyed;
            MoveConstructOnly::failValue = failValues[idx];
            NOVA_CHECK(context, !values.Reserve(10));
            NOVA_CHECK(context, values.Data() == data && values.StorageGeneration() == generation);
            NOVA_CHECK(context, values.Size() == 5 && values.Capacity() == capacity);
            NOVA_CHECK(context, MoveConstructOnly::live == 5);
            // Each rolled-back element destroys the moved-from source shell plus the moved-from candidate shell.
            NOVA_CHECK(context, MoveConstructOnly::destroyed - destroyedBefore == expectedRolledBack[idx] * 2);
            NOVA_CHECK(context, containerAlloc.ActiveBlocks() == containerBlocks);
            NOVA_CHECK(context, payloadAlloc.ActiveBlocks() == payloadBlocks);
            NOVA_CHECK(context, values.GetAllocator().instanceId == containerAlloc.InstanceId());
            for (int i = 0; i < 5; ++i) {
                NOVA_CHECK(context, data[i].value == (i + 1) * 10);
                NOVA_CHECK(context, data[i].buffer == origBufs[i]);
                NOVA_CHECK(context, *data[i].buffer == static_cast<uint64_t>((i + 1) * 10) * UINT64_C(0x10001));
            }
        }

        // Retry after recovery succeeds and preserves every resource pointer with single-free on teardown.
        MoveConstructOnly::failValue = -1;
        NOVA_CHECK(context, values.Reserve(10));
        NOVA_CHECK(context, values.Data() != data && values.Capacity() == 10 && values.Size() == 5);
        NOVA_CHECK(context, values.StorageGeneration() == generation + 1 && MoveConstructOnly::live == 5);
        for (int i = 0; i < 5; ++i) {
            NOVA_CHECK(context, values.Data()[i].value == (i + 1) * 10 && values.Data()[i].buffer == origBufs[i]);
        }
    };
    {
        Array<MoveConstructOnly> array(containerAlloc.Context());
        check(array, 5);
    }
    NOVA_CHECK(context, MoveConstructOnly::live == 0 && containerAlloc.ActiveBlocks() == 0 &&
                           payloadAlloc.ActiveBlocks() == 0 &&
                           payloadAlloc.Deallocations() == payloadAlloc.Attempts() - payloadAlloc.Failures());
    {
        SmallVector<MoveConstructOnly, 5> small(containerAlloc.Context());
        check(small, 5);
    }
    NOVA_CHECK(context, MoveConstructOnly::live == 0 && containerAlloc.ActiveBlocks() == 0 &&
                           payloadAlloc.ActiveBlocks() == 0 &&
                           payloadAlloc.Deallocations() == payloadAlloc.Attempts() - payloadAlloc.Failures());
}

struct CallbackState {
    int calls = 0;
    int destroyed = 0;
    int accumulated = 0;
};

int AddCallback(void* context, int a, int b) {
    CallbackState* state = static_cast<CallbackState*>(context);
    ++state->calls;
    return a + b;
}

void IncrementCallback(void* context, int amount) {
    CallbackState* state = static_cast<CallbackState*>(context);
    ++state->calls;
    state->accumulated += amount;
}

void DestroyCallbackState(void* context) noexcept {
    CallbackState* state = static_cast<CallbackState*>(context);
    ++state->destroyed;
}

void ResultErrorOptional(TestContext& context) {
    Result<int> ok = Result<int>::Success(5);
    NOVA_CHECK(context, ok.IsOk() && ok.Code() == ErrorCode::Ok);
    NOVA_CHECK(context, ok.TryValue() != nullptr && *ok.TryValue() == 5 && ok.GetError().IsOk());
    Result<int> error = Result<int>::Failure(Error{ErrorCode::NotFound, "Test.Source", "missing", 3});
    NOVA_CHECK(context, error.IsErr() && error.Code() == ErrorCode::NotFound);
    NOVA_CHECK(context, error.TryValue() == nullptr && !error.GetError().IsOk());
    NOVA_CHECK(context, error.GetError().position == 3);
    NOVA_CHECK(context, error.GetError().sourceTag == StringView("Test.Source"));
    NOVA_CHECK(context, error.GetError().message == StringView("missing"));
    Result<int> copy = ok;
    NOVA_CHECK(context, copy.IsOk() && copy.Value() == 5);
    Result<int> moved = std::move(ok);
    NOVA_CHECK(context, moved.IsOk() && moved.Value() == 5);
    Result<void> voidOk;
    NOVA_CHECK(context, voidOk.IsOk() && voidOk.Code() == ErrorCode::Ok);
    Result<void> voidError = Result<void>::Failure(Error{ErrorCode::OutOfCapacity, "T", "full", 0});
    NOVA_CHECK(context, voidError.IsErr() && voidError.Code() == ErrorCode::OutOfCapacity);
    Result<void> voidSuccess = Result<void>::Success();
    NOVA_CHECK(context, voidSuccess.IsOk());

    Counted::ResetLive();
    {
        Result<Counted> value = Result<Counted>::Success(Counted(11));
        NOVA_CHECK(context, value.IsOk() && value.Value().value == 11 && Counted::live == 1);
        Result<Counted> second = value;
        NOVA_CHECK(context, second.IsOk() && second.Value().value == 11 && Counted::live == 2);
        Result<Counted> third = std::move(second);
        NOVA_CHECK(context, third.IsOk() && third.Value().value == 11 && Counted::live == 2);
        third = Result<Counted>::Failure(Error{ErrorCode::InvalidState, "T", "bad", 0});
        NOVA_CHECK(context, third.IsErr() && Counted::live == 1);
        value = Result<Counted>::Failure(Error{ErrorCode::InvalidArgument, "T", "", 0});
        NOVA_CHECK(context, value.IsErr() && Counted::live == 0);
    }
    NOVA_CHECK(context, Counted::live == 0);

    Optional<int> empty;
    NOVA_CHECK(context, !empty.HasValue() && !static_cast<bool>(empty) && empty.TryGet() == nullptr);
    Optional<int> zero(0);
    NOVA_CHECK(context, zero.HasValue() && zero.Value() == 0 && *zero == 0);
    Optional<int> copiedZero = zero;
    NOVA_CHECK(context, copiedZero.HasValue() && copiedZero.Value() == 0);
    Optional<int> movedZero = std::move(copiedZero);
    NOVA_CHECK(context, movedZero.HasValue() && movedZero.Value() == 0);
    movedZero.Reset();
    NOVA_CHECK(context, !movedZero.HasValue());
    movedZero.Emplace(42);
    NOVA_CHECK(context, movedZero.HasValue() && movedZero.Value() == 42);

    Counted::ResetLive();
    {
        Optional<Counted> member;
        NOVA_CHECK(context, Counted::live == 0);
        member.Emplace(5);
        NOVA_CHECK(context, Counted::live == 1 && member.Value().value == 5);
        member.Emplace(6);
        NOVA_CHECK(context, Counted::live == 1 && member.Value().value == 6);
        Optional<Counted> copyMember = member;
        NOVA_CHECK(context, Counted::live == 2 && copyMember.Value().value == 6);
        copyMember.Reset();
        NOVA_CHECK(context, Counted::live == 1);
    }
    NOVA_CHECK(context, Counted::live == 0);
}

void ChoiceTaggedUnion(TestContext& context) {
    Choice<int, Counted, float> empty;
    NOVA_CHECK(context, !empty.HasValue() && empty.Index() == Choice<int, Counted, float>::kEmptyIndex);
    auto intChoice = Choice<int, Counted, float>::Make<0>(42);
    NOVA_CHECK(context, intChoice.HasValue() && intChoice.Index() == 0);
    int* intValue = intChoice.TryGet<0>();
    NOVA_CHECK(context, intValue != nullptr && *intValue == 42);
    NOVA_CHECK(context, intChoice.TryGet<1>() == nullptr && intChoice.TryGet<2>() == nullptr);

    Counted::ResetLive();
    {
        auto countedChoice = Choice<int, Counted, float>::Make<1>(Counted(7));
        NOVA_CHECK(context, Counted::live == 1 && countedChoice.Index() == 1);
        NOVA_CHECK(context, countedChoice.TryGet<1>() != nullptr && countedChoice.TryGet<1>()->value == 7);
        auto copyChoice = countedChoice;
        NOVA_CHECK(context, Counted::live == 2);
        NOVA_CHECK(context, copyChoice.TryGet<1>() != nullptr && copyChoice.TryGet<1>()->value == 7);
        auto movedChoice = std::move(copyChoice);
        NOVA_CHECK(context, Counted::live == 2 && !copyChoice.HasValue());
        NOVA_CHECK(context, movedChoice.TryGet<1>() != nullptr && movedChoice.TryGet<1>()->value == 7);
        countedChoice.Emplace<2>(2.5f);
        NOVA_CHECK(context, Counted::live == 1 && countedChoice.Index() == 2);
        NOVA_CHECK(context, countedChoice.TryGet<2>() != nullptr && *countedChoice.TryGet<2>() == 2.5f);
        movedChoice.Reset();
        NOVA_CHECK(context, Counted::live == 0);
        countedChoice.Reset();
        NOVA_CHECK(context, !countedChoice.HasValue());
    }
    NOVA_CHECK(context, Counted::live == 0);
}

void CallbackInvocationAndRelease(TestContext& context) {
    CallbackState state;
    {
        Callback<int(int, int)> callback(&AddCallback, &state, &DestroyCallbackState);
        NOVA_CHECK(context, callback.IsValid() && static_cast<bool>(callback));
        NOVA_CHECK(context, callback.Invoke(2, 3) == 5);
        NOVA_CHECK(context, state.calls == 1 && state.destroyed == 0);
        Callback<int(int, int)> moved(std::move(callback));
        NOVA_CHECK(context, !callback.IsValid() && moved.IsValid());
        NOVA_CHECK(context, moved.Invoke(10, 20) == 30 && state.calls == 2);
        moved.Reset();
        NOVA_CHECK(context, !moved.IsValid() && state.destroyed == 1);
        moved.Reset();
        NOVA_CHECK(context, state.destroyed == 1);
        Callback<void(int)> voidCallback(&IncrementCallback, &state, &DestroyCallbackState);
        voidCallback.Invoke(4);
        voidCallback.Invoke(6);
        NOVA_CHECK(context, state.accumulated == 10 && state.calls == 4);
        Callback<void(int)> other(&IncrementCallback, &state, &DestroyCallbackState);
        voidCallback = std::move(other);
        NOVA_CHECK(context, state.destroyed == 2 && voidCallback.IsValid() && !other.IsValid());
    }
    NOVA_CHECK(context, state.destroyed == 3);
    Callback<void()> invalid;
    NOVA_CHECK(context, !invalid.IsValid());
}

void SpanAndFixedArraySlicing(TestContext& context) {
    Span<int> empty;
    NOVA_CHECK(context, empty.Data() == nullptr && empty.Size() == 0 && empty.IsEmpty());
    Span<int> sliced;
    NOVA_CHECK(context, empty.TrySubspan(0, 0, sliced) && sliced.Data() == nullptr && sliced.Size() == 0);
    NOVA_CHECK(context, !empty.TrySubspan(1, 0, sliced));
    NOVA_CHECK(context, empty.Subspan(0, 0).IsEmpty());
    NOVA_CHECK(context, empty.First(1).IsEmpty() && empty.Last(1).IsEmpty());

    FixedArray<int, 4> fixed = {1, 2, 3, 4};
    NOVA_CHECK(context, fixed.Size() == 4 && fixed[0] == 1 && fixed[3] == 4);
    NOVA_CHECK(context, fixed.TryGet(3) != nullptr && *fixed.TryGet(3) == 4 && fixed.TryGet(4) == nullptr);
    Span<int> span = fixed.AsSpan();
    NOVA_CHECK(context, span.Size() == 4 && span.Data() == fixed.Data());
    NOVA_CHECK(context, span.First(2).Size() == 2 && span.First(2)[1] == 2);
    NOVA_CHECK(context, span.Last(2).Size() == 2 && span.Last(2)[0] == 3);
    NOVA_CHECK(context, span.Subspan(1, 2).Size() == 2 && span.Subspan(1, 2)[0] == 2);
    NOVA_CHECK(context, span.TrySubspan(4, 0, sliced) && sliced.Size() == 0);
    NOVA_CHECK(context, !span.TrySubspan(5, 0, sliced));
    NOVA_CHECK(context, span.Subspan(3, 2).IsEmpty());
    NOVA_CHECK(context, !span.TrySubspan(2, 3, sliced));
    NOVA_CHECK(context, span.TryAccess(3) != nullptr && span.TryAccess(4) == nullptr);
    Span<const int> constSpan = span;
    NOVA_CHECK(context, constSpan.Size() == 4 && constSpan[0] == 1);
    FixedArray<int, 0> emptyFixed;
    NOVA_CHECK(context, emptyFixed.Size() == 0 && emptyFixed.Data() == nullptr &&
                           emptyFixed.TryGet(0) == nullptr && emptyFixed.AsSpan().IsEmpty());
    FixedArray<int, 2> partial = {9};
    NOVA_CHECK(context, partial[0] == 9 && partial[1] == 0);
    fixed.Fill(7);
    NOVA_CHECK(context, fixed[0] == 7 && fixed[3] == 7);
}

void ArrayReserveAppendFailurePreserves(TestContext& context) {
    TestAllocator allocator;
    {
        Array<int> array(allocator.Context());
        NOVA_CHECK(context, array.Size() == 0 && array.Capacity() == 0 && array.IsEmpty());
        NOVA_CHECK(context, array.Reserve(0));
        NOVA_CHECK(context, !array.TryPushBack(1));
        NOVA_CHECK(context, array.Reserve(4));
        NOVA_CHECK(context, array.Capacity() == 4 && array.StorageGeneration() == 1);
        int* pointer = array.Data();
        for (int i = 0; i < 4; ++i) {
            NOVA_CHECK(context, array.TryPushBack(10 * (i + 1)));
        }
        NOVA_CHECK(context, array.Size() == 4 && array.Data() == pointer && array.StorageGeneration() == 1);
        NOVA_CHECK(context, !array.TryPushBack(50) && array.Size() == 4);
        NOVA_CHECK(context, array.Reserve(2) && array.Capacity() == 4 && array.Data() == pointer &&
                               array.StorageGeneration() == 1);
        allocator.FailNext();
        NOVA_CHECK(context, !array.Reserve(8));
        NOVA_CHECK(context, array.Data() == pointer && array.Capacity() == 4 && array.Size() == 4);
        NOVA_CHECK(context, array.StorageGeneration() == 1);
        NOVA_CHECK(context, array.Data()[0] == 10 && array.Data()[1] == 20 &&
                               array.Data()[2] == 30 && array.Data()[3] == 40);
        allocator.AllowAll();
        NOVA_CHECK(context, array.Reserve(8));
        NOVA_CHECK(context, array.Data() != pointer && array.Capacity() == 8 && array.Size() == 4);
        NOVA_CHECK(context, array.StorageGeneration() == 2);
        NOVA_CHECK(context, array.Data()[0] == 10 && array.Data()[1] == 20 &&
                               array.Data()[2] == 30 && array.Data()[3] == 40);
        NOVA_CHECK(context, array.TryPushBack(50) && array.Size() == 5);
        array.PopBack();
        NOVA_CHECK(context, array.Size() == 4 && array.Data()[3] == 40);
        Span<int> view = array.AsSpan();
        NOVA_CHECK(context, view.Size() == 4 && view[0] == 10);
        array.Clear();
        NOVA_CHECK(context, array.Size() == 0 && array.Capacity() == 8);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);

    Counted::ResetLive();
    {
        TestAllocator countedAllocator;
        {
            Array<Counted> counted(countedAllocator.Context());
            NOVA_CHECK(context, counted.Reserve(4));
            NOVA_CHECK(context, counted.TryEmplaceBack(1) && counted.TryEmplaceBack(2) &&
                                   counted.TryEmplaceBack(3));
            NOVA_CHECK(context, counted.Size() == 3 && Counted::live == 3);
            SwapRemoveResult removed;
            NOVA_CHECK(context, counted.TrySwapRemove(0, removed));
            NOVA_CHECK(context, removed.removedIndex == 0 && removed.movedFrom == 2 &&
                                   removed.movedTo == 0 && removed.moved);
            NOVA_CHECK(context, counted.Size() == 2 && counted.Data()[0].value == 3 &&
                                   counted.Data()[1].value == 2 && Counted::live == 2);
            NOVA_CHECK(context, counted.TrySwapRemove(1, removed));
            NOVA_CHECK(context, removed.removedIndex == 1 && !removed.moved);
            NOVA_CHECK(context, removed.movedFrom == Array<Counted>::kInvalidIndex &&
                                   removed.movedTo == Array<Counted>::kInvalidIndex);
            NOVA_CHECK(context, counted.Size() == 1 && Counted::live == 1);
            SwapRemoveResult outOfRange;
            NOVA_CHECK(context, !counted.TrySwapRemove(5, outOfRange));
            counted.Clear();
            NOVA_CHECK(context, Counted::live == 0);
        }
        NOVA_CHECK(context, countedAllocator.ActiveBlocks() == 0);
    }
    NOVA_CHECK(context, Counted::live == 0);
}

void ArrayFallibleRelocationReverseRollback(TestContext& context) {
    FragileElement::ResetAll();
    TestAllocator allocator;
    {
        Array<FragileElement> array(allocator.Context());
        NOVA_CHECK(context, array.Reserve(4));
        NOVA_CHECK(context, array.TryEmplaceBack(10) && array.TryEmplaceBack(20) &&
                               array.TryEmplaceBack(30));
        NOVA_CHECK(context, array.Size() == 3 && FragileElement::live == 3);
        FragileElement* oldPointer = array.Data();
        FragileElement::relocateCalls = 0;
        FragileElement::failAtCall = 3;
        FragileElement::destroyLogCount = 0;
        NOVA_CHECK(context, !array.Reserve(8));
        NOVA_CHECK(context, array.Data() == oldPointer && array.Capacity() == 4 && array.Size() == 3);
        NOVA_CHECK(context, array.StorageGeneration() == 1);
        NOVA_CHECK(context, array.Data()[0].value == 10 && array.Data()[1].value == 20 &&
                               array.Data()[2].value == 30);
        NOVA_CHECK(context, FragileElement::live == 3);
        NOVA_CHECK(context, FragileElement::destroyLogCount == 2);
        NOVA_CHECK(context, FragileElement::destroyLog[0] == 20 && FragileElement::destroyLog[1] == 10);
        NOVA_CHECK(context, FragileElement::relocateCalls == 3);
        NOVA_CHECK(context, allocator.ActiveBlocks() == 1);

        FragileElement::relocateCalls = 0;
        FragileElement::failAtCall = 1;
        FragileElement::destroyLogCount = 0;
        NOVA_CHECK(context, !array.Reserve(8));
        NOVA_CHECK(context, FragileElement::destroyLogCount == 0 && array.Size() == 3 &&
                               FragileElement::live == 3 && array.Data() == oldPointer);

        FragileElement::relocateCalls = 0;
        FragileElement::failAtCall = -1;
        FragileElement::destroyLogCount = 0;
        NOVA_CHECK(context, array.Reserve(8));
        NOVA_CHECK(context, array.Capacity() == 8 && array.Size() == 3 && array.StorageGeneration() == 2);
        NOVA_CHECK(context, array.Data() != oldPointer);
        NOVA_CHECK(context, array.Data()[0].value == 10 && array.Data()[1].value == 20 &&
                               array.Data()[2].value == 30);
        NOVA_CHECK(context, FragileElement::live == 3);
        NOVA_CHECK(context, FragileElement::destroyLogCount == 3);
        NOVA_CHECK(context, FragileElement::destroyLog[0] == 30 && FragileElement::destroyLog[2] == 10);
        NOVA_CHECK(context, allocator.ActiveBlocks() == 1);
    }
    NOVA_CHECK(context, FragileElement::live == 0);
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void SmallVectorInlineHeapTransitionAndRollback(TestContext& context) {
    TestAllocator allocator;
    {
        SmallVector<Counted, 4> small(allocator.Context());
        NOVA_CHECK(context, small.IsInline() && small.Capacity() == 4 && small.Size() == 0);
        NOVA_CHECK(context, small.Reserve(2) && small.Capacity() == 4 && small.StorageGeneration() == 0);
        Counted::ResetLive();
        for (int i = 1; i <= 4; ++i) {
            NOVA_CHECK(context, small.TryEmplaceBack(i));
        }
        NOVA_CHECK(context, small.Size() == 4 && Counted::live == 4 && small.IsInline());
        NOVA_CHECK(context, allocator.Attempts() == 0);
        NOVA_CHECK(context, !small.TryEmplaceBack(5) && small.Size() == 4);
        Counted* inlinePointer = small.Data();
        allocator.FailNext();
        NOVA_CHECK(context, !small.Reserve(8));
        NOVA_CHECK(context, small.IsInline() && small.Capacity() == 4 && small.Size() == 4);
        NOVA_CHECK(context, small.Data() == inlinePointer);
        NOVA_CHECK(context, Counted::live == 4 && small.Data()[0].value == 1 && small.Data()[3].value == 4);
        allocator.AllowAll();
        NOVA_CHECK(context, small.Reserve(8));
        NOVA_CHECK(context, !small.IsInline() && small.Capacity() == 8 && small.Size() == 4);
        NOVA_CHECK(context, small.Data() != inlinePointer && small.StorageGeneration() == 1);
        NOVA_CHECK(context, Counted::live == 4);
        NOVA_CHECK(context, small.Data()[0].value == 1 && small.Data()[1].value == 2 &&
                               small.Data()[2].value == 3 && small.Data()[3].value == 4);
        NOVA_CHECK(context, small.TryEmplaceBack(5) && small.Size() == 5);
        small.Clear();
        NOVA_CHECK(context, small.Size() == 0 && Counted::live == 0 && !small.IsInline());
        NOVA_CHECK(context, allocator.ActiveBlocks() == 1);
    }
    NOVA_CHECK(context, Counted::live == 0);
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);

    FragileElement::ResetAll();
    {
        TestAllocator faultAllocator;
        SmallVector<FragileElement, 2> vector(faultAllocator.Context());
        NOVA_CHECK(context, vector.TryEmplaceBack(10) && vector.TryEmplaceBack(20));
        NOVA_CHECK(context, vector.IsInline() && vector.Size() == 2 && FragileElement::live == 2);
        FragileElement* inlinePointer = vector.Data();
        FragileElement::relocateCalls = 0;
        FragileElement::failAtCall = 2;
        FragileElement::destroyLogCount = 0;
        NOVA_CHECK(context, !vector.Reserve(8));
        NOVA_CHECK(context, vector.IsInline() && vector.Size() == 2 && vector.Data() == inlinePointer);
        NOVA_CHECK(context, FragileElement::live == 2);
        NOVA_CHECK(context, FragileElement::destroyLogCount == 1 && FragileElement::destroyLog[0] == 10);
        NOVA_CHECK(context, faultAllocator.ActiveBlocks() == 0);
        FragileElement::relocateCalls = 0;
        FragileElement::failAtCall = -1;
        FragileElement::destroyLogCount = 0;
        NOVA_CHECK(context, vector.Reserve(8));
        NOVA_CHECK(context, !vector.IsInline() && vector.Size() == 2 && FragileElement::live == 2);
        NOVA_CHECK(context, vector.Data()[0].value == 10 && vector.Data()[1].value == 20);
        NOVA_CHECK(context, FragileElement::destroyLogCount == 2);
    }
    NOVA_CHECK(context, FragileElement::live == 0);
}

void QueueLogical5Physical8WrapAndBatch(TestContext& context) {
    Queue<int, 5> queue;
    NOVA_CHECK(context, queue.Capacity() == 5 && queue.PhysicalSlots() == 8);
    NOVA_CHECK(context, queue.IsEmpty() && !queue.IsFull());
    int out = 999;
    NOVA_CHECK(context, !queue.TryRead(out));
    NOVA_CHECK(context, out == 999);
    const int initial[4] = {1, 2, 3, 4};
    NOVA_CHECK(context, queue.TryWrite(initial, 4));
    NOVA_CHECK(context, queue.Size() == 4);
    const int extra[2] = {5, 6};
    NOVA_CHECK(context, !queue.TryWrite(extra, 2));
    NOVA_CHECK(context, queue.Size() == 4);
    NOVA_CHECK(context, queue.TryRead(out) && out == 1);
    NOVA_CHECK(context, queue.TryRead(out) && out == 2);
    NOVA_CHECK(context, queue.Size() == 2);
    NOVA_CHECK(context, queue.TryWrite(extra, 2));
    NOVA_CHECK(context, queue.Size() == 4);
    const int expected[4] = {3, 4, 5, 6};
    for (int i = 0; i < 4; ++i) {
        NOVA_CHECK(context, queue.TryRead(out) && out == expected[i]);
    }
    NOVA_CHECK(context, queue.IsEmpty());
    out = 777;
    NOVA_CHECK(context, !queue.TryRead(out) && out == 777);
    NOVA_CHECK(context, queue.TryWrite(0));
    NOVA_CHECK(context, queue.Size() == 1 && !queue.IsEmpty());
    NOVA_CHECK(context, queue.TryRead(out) && out == 0);

    Queue<int, 8> eight;
    NOVA_CHECK(context, eight.PhysicalSlots() == 8 && eight.Capacity() == 8);
    Queue<int, 1> single;
    NOVA_CHECK(context, single.PhysicalSlots() == 1 && single.Capacity() == 1);
    NOVA_CHECK(context, single.TryWrite(7) && single.IsFull() && !single.TryWrite(8));
    int singleValue = 0;
    NOVA_CHECK(context, single.TryRead(singleValue) && singleValue == 7 && single.IsEmpty());
    NOVA_CHECK(context, queue.TryWrite(static_cast<const int*>(nullptr), 0));
    NOVA_CHECK(context, !queue.TryWrite(static_cast<const int*>(nullptr), 1));

    Queue<int, 5> wrapQueue;
    int reference[5] = {};
    int head = 0;
    int count = 0;
    int nextValue = 1;
    bool modelOk = true;
    for (int step = 0; step < 200; ++step) {
        const int writes = 1 + (step % 3);
        for (int w = 0; w < writes; ++w) {
            const int item = nextValue++;
            if (count < 5) {
                reference[(head + count) % 5] = item;
                ++count;
                if (!wrapQueue.TryWrite(item)) {
                    modelOk = false;
                }
            } else {
                --nextValue;
                if (wrapQueue.TryWrite(item)) {
                    modelOk = false;
                }
            }
        }
        const int reads = 1 + (step % 2);
        for (int r = 0; r < reads; ++r) {
            const bool readOk = wrapQueue.TryRead(out);
            if (count > 0) {
                const int expectedItem = reference[head];
                head = (head + 1) % 5;
                --count;
                if (!readOk || out != expectedItem) {
                    modelOk = false;
                }
            } else if (readOk) {
                modelOk = false;
            }
        }
    }
    while (count > 0) {
        const int expectedItem = reference[head];
        head = (head + 1) % 5;
        --count;
        if (!wrapQueue.TryRead(out) || out != expectedItem) {
            modelOk = false;
        }
    }
    NOVA_CHECK(context, modelOk && wrapQueue.IsEmpty());

    Counted::ResetLive();
    {
        Queue<Counted, 3> countedQueue;
        NOVA_CHECK(context, countedQueue.TryWrite(Counted(1)));
        NOVA_CHECK(context, countedQueue.TryWrite(Counted(2)));
        NOVA_CHECK(context, countedQueue.TryWrite(Counted(3)));
        NOVA_CHECK(context, countedQueue.IsFull() && Counted::live == 3);
        const bool rejected = countedQueue.TryWrite(Counted(4));
        NOVA_CHECK(context, !rejected);
        NOVA_CHECK(context, Counted::live == 3);
        Counted outItem;
        NOVA_CHECK(context, countedQueue.TryRead(outItem) && outItem.value == 1);
        NOVA_CHECK(context, countedQueue.Size() == 2);
        countedQueue.Clear();
        NOVA_CHECK(context, Counted::live == 1);
    }
    NOVA_CHECK(context, Counted::live == 0);
}

void SnapshotWriterReaderSeparation(TestContext& context) {
    TestAllocator allocator;
    {
        Array<int> writer(allocator.Context());
        NOVA_CHECK(context, writer.Reserve(8));
        NOVA_CHECK(context, writer.TryPushBack(1) && writer.TryPushBack(2) && writer.TryPushBack(3));
        SnapshotPublisher<int> publisher(allocator.Context());
        NOVA_CHECK(context, !publisher.HasPublished() && publisher.PublishedGeneration() == 0);
        NOVA_CHECK(context, publisher.TryPublish(writer));
        NOVA_CHECK(context, publisher.HasPublished() && publisher.PublishedGeneration() == 1);
        Snapshot<int> oldReader = publisher.Current();
        NOVA_CHECK(context, oldReader.IsValid() && oldReader.Size() == 3 && oldReader.ReaderCount() == 2);
        NOVA_CHECK(context, oldReader.View()[0] == 1 && oldReader.View()[2] == 3);
        NOVA_CHECK(context, writer.TryPushBack(4) && writer.TryPushBack(5));
        allocator.FailNext();
        NOVA_CHECK(context, !publisher.TryPublish(writer));
        NOVA_CHECK(context, publisher.PublishedGeneration() == 1);
        Snapshot<int> unchanged = publisher.Current();
        NOVA_CHECK(context, unchanged.IsValid() && unchanged.Size() == 3);
        NOVA_CHECK(context, unchanged.View()[0] == 1 && unchanged.View()[2] == 3);
        NOVA_CHECK(context, oldReader.View()[2] == 3 && allocator.ActiveBlocks() == 2);
        allocator.AllowAll();
        NOVA_CHECK(context, publisher.TryPublish(writer));
        NOVA_CHECK(context, publisher.PublishedGeneration() == 2);
        Snapshot<int> newReader = publisher.Current();
        NOVA_CHECK(context, newReader.Size() == 5 && newReader.View()[0] == 1 && newReader.View()[4] == 5);
        NOVA_CHECK(context, oldReader.Size() == 3 && oldReader.View()[0] == 1 && oldReader.View()[2] == 3);
        NOVA_CHECK(context, allocator.ActiveBlocks() == 3);
        writer.Data()[0] = 99;
        NOVA_CHECK(context, newReader.View()[0] == 1);
        oldReader = Snapshot<int>();
        unchanged = Snapshot<int>();
        NOVA_CHECK(context, allocator.ActiveBlocks() == 2);
        NOVA_CHECK(context, newReader.Size() == 5 && newReader.View()[0] == 1);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);

    FragileElement::ResetAll();
    {
        TestAllocator fragileAllocator;
        {
            Array<FragileElement> writer(fragileAllocator.Context());
            NOVA_CHECK(context, writer.Reserve(4));
            NOVA_CHECK(context, writer.TryEmplaceBack(10) && writer.TryEmplaceBack(20));
            SnapshotPublisher<FragileElement> publisher(fragileAllocator.Context());
            NOVA_CHECK(context, publisher.TryPublish(writer));
            Snapshot<FragileElement> oldReader = publisher.Current();
            NOVA_CHECK(context, oldReader.Size() == 2 && oldReader.View()[0].value == 10 &&
                                   oldReader.View()[1].value == 20);
            NOVA_CHECK(context, writer.TryEmplaceBack(30));
            FragileElement::relocateCalls = 0;
            FragileElement::failAtCall = 2;
            FragileElement::destroyLogCount = 0;
            NOVA_CHECK(context, !publisher.TryPublish(writer));
            NOVA_CHECK(context, publisher.PublishedGeneration() == 1);
            NOVA_CHECK(context, FragileElement::destroyLogCount == 1 && FragileElement::destroyLog[0] == 10);
            Snapshot<FragileElement> current = publisher.Current();
            NOVA_CHECK(context, current.Size() == 2 && current.View()[0].value == 10 &&
                                   current.View()[1].value == 20);
            NOVA_CHECK(context, oldReader.Size() == 2 && oldReader.View()[0].value == 10);
            NOVA_CHECK(context, FragileElement::live == 5);
            FragileElement::relocateCalls = 0;
            FragileElement::failAtCall = -1;
            NOVA_CHECK(context, publisher.TryPublish(writer));
            Snapshot<FragileElement> newReader = publisher.Current();
            NOVA_CHECK(context, newReader.Size() == 3 && newReader.View()[0].value == 10 &&
                                   newReader.View()[2].value == 30);
            NOVA_CHECK(context, oldReader.Size() == 2 && oldReader.View()[1].value == 20);
            NOVA_CHECK(context, FragileElement::live == 8);
        }
        NOVA_CHECK(context, FragileElement::live == 0);
        NOVA_CHECK(context, fragileAllocator.ActiveBlocks() == 0);
    }
    NOVA_CHECK(context, FragileElement::live == 0);
}

} // namespace

void RunSequenceTests(TestContext& context) {
    RunCase(context, "SEQ Result/Error/Optional contracts", ResultErrorOptional);
    RunCase(context, "SEQ Choice tagged union lifetime", ChoiceTaggedUnion);
    RunCase(context, "SEQ Callback invocation and release", CallbackInvocationAndRelease);
    RunCase(context, "ARR-01 Span and FixedArray slicing safety", SpanAndFixedArraySlicing);
    RunCase(context, "ARR-02/ARR-05 Array reserve, append, failure preservation and swap-remove",
            ArrayReserveAppendFailurePreserves);
    RunCase(context, "ARR-03 Array reverse rollback on k-th failure", ArrayFallibleRelocationReverseRollback);
    RunCase(context, "ARR-03/04 Rollback without move assignment", RollbackWithoutMoveAssignment);
    RunCase(context, "ARR-04 SmallVector inline/heap transition and rollback", SmallVectorInlineHeapTransitionAndRollback);
    RunCase(context, "ARR-07 Queue logical 5 / physical 8 wrap and batch", QueueLogical5Physical8WrapAndBatch);
    RunCase(context, "ARR-06 Snapshot writer/reader separation", SnapshotWriterReaderSeparation);
}

} // namespace nova::test

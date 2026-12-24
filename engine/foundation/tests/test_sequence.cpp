#include <stddef.h>
#include <stdint.h>
#include <utility>

#include "test_harness.hpp"
#include "../memory/ownership.hpp"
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

// Verify constexpr indexing with Debug runtime asserts still works in constant expressions.
constexpr int ConstexprSpanAndFixedCheck() noexcept {
    FixedArray<int, 3> fixed = {10, 20, 30};
    Span<const int> view = fixed.AsSpan();
    int sum = 0;
    for (int v : view) {
        sum += v;
    }
    return sum + fixed[1] + view[2];
}
static_assert(ConstexprSpanAndFixedCheck() == 110);

// Verify Result<T> uses a union (no side-by-side Error + T bloat) and Array<T> stays compact.
struct BigResultPayload {
    uint64_t words[8];
};
static_assert(sizeof(Result<BigResultPayload>) < sizeof(Error) + sizeof(BigResultPayload),
              "Result<T> must store Error and T in a union");
static_assert(sizeof(Array<int>) <= sizeof(AllocatorContext) + sizeof(void*) + 3 * sizeof(uint32_t) +
                                        alignof(AllocatorContext),
              "Array<T> header must remain compact");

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

    // Optional & Result: self-assignment, moved-from state, overloaded operator&, re-entrant Reset, throwing-move traits.
    {
        struct AddressOfTrap {
            int value = 0;
            int* trapHits = nullptr;
            explicit AddressOfTrap(int v, int* hits) noexcept : value(v), trapHits(hits) {}
            AddressOfTrap* operator&() noexcept {
                if (trapHits != nullptr) {
                    ++(*trapHits);
                }
                return nullptr;
            }
            const AddressOfTrap* operator&() const noexcept {
                if (trapHits != nullptr) {
                    ++(*trapHits);
                }
                return nullptr;
            }
        };
        int trapHits = 0;
        {
            Optional<AddressOfTrap> optA(AddressOfTrap(12, &trapHits));
            NOVA_CHECK(context, optA.HasValue() && optA.Value().value == 12 && optA.TryGet() != nullptr);
            optA.Emplace(34, &trapHits);
            NOVA_CHECK(context, optA.Value().value == 34);
            optA.Reset();
            NOVA_CHECK(context, !optA.HasValue());

            Result<AddressOfTrap> resA = Result<AddressOfTrap>::Success(AddressOfTrap(56, &trapHits));
            NOVA_CHECK(context, resA.IsOk() && resA.Value().value == 56 && resA.TryValue() != nullptr);
            resA = Result<AddressOfTrap>::Failure(Error{ErrorCode::NotFound, "T", "e", 0});
            NOVA_CHECK(context, resA.IsErr());
        }
        NOVA_CHECK(context, trapHits == 0);

        struct ReentrantOptPayload {
            Optional<ReentrantOptPayload>* owner = nullptr;
            int* dtorCount = nullptr;
            bool* sawEmpty = nullptr;
            ~ReentrantOptPayload() {
                ++(*dtorCount);
                if (owner != nullptr) {
                    *sawEmpty = !owner->HasValue();
                    owner->Reset();
                }
            }
        };
        int optDtors = 0;
        bool sawEmpty = false;
        {
            Optional<ReentrantOptPayload> reOpt;
            reOpt.Emplace();
            reOpt.Value().owner = &reOpt;
            reOpt.Value().dtorCount = &optDtors;
            reOpt.Value().sawEmpty = &sawEmpty;
            reOpt.Reset();
            NOVA_CHECK(context, optDtors == 1 && sawEmpty && !reOpt.HasValue());
        }

        // Self-copy / self-move / engaged<->disengaged destructor counts.
        Counted::ResetLive();
        {
            Optional<Counted> o;
            o.Emplace(10);
            Optional<Counted>& alias = o;
            o = alias;
            NOVA_CHECK(context, o.HasValue() && o.Value().value == 10 && Counted::live == 1);
            o = std::move(alias);
            NOVA_CHECK(context, o.HasValue() && o.Value().value == 10 && Counted::live == 1);
            Optional<Counted> emptyOpt;
            o = emptyOpt;
            NOVA_CHECK(context, !o.HasValue() && Counted::live == 0);
            o.Reset();
            NOVA_CHECK(context, !o.HasValue() && Counted::live == 0);

            Result<Counted> r = Result<Counted>::Success(Counted(20));
            Result<Counted>& rAlias = r;
            r = rAlias;
            NOVA_CHECK(context, r.IsOk() && r.Value().value == 20 && Counted::live == 1);
            r = std::move(rAlias);
            NOVA_CHECK(context, r.IsOk() && r.Value().value == 20 && Counted::live == 1);
        }
        NOVA_CHECK(context, Counted::live == 0);

        struct ThrowingMoveCopy {
            int value = 0;
            explicit ThrowingMoveCopy(int v) noexcept : value(v) {}
            ThrowingMoveCopy(const ThrowingMoveCopy& o) noexcept(false) : value(o.value) {}
            ThrowingMoveCopy(ThrowingMoveCopy&& o) noexcept(false) : value(o.value) { o.value = -1; }
        };
        static_assert(std::is_nothrow_copy_assignable_v<Optional<int>>);
        static_assert(!std::is_nothrow_copy_assignable_v<Optional<ThrowingMoveCopy>>);
        static_assert(std::is_nothrow_copy_assignable_v<Result<int>>);
        static_assert(!std::is_nothrow_copy_assignable_v<Result<ThrowingMoveCopy>>);
    }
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

    // Choice re-entrant Reset, self-copy/self-move, and conditional noexcept traits.
    {
        struct ReentrantChoiceItem {
            Choice<int, ReentrantChoiceItem>* owner = nullptr;
            int* dtorCount = nullptr;
            bool* sawEmpty = nullptr;
            ~ReentrantChoiceItem() {
                ++(*dtorCount);
                if (owner != nullptr) {
                    *sawEmpty = !owner->HasValue();
                    owner->Reset();
                }
            }
        };
        int dtorCount = 0;
        bool sawEmpty = false;
        Choice<int, ReentrantChoiceItem> ch;
        ch.Emplace<1>();
        ch.TryGet<1>()->owner = &ch;
        ch.TryGet<1>()->dtorCount = &dtorCount;
        ch.TryGet<1>()->sawEmpty = &sawEmpty;
        ch.Reset();
        NOVA_CHECK(context, dtorCount == 1 && sawEmpty && !ch.HasValue());

        Counted::ResetLive();
        {
            auto c = Choice<int, Counted>::Make<1>(Counted(99));
            auto& cAlias = c;
            c = cAlias;
            NOVA_CHECK(context, c.Index() == 1 && c.TryGet<1>()->value == 99 && Counted::live == 1);
            c = std::move(cAlias);
            NOVA_CHECK(context, c.Index() == 1 && c.TryGet<1>()->value == 99 && Counted::live == 1);
        }
        NOVA_CHECK(context, Counted::live == 0);
        static_assert(std::is_nothrow_copy_constructible_v<Choice<int, float>>);
        static_assert(std::is_nothrow_copy_assignable_v<Choice<int, float>>);
    }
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

    // Self-move assignment is a safe no-op; null function with deleter still cleans up context on Reset.
    CallbackState selfState;
    {
        Callback<int(int, int)> cb(&AddCallback, &selfState, &DestroyCallbackState);
        Callback<int(int, int)>& alias = cb;
        cb = std::move(alias);
        NOVA_CHECK(context, cb.IsValid() && selfState.destroyed == 0 && cb.Invoke(3, 4) == 7);
    }
    NOVA_CHECK(context, selfState.destroyed == 1);
    {
        Callback<void()> cleanupOnly(nullptr, &selfState, &DestroyCallbackState);
        NOVA_CHECK(context, !cleanupOnly.IsValid());
        cleanupOnly.Reset();
        NOVA_CHECK(context, selfState.destroyed == 2);
    }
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

    // Span converting constructor must forbid Derived->Base array slicing UB while allowing const qualification.
    struct SpanBase {
        int a = 0;
    };
    struct SpanDerived : SpanBase {
        int b = 0;
    };
    static_assert(std::is_convertible_v<Span<int>, Span<const int>>);
    static_assert(!std::is_convertible_v<Span<const int>, Span<int>>);
    static_assert(!std::is_convertible_v<Span<SpanDerived>, Span<SpanBase>>);

    // Span overflow and null-with-nonzero-size hardening.
    Span<int> nullWithLen(nullptr, SIZE_MAX);
    NOVA_CHECK(context, nullWithLen.Data() == nullptr && nullWithLen.Size() == 0 && nullWithLen.IsEmpty());
    Span<int> untouched = span.First(2);
    NOVA_CHECK(context, !span.TrySubspan(SIZE_MAX, 1, untouched) && untouched.Size() == 2);
    NOVA_CHECK(context, !span.TrySubspan(1, SIZE_MAX, untouched) && untouched.Size() == 2);
    NOVA_CHECK(context, !span.TrySubspan(SIZE_MAX, SIZE_MAX, untouched) && untouched.Size() == 2);
    NOVA_CHECK(context, span.First(SIZE_MAX).IsEmpty() && span.Last(SIZE_MAX).IsEmpty());
    NOVA_CHECK(context, span.TryAccess(SIZE_MAX) == nullptr && fixed.TryGet(SIZE_MAX) == nullptr);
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

    // R9-FIX-ARRAY regression 1: Array::Reserve must reject misaligned allocator returns on both initial
    // allocation and growth, freeing the misaligned block cleanly and preserving existing state.
    {
        struct alignas(64) OverAlignedArr64 {
            uint64_t value = 0;
            uint64_t pad[7]{};
            explicit OverAlignedArr64(uint64_t v = 0) noexcept : value(v) {}
        };
        class MisalignedArrAllocator final : public IAllocator {
        public:
            MisalignedArrAllocator() noexcept : m_id(NextAllocatorInstanceId()) {}
            ~MisalignedArrAllocator() override = default;

            [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_id; }
            [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

            void SetAlignedBudget(uint64_t budget) noexcept { m_alignedBudget = budget; }

            [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
                if (m_alignedBudget > 0) {
                    --m_alignedBudget;
                    void* p = m_backing.Allocate(sizeBytes, alignment);
                    if (p != nullptr) {
                        ++m_liveAligned;
                    }
                    return p;
                }
                size_t total = 0;
                if (!CheckAddSize(sizeBytes, 16u, total)) {
                    return nullptr;
                }
                const size_t backAlign = alignment > 16u ? alignment : 16u;
                void* raw = m_backing.Allocate(total, backAlign);
                if (raw == nullptr) {
                    return nullptr;
                }
                ++m_liveMisaligned;
                return static_cast<unsigned char*>(raw) + 1;
            }

            [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
                if (ptr == nullptr) {
                    return false;
                }
                const size_t backAlign = alignment > 16u ? alignment : 16u;
                if ((reinterpret_cast<uintptr_t>(ptr) & 1u) != 0u) {
                    size_t total = 0;
                    if (!CheckAddSize(sizeBytes, 16u, total)) {
                        return false;
                    }
                    void* raw = static_cast<unsigned char*>(ptr) - 1;
                    const bool ok = m_backing.Deallocate(raw, total, backAlign);
                    if (ok && m_liveMisaligned > 0) {
                        --m_liveMisaligned;
                    }
                    return ok;
                }
                const bool ok = m_backing.Deallocate(ptr, sizeBytes, alignment);
                if (ok && m_liveAligned > 0) {
                    --m_liveAligned;
                }
                return ok;
            }

            [[nodiscard]] bool IsClean() const noexcept {
                return m_liveAligned == 0 && m_liveMisaligned == 0 && m_backing.ActiveCount() == 0 &&
                       m_backing.ActiveBytes() == 0 && m_backing.InvalidDeallocationCount() == 0 &&
                       m_backing.CrossContextDeallocationCount() == 0;
            }

            [[nodiscard]] uint64_t LiveMisaligned() const noexcept { return m_liveMisaligned; }

        private:
            uint64_t m_id = 0;
            HeapAllocator m_backing{};
            uint64_t m_alignedBudget = 0;
            uint64_t m_liveAligned = 0;
            uint64_t m_liveMisaligned = 0;
        };

        MisalignedArrAllocator misalignAlloc;
        {
            Array<OverAlignedArr64> emptyArr(misalignAlloc.Context());
            NOVA_CHECK(context, !emptyArr.Reserve(4) && emptyArr.Capacity() == 0 && emptyArr.Data() == nullptr &&
                                    emptyArr.StorageGeneration() == 0);
            NOVA_CHECK(context, misalignAlloc.IsClean());

            misalignAlloc.SetAlignedBudget(1);
            Array<OverAlignedArr64> growArr(misalignAlloc.Context());
            NOVA_CHECK(context, growArr.Reserve(2) && growArr.TryEmplaceBack(111u) && growArr.TryEmplaceBack(222u));
            OverAlignedArr64* origPtr = growArr.Data();
            NOVA_CHECK(context, !growArr.Reserve(8));
            NOVA_CHECK(context, growArr.Data() == origPtr && growArr.Capacity() == 2 && growArr.Size() == 2 &&
                                    growArr.StorageGeneration() == 1 && misalignAlloc.LiveMisaligned() == 0);
            NOVA_CHECK(context, growArr[0].value == 111u && growArr[1].value == 222u);
        }
        NOVA_CHECK(context, misalignAlloc.IsClean());
    }

    // R9-FIX-ARRAY regression 2: Re-entrant Array::Clear() / Array::Reset() / Array::TrySwapRemove()
    // inside element destructor must destroy each element exactly once without double-destroy or UAF.
    {
        struct ReentrantArrItem {
            Array<ReentrantArrItem>* owner = nullptr;
            int* dtorCount = nullptr;
            uint64_t* postReentrySum = nullptr;
            uint64_t sentinel = UINT64_C(0xA5A55A5A);
            bool callReset = false;
            bool callPopBack = false;
            ~ReentrantArrItem() noexcept {
                ++(*dtorCount);
                if (owner != nullptr) {
                    Array<ReentrantArrItem>* target = owner;
                    owner = nullptr;
                    if (callReset) {
                        target->Reset();
                    } else if (callPopBack) {
                        target->PopBack();
                    } else {
                        target->Clear();
                    }
                    // Accessing member storage after re-entrant Reset/Clear/PopBack must not UAF.
                    sentinel ^= UINT64_C(0x11111111);
                    if (postReentrySum != nullptr) {
                        *postReentrySum += sentinel;
                    }
                }
            }
        };

        TestAllocator reAlloc;
        int clearDtors = 0;
        int resetDtors = 0;
        uint64_t resetPostSum = 0;
        int swapRemoveDtors = 0;
        uint64_t swapRemovePostSum = 0;
        {
            Array<ReentrantArrItem> arrClear(reAlloc.Context());
            NOVA_CHECK(context, arrClear.Reserve(2) && arrClear.TryEmplaceBack() && arrClear.TryEmplaceBack());
            arrClear[0].owner = &arrClear;
            arrClear[0].dtorCount = &clearDtors;
            arrClear[1].owner = &arrClear;
            arrClear[1].dtorCount = &clearDtors;
            arrClear.Clear();
            NOVA_CHECK(context, clearDtors == 2 && arrClear.IsEmpty() && arrClear.Capacity() == 2);

            Array<ReentrantArrItem> arrReset(reAlloc.Context());
            NOVA_CHECK(context, arrReset.Reserve(2) && arrReset.TryEmplaceBack() && arrReset.TryEmplaceBack());
            arrReset[0].owner = &arrReset;
            arrReset[0].dtorCount = &resetDtors;
            arrReset[0].postReentrySum = &resetPostSum;
            arrReset[0].callReset = true;
            arrReset[1].owner = &arrReset;
            arrReset[1].dtorCount = &resetDtors;
            arrReset[1].postReentrySum = &resetPostSum;
            arrReset[1].callReset = true;
            arrReset.Reset();
            NOVA_CHECK(context, resetDtors == 2 && arrReset.IsEmpty() && arrReset.Capacity() == 0 &&
                                    arrReset.Data() == nullptr &&
                                    resetPostSum == 2u * (UINT64_C(0xA5A55A5A) ^ UINT64_C(0x11111111)));

            Array<ReentrantArrItem> arrSwap(reAlloc.Context());
            NOVA_CHECK(context, arrSwap.Reserve(3) && arrSwap.TryEmplaceBack() && arrSwap.TryEmplaceBack() &&
                                    arrSwap.TryEmplaceBack());
            for (size_t i = 0; i < 3; ++i) {
                arrSwap[i].dtorCount = &swapRemoveDtors;
            }
            // Moved-from tail element's destructor calls PopBack() during non-tail TrySwapRemove(0).
            // Because m_size is decremented before destroying m_data[last], PopBack() destroys index 1
            // rather than double-destroying index 2.
            arrSwap[2].owner = &arrSwap;
            arrSwap[2].postReentrySum = &swapRemovePostSum;
            arrSwap[2].callPopBack = true;
            SwapRemoveResult sr{};
            NOVA_CHECK(context, arrSwap.TrySwapRemove(0, sr) && sr.moved && sr.movedFrom == 2 && sr.movedTo == 0);
            // Note: arrSwap[0] received arrSwap[2]'s fields via default move-assign (which still had owner=&arrSwap),
            // so clear arrSwap[0].owner before teardown and verify exactly 2 dtors ran (tail [2] + popped [1]).
            NOVA_CHECK(context, swapRemoveDtors == 2 && arrSwap.Size() == 1 &&
                                    swapRemovePostSum == (UINT64_C(0xA5A55A5A) ^ UINT64_C(0x11111111)));
            arrSwap[0].owner = nullptr;
        }
        NOVA_CHECK(context, swapRemoveDtors == 3 && reAlloc.ActiveBlocks() == 0);
    }

    // R9-FIX-ARRAY regression 3: Immovable trivially-copyable type must NOT be memcpy-relocated on
    // Array::Reserve when populated, and must perform zero allocation attempts when rejected.
    {
        struct AssignOnlyTrivialArr {
            int value = 0;
            AssignOnlyTrivialArr() = default;
            explicit AssignOnlyTrivialArr(int v) noexcept : value(v) {}
            AssignOnlyTrivialArr(const AssignOnlyTrivialArr&) = delete;
            AssignOnlyTrivialArr(AssignOnlyTrivialArr&&) = delete;
            AssignOnlyTrivialArr& operator=(const AssignOnlyTrivialArr&) = default;
            AssignOnlyTrivialArr& operator=(AssignOnlyTrivialArr&&) = delete;
            ~AssignOnlyTrivialArr() = default;
        };
        static_assert(std::is_trivially_copyable_v<AssignOnlyTrivialArr>);
        static_assert(!std::is_move_constructible_v<AssignOnlyTrivialArr> &&
                      !std::is_copy_constructible_v<AssignOnlyTrivialArr>);

        TestAllocator immAlloc;
        {
            Array<AssignOnlyTrivialArr> imm(immAlloc.Context());
            NOVA_CHECK(context, imm.Reserve(2) && imm.TryEmplaceBack(11) && imm.TryEmplaceBack(22));
            AssignOnlyTrivialArr* origPtr = imm.Data();
            const uint64_t attemptsAfterInit = immAlloc.Attempts();
            NOVA_CHECK(context, !imm.Reserve(4) && imm.Data() == origPtr && imm.Capacity() == 2 && imm.Size() == 2 &&
                                    imm.StorageGeneration() == 1 && immAlloc.Attempts() == attemptsAfterInit);
            NOVA_CHECK(context, imm[0].value == 11 && imm[1].value == 22);
            imm.Clear();
            NOVA_CHECK(context, imm.Reserve(4) && imm.Capacity() == 4 && imm.StorageGeneration() == 2);
        }
        NOVA_CHECK(context, immAlloc.ActiveBlocks() == 0);
    }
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

    // Immovable trivially-copyable type must NOT be memcpy'd on Reserve when populated, and must make 0 alloc attempts.
    {
        struct AssignOnlyTrivial {
            int value = 0;
            AssignOnlyTrivial() = default;
            explicit AssignOnlyTrivial(int v) noexcept : value(v) {}
            AssignOnlyTrivial(const AssignOnlyTrivial&) = delete;
            AssignOnlyTrivial(AssignOnlyTrivial&&) = delete;
            AssignOnlyTrivial& operator=(const AssignOnlyTrivial&) = default;
            AssignOnlyTrivial& operator=(AssignOnlyTrivial&&) = delete;
            ~AssignOnlyTrivial() = default;
        };
        static_assert(std::is_trivially_copyable_v<AssignOnlyTrivial>);
        static_assert(!std::is_move_constructible_v<AssignOnlyTrivial> &&
                      !std::is_copy_constructible_v<AssignOnlyTrivial>);

        TestAllocator immAlloc;
        SmallVector<AssignOnlyTrivial, 2> imm(immAlloc.Context());
        NOVA_CHECK(context, imm.TryEmplaceBack(11) && imm.TryEmplaceBack(22));
        NOVA_CHECK(context, !imm.Reserve(4) && imm.IsInline() && imm.Size() == 2);
        NOVA_CHECK(context, imm[0].value == 11 && imm[1].value == 22 && immAlloc.Attempts() == 0);
    }

    // Re-entrant Clear() inside destructor must destroy each element exactly once.
    {
        struct ReentrantSvItem {
            SmallVector<ReentrantSvItem, 2>* owner = nullptr;
            int* dtorCount = nullptr;
            ~ReentrantSvItem() {
                ++(*dtorCount);
                if (owner != nullptr) {
                    owner->Clear();
                }
            }
        };
        int dtorCount = 0;
        SmallVector<ReentrantSvItem, 2> reSv;
        NOVA_CHECK(context, reSv.TryEmplaceBack() && reSv.TryEmplaceBack());
        reSv[0].owner = &reSv;
        reSv[0].dtorCount = &dtorCount;
        reSv[1].owner = &reSv;
        reSv[1].dtorCount = &dtorCount;
        reSv.Clear();
        NOVA_CHECK(context, dtorCount == 2 && reSv.IsEmpty());
    }

    // Reserve overflow, over-aligned T, self-move (inline & heap), moved-from reuse, throwing-move fallback to copy.
    {
        struct alignas(64) OverAligned64 {
            uint64_t v = 0;
            uint64_t pad[7]{};
            explicit OverAligned64(uint64_t x = 0) noexcept : v(x) {}
        };
        struct ThrowingMove {
            int value = 0;
            int* copyCount = nullptr;
            int* moveCount = nullptr;
            explicit ThrowingMove(int v, int* copies, int* moves) noexcept
                : value(v), copyCount(copies), moveCount(moves) {}
            ThrowingMove(const ThrowingMove& o) noexcept
                : value(o.value), copyCount(o.copyCount), moveCount(o.moveCount) {
                if (copyCount != nullptr) {
                    ++(*copyCount);
                }
            }
            ThrowingMove(ThrowingMove&& o) noexcept(false)
                : value(o.value), copyCount(o.copyCount), moveCount(o.moveCount) {
                if (moveCount != nullptr) {
                    ++(*moveCount);
                }
                o.value = -1;
            }
        };
        HeapAllocator heap;
        {
            SmallVector<OverAligned64, 2> sv64(heap.Context());
            NOVA_CHECK(context, (reinterpret_cast<uintptr_t>(sv64.Data()) % 64u) == 0);
            NOVA_CHECK(context, sv64.TryEmplaceBack(1) && sv64.TryEmplaceBack(2));
            NOVA_CHECK(context, !sv64.Reserve(SIZE_MAX) && sv64.IsInline() && sv64.Size() == 2);
            if constexpr (sizeof(size_t) > 4) {
                NOVA_CHECK(context, !sv64.Reserve(static_cast<size_t>(UINT32_MAX) + 1) && sv64.IsInline());
            }
            NOVA_CHECK(context, sv64.Reserve(4) && !sv64.IsInline());
            NOVA_CHECK(context, (reinterpret_cast<uintptr_t>(sv64.Data()) % 64u) == 0);
            NOVA_CHECK(context, sv64[0].v == 1 && sv64[1].v == 2);

            SmallVector<OverAligned64, 2>& heapAlias = sv64;
            sv64 = std::move(heapAlias);
            NOVA_CHECK(context, !sv64.IsInline() && sv64.Size() == 2 && sv64[1].v == 2);

            SmallVector<OverAligned64, 2> dst(std::move(sv64));
            NOVA_CHECK(context, sv64.IsInline() && sv64.IsEmpty() && dst.Size() == 2);
            NOVA_CHECK(context, sv64.TryEmplaceBack(99) && sv64.Size() == 1 && sv64[0].v == 99);
            SmallVector<OverAligned64, 2>& inlineAlias = sv64;
            sv64 = std::move(inlineAlias);
            NOVA_CHECK(context, sv64.IsInline() && sv64.Size() == 1 && sv64[0].v == 99);
        }
        NOVA_CHECK(context, heap.ActiveCount() == 0);

        int throwingCopies = 0;
        int throwingMoves = 0;
        {
            SmallVector<ThrowingMove, 2> tsv(heap.Context());
            NOVA_CHECK(context, tsv.TryEmplaceBack(7, &throwingCopies, &throwingMoves) &&
                                    tsv.TryEmplaceBack(8, &throwingCopies, &throwingMoves));
            NOVA_CHECK(context, tsv.Reserve(4));
            NOVA_CHECK(context, throwingCopies == 2 && throwingMoves == 0);
            NOVA_CHECK(context, tsv[0].value == 7 && tsv[1].value == 8);
        }
        NOVA_CHECK(context, heap.ActiveCount() == 0);
    }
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

    // Trivially-copyable move-only type must NOT be copied via memcpy in Queue::TryWrite(const T*).
    {
        struct TrivialMoveOnly {
            int value = 0;
            TrivialMoveOnly() noexcept = default;
            explicit TrivialMoveOnly(int v) noexcept : value(v) {}
            TrivialMoveOnly(const TrivialMoveOnly&) = delete;
            TrivialMoveOnly& operator=(const TrivialMoveOnly&) = delete;
            TrivialMoveOnly(TrivialMoveOnly&&) noexcept = default;
            TrivialMoveOnly& operator=(TrivialMoveOnly&&) noexcept = default;
        };
        static_assert(std::is_trivially_copyable_v<TrivialMoveOnly>);
        static_assert(!std::is_copy_constructible_v<TrivialMoveOnly>);

        Queue<TrivialMoveOnly, 4> tmoQ;
        const TrivialMoveOnly sample(42);
        NOVA_CHECK(context, !tmoQ.TryWrite(sample) && tmoQ.IsEmpty());
        NOVA_CHECK(context, !tmoQ.TryWrite(Span<const TrivialMoveOnly>(&sample, 1)) && tmoQ.IsEmpty());
        NOVA_CHECK(context, tmoQ.TryWrite(TrivialMoveOnly(42)) && tmoQ.Size() == 1);
        TrivialMoveOnly outItem;
        NOVA_CHECK(context, tmoQ.TryRead(outItem) && outItem.value == 42 && tmoQ.IsEmpty());
    }

    // Re-entrant Queue::Clear() inside destructor must destroy each element exactly once.
    {
        struct ReentrantQItem {
            Queue<ReentrantQItem, 4>* owner = nullptr;
            int* dtorCount = nullptr;
            ReentrantQItem() noexcept = default;
            ReentrantQItem(Queue<ReentrantQItem, 4>* q, int* count) noexcept : owner(q), dtorCount(count) {}
            ReentrantQItem(const ReentrantQItem&) = delete;
            ReentrantQItem& operator=(const ReentrantQItem&) = delete;
            ReentrantQItem(ReentrantQItem&& o) noexcept : owner(o.owner), dtorCount(o.dtorCount) {
                o.owner = nullptr;
                o.dtorCount = nullptr;
            }
            ReentrantQItem& operator=(ReentrantQItem&& o) noexcept {
                if (this != &o) {
                    owner = o.owner;
                    dtorCount = o.dtorCount;
                    o.owner = nullptr;
                    o.dtorCount = nullptr;
                }
                return *this;
            }
            ~ReentrantQItem() {
                if (dtorCount != nullptr) {
                    ++(*dtorCount);
                }
                if (owner != nullptr) {
                    Queue<ReentrantQItem, 4>* q = owner;
                    owner = nullptr;
                    q->Clear();
                }
            }
        };
        int dtorCount = 0;
        Queue<ReentrantQItem, 4> reQ;
        NOVA_CHECK(context, reQ.TryWrite(ReentrantQItem(&reQ, &dtorCount)));
        NOVA_CHECK(context, reQ.TryWrite(ReentrantQItem(&reQ, &dtorCount)));
        reQ.Clear();
        NOVA_CHECK(context, dtorCount == 2 && reQ.IsEmpty());
    }

    // Wraparound batch write failure rollback across physical boundary (slots 6, 7, 0 in physical-8 queue).
    FragileElement::ResetAll();
    {
        Queue<FragileElement, 5> fq;
        FragileElement tmp;
        for (int i = 0; i < 6; ++i) {
            NOVA_CHECK(context, fq.TryWrite(FragileElement(100 + i)));
            NOVA_CHECK(context, fq.TryRead(tmp));
        }
        // Now m_head == 6, m_count == 0.
        const FragileElement batch[3] = {FragileElement(10), FragileElement(20), FragileElement(30)};
        FragileElement::relocateCalls = 0;
        FragileElement::failAtCall = 3;
        FragileElement::destroyLogCount = 0;
        NOVA_CHECK(context, !fq.TryWrite(batch, 3));
        NOVA_CHECK(context, fq.IsEmpty() && FragileElement::destroyLogCount == 2 &&
                                FragileElement::destroyLog[0] == 20 && FragileElement::destroyLog[1] == 10);
        FragileElement::failAtCall = -1;
        NOVA_CHECK(context, fq.TryWrite(batch, 3) && fq.Size() == 3);
        NOVA_CHECK(context, fq.TryRead(tmp) && tmp.value == 10);
        NOVA_CHECK(context, fq.TryRead(tmp) && tmp.value == 20);
        NOVA_CHECK(context, fq.TryRead(tmp) && tmp.value == 30 && fq.IsEmpty());
    }
    NOVA_CHECK(context, FragileElement::live == 0);
}

void SnapshotWriterReaderSeparation(TestContext& context) {
    TestAllocator allocator;
    {
        Array<Counted> writer(allocator.Context());
        SnapshotPublisher<Counted> publisher(allocator.Context());
        NOVA_CHECK(context, publisher.TryPublish(writer));
        Snapshot<Counted> empty = publisher.Current();
        NOVA_CHECK(context, empty.IsValid() && empty.Size() == 0 && empty.begin() == empty.end());
        NOVA_CHECK(context, writer.Reserve(1) && writer.TryEmplaceBack(7));
        NOVA_CHECK(context, publisher.TryPublish(writer));
        Snapshot<Counted> full = publisher.Current();
        writer.Clear();
        NOVA_CHECK(context, publisher.TryPublish(writer));
        NOVA_CHECK(context, full.Size() == 1 && full.Data()[0].value == 7 && Counted::live == 1);
        NOVA_CHECK(context, publisher.Current().Size() == 0 && empty.ReaderCount() == 1);
    }
    NOVA_CHECK(context, Counted::live == 0 && allocator.ActiveBlocks() == 0);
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

    // Trivially-copyable move-only type must NOT be copied via memcpy in SnapshotPublisher::TryPublish.
    {
        struct TrivialMoveOnlySnap {
            int value = 0;
            explicit TrivialMoveOnlySnap(int v = 0) noexcept : value(v) {}
            TrivialMoveOnlySnap(const TrivialMoveOnlySnap&) = delete;
            TrivialMoveOnlySnap& operator=(const TrivialMoveOnlySnap&) = delete;
            TrivialMoveOnlySnap(TrivialMoveOnlySnap&&) noexcept = default;
            TrivialMoveOnlySnap& operator=(TrivialMoveOnlySnap&&) noexcept = default;
        };
        static_assert(std::is_trivially_copyable_v<TrivialMoveOnlySnap>);
        static_assert(!std::is_copy_constructible_v<TrivialMoveOnlySnap>);

        TestAllocator snapAlloc;
        {
            Array<TrivialMoveOnlySnap> writer(snapAlloc.Context());
            NOVA_CHECK(context, writer.Reserve(2) && writer.TryPushBack(TrivialMoveOnlySnap(7)));
            SnapshotPublisher<TrivialMoveOnlySnap> pub(snapAlloc.Context());
            NOVA_CHECK(context, !pub.TryPublish(writer) && !pub.HasPublished() && pub.PublishedGeneration() == 0);
        }
        NOVA_CHECK(context, snapAlloc.ActiveBlocks() == 0);
    }

    // Over-aligned Snapshot (> max_align_t), same-control copy assignment, self-copy/self-move, moved-from state.
    {
        struct alignas(64) OverAlignedSnap {
            uint64_t v = 0;
            uint64_t pad[7]{};
            explicit OverAlignedSnap(uint64_t x = 0) noexcept : v(x) {}
        };
        HeapAllocator heap;
        {
            Array<OverAlignedSnap> writer(heap.Context());
            NOVA_CHECK(context, writer.Reserve(2) && writer.TryEmplaceBack(11) && writer.TryEmplaceBack(22));
            SnapshotPublisher<OverAlignedSnap> pub(heap.Context());
            NOVA_CHECK(context, pub.TryPublish(writer));
            Snapshot<OverAlignedSnap> s1 = pub.Current();
            NOVA_CHECK(context, s1.IsValid() && s1.Size() == 2 &&
                                    (reinterpret_cast<uintptr_t>(s1.Data()) % 64u) == 0 && s1.Data()[1].v == 22);
            Snapshot<OverAlignedSnap> s2 = s1;
            NOVA_CHECK(context, s1.ReaderCount() == 3);
            s1 = s2; // same-control copy assignment
            NOVA_CHECK(context, s1.IsValid() && s1.ReaderCount() == 3);
            Snapshot<OverAlignedSnap>& sAlias = s1;
            s1 = sAlias;
            s1 = std::move(sAlias);
            NOVA_CHECK(context, s1.IsValid() && s1.ReaderCount() == 3);
            Snapshot<OverAlignedSnap> s3(std::move(s2));
            NOVA_CHECK(context, !s2.IsValid() && s2.Size() == 0 && s2.Data() == nullptr && s3.ReaderCount() == 3);
        }
        NOVA_CHECK(context, heap.ActiveCount() == 0);
    }
}

void SelfNestedAssignmentAndRangeIterators(TestContext& context) {
    // Emplace must evaluate the incoming value before destroying the old one,
    // even when an explicitly deleted move constructor forces copying.
    struct CopyOnly {
        int value;
        int* onDestroy;

        explicit CopyOnly(int input, int* marker = nullptr) noexcept : value(input), onDestroy(marker) {}
        CopyOnly(const CopyOnly& other) noexcept : value(other.value), onDestroy(nullptr) {}
        CopyOnly(CopyOnly&&) = delete;
        ~CopyOnly() {
            if (onDestroy != nullptr) {
                *onDestroy = -1;
            }
        }
    };
    {
        int source = 17;
        Optional<CopyOnly> optional;
        optional.Emplace(1, &source);
        optional.Emplace(source);
        NOVA_CHECK(context, optional.Value().value == 17 && source == -1);
        source = 29;
        Choice<int, CopyOnly> choice;
        choice.Emplace<1>(2, &source);
        choice.Emplace<1>(source);
        NOVA_CHECK(context, choice.TryGet<1>()->value == 29 && source == -1);

        Optional<CopyOnly> created(CopyOnly(37));
        Optional<CopyOnly> transferred(std::move(created));
        NOVA_CHECK(context, !created && transferred && transferred.Value().value == 37);
        optional = std::move(transferred);
        NOVA_CHECK(context, !transferred && optional && optional.Value().value == 37);
        optional.Emplace(optional.Value().value);
        NOVA_CHECK(context, optional.Value().value == 37);

        auto made = Choice<int, CopyOnly>::Make<1>(41);
        Choice<int, CopyOnly> moved(std::move(made));
        NOVA_CHECK(context, !made.HasValue() && moved.Index() == 1u && moved.TryGet<1>()->value == 41);
        choice = std::move(moved);
        NOVA_CHECK(context, !moved.HasValue() && choice.Index() == 1u && choice.TryGet<1>()->value == 41);
        choice.Emplace<0>(choice.TryGet<1>()->value);
        NOVA_CHECK(context, choice.Index() == 0u && *choice.TryGet<0>() == 41);
        moved = choice;
        NOVA_CHECK(context, moved.Index() == 0u && *moved.TryGet<0>() == 41);

        // Result<CopyOnly> copy/move construction & assignment with deleted move constructor.
        Result<CopyOnly> resCreated = Result<CopyOnly>::Success(CopyOnly(59));
        Result<CopyOnly> resTransferred(std::move(resCreated));
        NOVA_CHECK(context, resCreated.IsErr() && resTransferred.IsOk() && resTransferred.Value().value == 59);
        Result<CopyOnly> resTarget = Result<CopyOnly>::Failure(Error{ErrorCode::NotFound, "T", "m", 0});
        resTarget = std::move(resTransferred);
        NOVA_CHECK(context, resTransferred.IsErr() && resTarget.IsOk() && resTarget.Value().value == 59);
        Result<CopyOnly> resCopied = resTarget;
        NOVA_CHECK(context, resCopied.IsOk() && resCopied.Value().value == 59);
    }
    {
        struct Pinned {
            explicit Pinned(int input) noexcept : value(input) {}
            Pinned(const Pinned&) = delete;
            Pinned(Pinned&&) = delete;
            int value;
        };
        auto pinned = Choice<int, Pinned>::Make<1>(47);
        NOVA_CHECK(context, pinned.Index() == 1u && pinned.TryGet<1>()->value == 47);
        pinned.Emplace<1>(53);
        NOVA_CHECK(context, pinned.TryGet<1>()->value == 53);
    }
    // 1) Optional<T> self-nested move & copy assignment + Emplace from nested child (no UAF).
    struct NestedOptMove {
        int id = 0;
        Unique<Optional<NestedOptMove>> child;
    };
    struct NestedOptCopy {
        AllocatorContext allocator{};
        int id = 0;
        Optional<NestedOptCopy>* child = nullptr;

        NestedOptCopy() noexcept = default;
        NestedOptCopy(AllocatorContext alloc, int value, Optional<NestedOptCopy>* next = nullptr) noexcept
            : allocator(alloc), id(value), child(next) {}
        NestedOptCopy(const NestedOptCopy& other) noexcept : allocator(other.allocator), id(other.id) {
            if (other.child != nullptr && allocator.IsValid()) {
                void* mem = allocator.AllocateRaw(sizeof(Optional<NestedOptCopy>), alignof(Optional<NestedOptCopy>));
                if (mem != nullptr) {
                    child = ::new (mem) Optional<NestedOptCopy>(*other.child);
                }
            }
        }
        NestedOptCopy(NestedOptCopy&& other) noexcept
            : allocator(other.allocator), id(other.id), child(other.child) {
            other.child = nullptr;
        }
        NestedOptCopy& operator=(const NestedOptCopy&) = delete;
        NestedOptCopy& operator=(NestedOptCopy&&) = delete;
        ~NestedOptCopy() noexcept {
            if (child != nullptr && allocator.IsValid()) {
                child->~Optional<NestedOptCopy>();
                (void)allocator.DeallocateRaw(child, sizeof(Optional<NestedOptCopy>), alignof(Optional<NestedOptCopy>));
                child = nullptr;
            }
        }
    };

    TestAllocator alloc;
    {
        Optional<NestedOptMove> root;
        auto leaf = MakeUnique<Optional<NestedOptMove>>(alloc.Context());
        leaf->Emplace(NestedOptMove{30, {}});
        auto mid = MakeUnique<Optional<NestedOptMove>>(alloc.Context());
        mid->Emplace(NestedOptMove{20, std::move(leaf)});
        root.Emplace(NestedOptMove{10, std::move(mid)});

        // Self-nested move assignment: root owns *root.Value().child!
        root = std::move(*root.Value().child);
        NOVA_CHECK(context, root.HasValue() && root.Value().id == 20);
        NOVA_CHECK(context, root.Value().child && root.Value().child->HasValue() &&
                                root.Value().child->Value().id == 30);

        // Self-nested Emplace from child value.
        root.Emplace(std::move(root.Value().child->Value()));
        NOVA_CHECK(context, root.HasValue() && root.Value().id == 30 && !root.Value().child);

        // Self-nested copy assignment.
        void* leafMem = alloc.Context().AllocateRaw(sizeof(Optional<NestedOptCopy>), alignof(Optional<NestedOptCopy>));
        auto* leafCopy = ::new (leafMem) Optional<NestedOptCopy>(NestedOptCopy(alloc.Context(), 200, nullptr));
        Optional<NestedOptCopy> copyRoot(NestedOptCopy(alloc.Context(), 100, leafCopy));
        copyRoot = *copyRoot.Value().child;
        NOVA_CHECK(context, copyRoot.HasValue() && copyRoot.Value().id == 200 && copyRoot.Value().child == nullptr);
    }
    NOVA_CHECK(context, alloc.ActiveBlocks() == 0);

    // 2) Result<T> self-nested move & copy assignment (both Ok <- nested Ok and Ok <- nested Err).
    struct NestedResMove {
        int id = 0;
        Unique<Result<NestedResMove>> child;
    };
    {
        auto errLeaf = MakeUnique<Result<NestedResMove>>(
            alloc.Context(), Error{ErrorCode::NotFound, "Nested.Result", "leaf_err", 7});
        auto midNode = MakeUnique<Result<NestedResMove>>(
            alloc.Context(), NestedResMove{22, std::move(errLeaf)});
        Result<NestedResMove> root = Result<NestedResMove>::Success(NestedResMove{11, std::move(midNode)});

        root = std::move(*root.Value().child);
        NOVA_CHECK(context, root.IsOk() && root.Value().id == 22 && root.Value().child);

        // Self-nested assignment to an Err child inside root!
        root = std::move(*root.Value().child);
        NOVA_CHECK(context, root.IsErr() && root.Code() == ErrorCode::NotFound &&
                                root.GetError().position == 7 &&
                                root.GetError().message == StringView("leaf_err"));
    }
    NOVA_CHECK(context, alloc.ActiveBlocks() == 0);

    // 3) Choice self-nested move assignment.
    struct NestedChoiceNode {
        int id = 0;
        Unique<Choice<int, NestedChoiceNode>> child;
    };
    {
        auto leaf = MakeUnique<Choice<int, NestedChoiceNode>>(alloc.Context());
        leaf->Emplace<0>(777);
        Choice<int, NestedChoiceNode> root =
            Choice<int, NestedChoiceNode>::Make<1>(NestedChoiceNode{5, std::move(leaf)});
        root = std::move(*root.TryGet<1>()->child);
        NOVA_CHECK(context, root.HasValue() && root.Index() == 0 && *root.TryGet<0>() == 777);
    }
    NOVA_CHECK(context, alloc.ActiveBlocks() == 0);

    // 4) Range-based begin()/end(), operator[], and trivial memcpy fast path.
    {
        Array<uint32_t> arr(alloc.Context());
        NOVA_CHECK(context, arr.begin() == nullptr && arr.end() == nullptr);
        NOVA_CHECK(context, arr.Reserve(4));
        for (uint32_t i = 1; i <= 4; ++i) {
            NOVA_CHECK(context, arr.TryPushBack(i * 10u));
        }
        NOVA_CHECK(context, arr.Reserve(16)); // Trivial-type memcpy fast path
        uint32_t arrSum = 0;
        for (uint32_t v : arr) {
            arrSum += v;
        }
        NOVA_CHECK(context, arrSum == 100u && arr[0] == 10u && arr[3] == 40u);

        SmallVector<uint32_t, 3> sv(alloc.Context());
        NOVA_CHECK(context, sv.TryPushBack(1u) && sv.TryPushBack(2u) && sv.TryPushBack(3u));
        NOVA_CHECK(context, sv.Reserve(8)); // Trivial-type inline->heap memcpy fast path
        uint32_t svSum = 0;
        for (uint32_t v : sv) {
            svSum += v;
        }
        NOVA_CHECK(context, svSum == 6u && sv[0] == 1u && sv[2] == 3u);

        FixedArray<int, 3> fa = {4, 5, 6};
        int faSum = 0;
        for (int v : fa) {
            faSum += v;
        }
        NOVA_CHECK(context, faSum == 15);
        FixedArray<int, 0> faEmpty;
        NOVA_CHECK(context, faEmpty.begin() == nullptr && faEmpty.end() == nullptr);

        SnapshotPublisher<uint32_t> pub(alloc.Context());
        NOVA_CHECK(context, pub.TryPublish(arr));
        Snapshot<uint32_t> snap = pub.Current();
        uint32_t snapSum = 0;
        for (uint32_t v : snap) {
            snapSum += v;
        }
        NOVA_CHECK(context, snapSum == 100u);
    }
    NOVA_CHECK(context, alloc.ActiveBlocks() == 0);
}

struct ConstraintPinnedItem {
    int value = 0;
    inline static int live = 0;
    explicit ConstraintPinnedItem(int v) noexcept : value(v) { ++live; }
    ConstraintPinnedItem(const ConstraintPinnedItem&) = delete;
    ConstraintPinnedItem& operator=(const ConstraintPinnedItem&) = delete;
    ConstraintPinnedItem(ConstraintPinnedItem&&) = delete;
    ConstraintPinnedItem& operator=(ConstraintPinnedItem&&) = delete;
    ~ConstraintPinnedItem() noexcept { --live; }
};

void ValueSemanticsConstraintsAndSpecialTypes(TestContext& context) {
    using PinnedItem = ConstraintPinnedItem;

    struct MoveOnlyItem {
        int value = 0;
        explicit MoveOnlyItem(int v = 0) noexcept : value(v) {}
        MoveOnlyItem(const MoveOnlyItem&) = delete;
        MoveOnlyItem& operator=(const MoveOnlyItem&) = delete;
        MoveOnlyItem(MoveOnlyItem&& other) noexcept : value(other.value) { other.value = -1; }
        MoveOnlyItem& operator=(MoveOnlyItem&& other) noexcept {
            if (this != &other) {
                value = other.value;
                other.value = -1;
            }
            return *this;
        }
    };

    struct CopyOnlyItem {
        int value = 0;
        CopyOnlyItem() noexcept = default;
        explicit CopyOnlyItem(int v) noexcept : value(v) {}
        CopyOnlyItem(const CopyOnlyItem& other) noexcept : value(other.value) {}
        CopyOnlyItem& operator=(const CopyOnlyItem& other) noexcept {
            value = other.value;
            return *this;
        }
        CopyOnlyItem(CopyOnlyItem&&) = delete;
        CopyOnlyItem& operator=(CopyOnlyItem&&) = delete;
    };

    struct MoveConstructOnlyItem {
        int value = 0;
        MoveConstructOnlyItem() noexcept = default;
        explicit MoveConstructOnlyItem(int v) noexcept : value(v) {}
        MoveConstructOnlyItem(const MoveConstructOnlyItem&) = delete;
        MoveConstructOnlyItem& operator=(const MoveConstructOnlyItem&) = delete;
        MoveConstructOnlyItem(MoveConstructOnlyItem&& other) noexcept : value(other.value) { other.value = -1; }
        MoveConstructOnlyItem& operator=(MoveConstructOnlyItem&&) = delete;
    };

    // Group 1: exact constrained special-member type traits for Optional / Choice / Result / SmallVector.
    static_assert(!std::is_copy_constructible_v<Optional<PinnedItem>>);
    static_assert(!std::is_copy_assignable_v<Optional<PinnedItem>>);
    static_assert(!std::is_move_constructible_v<Optional<PinnedItem>>);
    static_assert(!std::is_move_assignable_v<Optional<PinnedItem>>);
    static_assert(!std::is_copy_constructible_v<Optional<MoveOnlyItem>>);
    static_assert(!std::is_copy_assignable_v<Optional<MoveOnlyItem>>);
    static_assert(std::is_move_constructible_v<Optional<MoveOnlyItem>>);
    static_assert(std::is_move_assignable_v<Optional<MoveOnlyItem>>);
    static_assert(std::is_copy_constructible_v<Optional<CopyOnlyItem>>);
    static_assert(std::is_copy_assignable_v<Optional<CopyOnlyItem>>);
    static_assert(std::is_move_constructible_v<Optional<MoveConstructOnlyItem>>);
    static_assert(std::is_move_assignable_v<Optional<MoveConstructOnlyItem>>);

    static_assert(!std::is_copy_constructible_v<Result<PinnedItem>>);
    static_assert(!std::is_copy_assignable_v<Result<PinnedItem>>);
    static_assert(!std::is_move_constructible_v<Result<PinnedItem>>);
    static_assert(!std::is_move_assignable_v<Result<PinnedItem>>);
    static_assert(!std::is_copy_constructible_v<Result<MoveOnlyItem>>);
    static_assert(!std::is_copy_assignable_v<Result<MoveOnlyItem>>);
    static_assert(std::is_move_constructible_v<Result<MoveOnlyItem>>);
    static_assert(std::is_move_assignable_v<Result<MoveOnlyItem>>);
    static_assert(std::is_copy_constructible_v<Result<CopyOnlyItem>>);
    static_assert(std::is_copy_assignable_v<Result<CopyOnlyItem>>);
    static_assert(std::is_move_constructible_v<Result<MoveConstructOnlyItem>>);
    static_assert(std::is_move_assignable_v<Result<MoveConstructOnlyItem>>);

    static_assert(!std::is_copy_constructible_v<Choice<int, PinnedItem>>);
    static_assert(!std::is_copy_assignable_v<Choice<int, PinnedItem>>);
    static_assert(!std::is_move_constructible_v<Choice<int, PinnedItem>>);
    static_assert(!std::is_move_assignable_v<Choice<int, PinnedItem>>);
    static_assert(!std::is_copy_constructible_v<Choice<int, MoveOnlyItem>>);
    static_assert(!std::is_copy_assignable_v<Choice<int, MoveOnlyItem>>);
    static_assert(std::is_move_constructible_v<Choice<int, MoveOnlyItem>>);
    static_assert(std::is_move_assignable_v<Choice<int, MoveOnlyItem>>);
    static_assert(std::is_copy_constructible_v<Choice<int, CopyOnlyItem>>);
    static_assert(std::is_copy_assignable_v<Choice<int, CopyOnlyItem>>);

    static_assert(!std::is_move_constructible_v<SmallVector<PinnedItem, 2>>);
    static_assert(!std::is_move_assignable_v<SmallVector<PinnedItem, 2>>);
    static_assert(std::is_move_constructible_v<SmallVector<PinnedItem, 0>>);
    static_assert(std::is_move_assignable_v<SmallVector<PinnedItem, 0>>);
    static_assert(std::is_move_constructible_v<SmallVector<CopyOnlyItem, 2>>);
    static_assert(std::is_move_assignable_v<SmallVector<CopyOnlyItem, 2>>);

    // Group 2: Optional::Make, nested Optional<Optional<Pinned>>, Choice<int, Optional<Pinned>>.
    PinnedItem::live = 0;
    {
        Optional<PinnedItem> opt = Optional<PinnedItem>::Make(47);
        NOVA_CHECK(context, opt.HasValue() && opt.Value().value == 47 && PinnedItem::live == 1);
        opt.Emplace(53);
        NOVA_CHECK(context, opt.HasValue() && opt.Value().value == 53 && PinnedItem::live == 1);
        opt.Reset();
        NOVA_CHECK(context, !opt.HasValue() && PinnedItem::live == 0);

        Optional<Optional<PinnedItem>> nestedOpt;
        nestedOpt.Emplace();
        nestedOpt.Value().Emplace(91);
        NOVA_CHECK(context, nestedOpt.HasValue() && nestedOpt.Value().HasValue() &&
                                nestedOpt.Value().Value().value == 91 && PinnedItem::live == 1);
        nestedOpt.Emplace();
        NOVA_CHECK(context, nestedOpt.HasValue() && !nestedOpt.Value().HasValue() && PinnedItem::live == 0);

        Choice<int, Optional<PinnedItem>> choice;
        choice.Emplace<1>();
        choice.TryGet<1>()->Emplace(92);
        NOVA_CHECK(context, choice.Index() == 1 && choice.TryGet<1>()->Value().value == 92 && PinnedItem::live == 1);
        choice.Emplace<1>();
        NOVA_CHECK(context, choice.Index() == 1 && !choice.TryGet<1>()->HasValue() && PinnedItem::live == 0);
    }
    NOVA_CHECK(context, PinnedItem::live == 0);

    // Result<CopyOnly> and Result<MoveConstructOnly>.
    {
        CopyOnlyItem c1(10);
        Result<CopyOnlyItem> r1 = Result<CopyOnlyItem>::Success(c1);
        Result<CopyOnlyItem> r2(r1);
        NOVA_CHECK(context, r1.IsOk() && r2.IsOk() && r2.Value().value == 10);
        CopyOnlyItem c2(20);
        Result<CopyOnlyItem> r3 = Result<CopyOnlyItem>::Success(c2);
        r2 = r3;
        NOVA_CHECK(context, r2.IsOk() && r2.Value().value == 20);
        r2 = Result<CopyOnlyItem>::Failure(Error{ErrorCode::NotFound, "Test", "err", 0});
        NOVA_CHECK(context, r2.IsErr() && r2.Code() == ErrorCode::NotFound);

        Result<MoveConstructOnlyItem> rm1 = Result<MoveConstructOnlyItem>::Success(MoveConstructOnlyItem(33));
        Result<MoveConstructOnlyItem> rm2(std::move(rm1));
        NOVA_CHECK(context, rm2.IsOk() && rm2.Value().value == 33);
        rm2 = Result<MoveConstructOnlyItem>::Success(MoveConstructOnlyItem(44));
        NOVA_CHECK(context, rm2.IsOk() && rm2.Value().value == 44);
    }

    // Group 3: Array, SmallVector, Queue with Pinned / CopyOnly / MoveConstructOnly.
    TestAllocator alloc;
    {
        // Pinned: empty Reserve succeeds; populated Reserve fails cleanly without corruption.
        Array<PinnedItem> pinnedArr(alloc.Context());
        NOVA_CHECK(context, pinnedArr.Reserve(2));
        NOVA_CHECK(context, pinnedArr.TryEmplaceBack(11));
        NOVA_CHECK(context, pinnedArr.TryEmplaceBack(22));
        NOVA_CHECK(context, !pinnedArr.Reserve(4));
        NOVA_CHECK(context, pinnedArr.Size() == 2 && pinnedArr[0].value == 11 && pinnedArr[1].value == 22);
        pinnedArr.PopBack();
        NOVA_CHECK(context, pinnedArr.Size() == 1 && PinnedItem::live == 1);
        pinnedArr.Clear();
        NOVA_CHECK(context, pinnedArr.Reserve(4));

        SmallVector<PinnedItem, 2> pinnedSv(alloc.Context());
        NOVA_CHECK(context, pinnedSv.Reserve(4));
        NOVA_CHECK(context, !pinnedSv.IsInline() && pinnedSv.Capacity() == 4);
        NOVA_CHECK(context, pinnedSv.TryEmplaceBack(101) && pinnedSv.TryEmplaceBack(102));
        NOVA_CHECK(context, !pinnedSv.Reserve(8));
        NOVA_CHECK(context, pinnedSv.Size() == 2 && pinnedSv[0].value == 101 && pinnedSv[1].value == 102);

        SmallVector<PinnedItem, 0> pinnedZeroSv(alloc.Context());
        NOVA_CHECK(context, pinnedZeroSv.Reserve(2));
        NOVA_CHECK(context, pinnedZeroSv.TryEmplaceBack(201));
        SmallVector<PinnedItem, 0> pinnedZeroMoved(std::move(pinnedZeroSv));
        NOVA_CHECK(context, pinnedZeroSv.IsEmpty() && pinnedZeroMoved.Size() == 1 && pinnedZeroMoved[0].value == 201);

        // CopyOnly in Array, SmallVector, Queue.
        Array<CopyOnlyItem> copyArr(alloc.Context());
        NOVA_CHECK(context, copyArr.Reserve(2));
        CopyOnlyItem ca(1), cb(2), cc(3);
        NOVA_CHECK(context, copyArr.TryPushBack(ca) && copyArr.TryPushBack(cb));
        NOVA_CHECK(context, copyArr.Reserve(4) && copyArr.TryPushBack(cc));
        SwapRemoveResult sr{};
        NOVA_CHECK(context, copyArr.TrySwapRemove(0, sr) && sr.moved && copyArr.Size() == 2 && copyArr[0].value == 3);

        SmallVector<CopyOnlyItem, 2> copySv(alloc.Context());
        NOVA_CHECK(context, copySv.TryPushBack(ca) && copySv.TryPushBack(cb));
        SmallVector<CopyOnlyItem, 2> copySvMoved(std::move(copySv));
        NOVA_CHECK(context, copySv.IsEmpty() && copySvMoved.Size() == 2 && copySvMoved[0].value == 1 &&
                                copySvMoved[1].value == 2);
        NOVA_CHECK(context, copySvMoved.TrySwapRemove(0, sr) && sr.moved && copySvMoved[0].value == 2);

        Queue<CopyOnlyItem, 4> copyQ;
        NOVA_CHECK(context, copyQ.TryWrite(CopyOnlyItem(77)));
        CopyOnlyItem copyOut(0);
        NOVA_CHECK(context, copyQ.TryRead(copyOut) && copyOut.value == 77);

        // MoveConstructOnly in Array, SmallVector, Queue.
        Array<MoveConstructOnlyItem> mcoArr(alloc.Context());
        NOVA_CHECK(context, mcoArr.Reserve(4));
        NOVA_CHECK(context, mcoArr.TryPushBack(MoveConstructOnlyItem(5)));
        NOVA_CHECK(context, mcoArr.TryPushBack(MoveConstructOnlyItem(6)));
        NOVA_CHECK(context, mcoArr.TryPushBack(MoveConstructOnlyItem(7)));
        NOVA_CHECK(context, mcoArr.TrySwapRemove(0, sr) && sr.moved && mcoArr.Size() == 2 && mcoArr[0].value == 7);

        SmallVector<MoveConstructOnlyItem, 2> mcoSv(alloc.Context());
        NOVA_CHECK(context, mcoSv.TryPushBack(MoveConstructOnlyItem(8)));
        NOVA_CHECK(context, mcoSv.TryPushBack(MoveConstructOnlyItem(9)));
        NOVA_CHECK(context, mcoSv.TrySwapRemove(0, sr) && sr.moved && mcoSv.Size() == 1 && mcoSv[0].value == 9);

        Queue<MoveConstructOnlyItem, 4> mcoQ;
        NOVA_CHECK(context, mcoQ.TryWrite(MoveConstructOnlyItem(88)));
        MoveConstructOnlyItem mcoOut(0);
        NOVA_CHECK(context, mcoQ.TryRead(mcoOut) && mcoOut.value == 88);
    }
    NOVA_CHECK(context, PinnedItem::live == 0 && alloc.ActiveBlocks() == 0);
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
    RunCase(context, "SEQ/ARR self-nested UAF protection, union Result, memcpy and range-for",
            SelfNestedAssignmentAndRangeIterators);
    RunCase(context, "SEQ/ARR constrained traits, Optional::Make, Pinned/CopyOnly/MoveConstructOnly",
            ValueSemanticsConstraintsAndSpecialTypes);
}

} // namespace nova::test

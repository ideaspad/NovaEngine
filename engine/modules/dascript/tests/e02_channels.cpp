#include <reflection.hpp>
#include <limits.h>
#include <stdio.h>
#include <string.h>

bool MeasureE02(int32_t, const char*, int32_t (*)(int32_t, int32_t, bool) noexcept, bool (*)(int32_t) noexcept) noexcept;

namespace {
using namespace nova;

struct Row {
    ReflectionEntityRef owner;
    int64_t angle;
    int32_t dirty;
};

Span<Row> g_pool;
const ClassDB* g_db = nullptr;
const MethodInfo* g_method = nullptr;
enum class Channel { Direct, Ptr, Variant };
Channel g_channel{};

struct FaultAllocatorGate {
    AllocatorContext backing{};
    uint32_t failAfter = 0u;
    bool armed = false;
    uint32_t injectedFailures = 0u;

    void Arm(uint32_t succeedBeforeFail) noexcept {
        failAfter = succeedBeforeFail;
        armed = true;
        injectedFailures = 0u;
    }

    void Disarm() noexcept { armed = false; }

    AllocatorContext Context() noexcept {
        return AllocatorContext{
            this,
            [](void* ctx, size_t bytes, size_t alignment) noexcept -> void* {
                auto* gate = static_cast<FaultAllocatorGate*>(ctx);
                if (gate->armed) {
                    if (gate->failAfter == 0u) {
                        ++gate->injectedFailures;
                        return nullptr;
                    }
                    --gate->failAfter;
                }
                return gate->backing.AllocateRaw(bytes, alignment);
            },
            [](void* ctx, void* ptr, size_t bytes, size_t alignment) noexcept -> bool {
                return static_cast<FaultAllocatorGate*>(ctx)->backing.DeallocateRaw(ptr, bytes, alignment);
            },
            NextAllocatorInstanceId(),
        };
    }
};

int64_t Rotate(void* instance, int64_t delta) {
    auto& row = *static_cast<Row*>(instance);
    ++row.dirty;
    row.angle += delta;
    return row.angle;
}

void PtrThunk(void* instance, const void* const* args, void* out) {
    if (instance == nullptr || args == nullptr || args[0] == nullptr || out == nullptr) {
        return;
    }
    *static_cast<int64_t*>(out) = Rotate(instance, *static_cast<const int64_t*>(args[0]));
}

Result<Variant> VariantThunk(void* instance, Span<const Variant> args) {
    int64_t delta = 0;
    if (instance == nullptr || args.Size() != 1 || !args[0].TryGetInt64(delta)) {
        return Error{ErrorCode::InvalidArgument, "E02", "delta"};
    }
    return Variant::FromInt64(Rotate(instance, delta));
}

ReflectionEntityRef Owner(int32_t index) noexcept {
    return {0x10001u, {static_cast<uint32_t>(index + 1), 1u}};
}

int32_t Update(int32_t index, int32_t delta, bool) noexcept {
    if (index < 0) {
        return -1;
    }
    Row* row = g_pool.TryAccess(static_cast<size_t>(index));
    if (row == nullptr) {
        return -1;
    }
    const CallTarget target{row, row->owner};
    const int64_t input = delta;
    if (g_channel == Channel::Direct) {
        auto result = CallDirect(target, Owner(index), Rotate, input);
        return result ? static_cast<int32_t>(result.Value()) : -1;
    }
    if (g_db == nullptr || g_method == nullptr || !ValidateCallTarget(target, Owner(index))) {
        return -1;
    }
    int64_t output = 0;
    if (g_channel == Channel::Ptr) {
        const PtrArgSlot slot{&input, sizeof(input), alignof(int64_t), VariantType::Int64};
        const PtrReturnSlot out{&output, sizeof(output), alignof(int64_t)};
        if (!InvokePtrCall(*g_method, row, {&slot, 1}, out)) {
            return -1;
        }
    } else {
        const Variant boxed = Variant::FromInt64(input);
        Variant out;
        if (!InvokeVariantCall(*g_db, *g_method, row, {&boxed, 1}, out) || !out.TryGetInt64(output)) {
            return -1;
        }
    }
    return static_cast<int32_t>(output);
}

bool Verify(int32_t count) noexcept {
    if (count < 0) {
        return false;
    }
    const int64_t deltaTotal = int64_t{3} * static_cast<int64_t>(count);
    for (size_t i = 0; i < g_pool.Size(); ++i) {
        if (g_pool[i].dirty != count || g_pool[i].angle != static_cast<int64_t>(i) + deltaTotal) {
            return false;
        }
    }
    return true;
}

bool ParseSize(const char* text, int32_t& out) noexcept {
    if (text == nullptr) {
        return false;
    }
    if (strcmp(text, "1000") == 0) {
        out = 1000;
        return true;
    }
    if (strcmp(text, "10000") == 0) {
        out = 10000;
        return true;
    }
    return false;
}

bool ParseChannel(const char* text, Channel& out) noexcept {
    if (text == nullptr) {
        return false;
    }
    if (strcmp(text, "direct") == 0) {
        out = Channel::Direct;
        return true;
    }
    if (strcmp(text, "ptr") == 0) {
        out = Channel::Ptr;
        return true;
    }
    if (strcmp(text, "variant") == 0) {
        out = Channel::Variant;
        return true;
    }
    return false;
}

bool SetupMethod(AllocatorContext alloc, MethodInfo& method) noexcept {
    method = MethodInfo{};
    method.id = 1;
    method.returnType = VariantType::Int64;
    method.ptrCall = PtrThunk;
    method.variantCall = VariantThunk;
    method.parameters = Array<ParameterInfo>(alloc);
    ParameterInfo parameter;
    parameter.variantType = VariantType::Int64;
    return method.parameters.Reserve(1) && method.parameters.TryPushBack(parameter);
}

bool RunChannelHardeningChecks() noexcept {
    // 1. MeasureE02 invalid-input fail-closed checks.
    if (MeasureE02(0, "direct", Update, Verify) ||
        MeasureE02(-1, "direct", Update, Verify) ||
        MeasureE02(60001, "direct", Update, Verify) ||
        MeasureE02(8, nullptr, Update, Verify) ||
        MeasureE02(8, "", Update, Verify) ||
        MeasureE02(8, "bad channel", Update, Verify) ||
        MeasureE02(8, "bad\nchannel", Update, Verify) ||
        MeasureE02(8, "direct", nullptr, Verify) ||
        MeasureE02(8, "direct", Update, nullptr)) {
        fprintf(stderr, "FAIL e02_channels: MeasureE02 accepted invalid input\n");
        return false;
    }

    // 2. OOM injection on pool & method parameter allocation.
    {
        HeapAllocator oomHeap;
        FaultAllocatorGate gate{oomHeap.Context()};
        const AllocatorContext faultAlloc = gate.Context();
        {
            gate.Arm(0u);
            Array<Row> oomPool(faultAlloc);
            const bool reserved = oomPool.Reserve(16);
            gate.Disarm();
            if (reserved || gate.injectedFailures != 1u || oomPool.Size() != 0u) {
                fprintf(stderr, "FAIL e02_channels: pool OOM not rejected cleanly\n");
                return false;
            }
            gate.Arm(0u);
            MethodInfo oomMethod;
            const bool setupOk = SetupMethod(faultAlloc, oomMethod);
            gate.Disarm();
            if (setupOk || gate.injectedFailures != 1u) {
                fprintf(stderr, "FAIL e02_channels: method parameter OOM not rejected cleanly\n");
                return false;
            }
        }
        if (oomHeap.ActiveCount() != 0u || oomHeap.ActiveBytes() != 0u) {
            fprintf(stderr, "FAIL e02_channels: OOM path leaked memory\n");
            return false;
        }
    }

    // 3. Boundary, invalid-target, wrong-type/arity, and cross-channel determinism checks.
    {
        HeapAllocator checkHeap;
        constexpr int32_t kCount = 16;
        int64_t referenceAngles[kCount]{};
        int32_t referenceDirty[kCount]{};
        bool haveReference = false;

        const Channel channels[3] = {Channel::Direct, Channel::Ptr, Channel::Variant};
        for (int c = 0; c < 3; ++c) {
            {
                ClassDB db(checkHeap.Context());
                MethodInfo method;
                Array<Row> pool(checkHeap.Context());
                if (!SetupMethod(checkHeap.Context(), method) || !pool.Reserve(kCount)) {
                    return false;
                }
                for (int32_t i = 0; i < kCount; ++i) {
                    if (!pool.TryPushBack({Owner(i), i, 0})) {
                        return false;
                    }
                }
                g_channel = channels[c];
                g_db = &db;
                g_method = &method;
                g_pool = pool.AsSpan();

                // Out-of-bounds indices must fail closed without mutating any row.
                if (Update(-1, 3, false) != -1 || Update(INT32_MIN, 3, false) != -1 ||
                    Update(kCount, 3, false) != -1 || Update(INT32_MAX, 3, false) != -1 || !Verify(0)) {
                    fprintf(stderr, "FAIL e02_channels: OOB Update violated invariant\n");
                    g_pool = {};
                    g_method = nullptr;
                    g_db = nullptr;
                    return false;
                }

                // Wrong owner world / generation / null instance must fail closed without mutation.
                Row& row0 = pool.Data()[0];
                const ReflectionEntityRef wrongWorld{0x20002u, row0.owner.handle};
                const ReflectionEntityRef wrongGen{row0.owner.worldKey, {row0.owner.handle.index, 2u}};
                const CallTarget validTarget{&row0, row0.owner};
                const CallTarget nullTarget{nullptr, row0.owner};
                if (CallDirect(validTarget, wrongWorld, Rotate, int64_t{5}) ||
                    CallDirect(validTarget, wrongGen, Rotate, int64_t{5}) ||
                    CallDirect(nullTarget, row0.owner, Rotate, int64_t{5}) ||
                    ValidateCallTarget(validTarget, wrongWorld) ||
                    ValidateCallTarget(validTarget, wrongGen) ||
                    ValidateCallTarget(nullTarget, row0.owner)) {
                    fprintf(stderr, "FAIL e02_channels: invalid target accepted\n");
                    g_pool = {};
                    g_method = nullptr;
                    g_db = nullptr;
                    return false;
                }

                // Wrong Ptr / Variant argument counts and types must fail closed without mutation.
                int64_t outVal = 0;
                const int64_t goodArg = 3;
                const int32_t wrongWidthArg = 3;
                const PtrArgSlot badTypeSlot{&goodArg, sizeof(goodArg), alignof(int64_t), VariantType::Bool};
                const PtrArgSlot badSizeSlot{&wrongWidthArg, sizeof(wrongWidthArg), alignof(int32_t), VariantType::Int64};
                const PtrReturnSlot goodOut{&outVal, sizeof(outVal), alignof(int64_t)};
                const PtrReturnSlot badOut{nullptr, 0, 1};
                const Variant badVar = Variant::FromBool(true);
                const Variant twoVars[2] = {Variant::FromInt64(3), Variant::FromInt64(4)};
                Variant varOut;
                if (InvokePtrCall(method, &row0, {}, goodOut) ||
                    InvokePtrCall(method, &row0, {&badTypeSlot, 1}, goodOut) ||
                    InvokePtrCall(method, &row0, {&badSizeSlot, 1}, goodOut) ||
                    InvokePtrCall(method, &row0, {&badTypeSlot, 1}, badOut) ||
                    InvokeVariantCall(db, method, &row0, {}, varOut) ||
                    InvokeVariantCall(db, method, &row0, {&badVar, 1}, varOut) ||
                    InvokeVariantCall(db, method, &row0, {twoVars, 2}, varOut) ||
                    !Verify(0)) {
                    fprintf(stderr, "FAIL e02_channels: invalid ptr/variant call accepted\n");
                    g_pool = {};
                    g_method = nullptr;
                    g_db = nullptr;
                    return false;
                }

                // Deterministic multi-round execution across all 3 channels must match bit-for-bit.
                for (int round = 1; round <= 4; ++round) {
                    for (int32_t i = 0; i < kCount; ++i) {
                        const int32_t expected = i + 3 * round;
                        if (Update(i, 3, (round & 1) != 0) != expected) {
                            fprintf(stderr, "FAIL e02_channels: unexpected channel result\n");
                            g_pool = {};
                            g_method = nullptr;
                            g_db = nullptr;
                            return false;
                        }
                    }
                    if (!Verify(round)) {
                        fprintf(stderr, "FAIL e02_channels: Verify failed at round %d\n", round);
                        g_pool = {};
                        g_method = nullptr;
                        g_db = nullptr;
                        return false;
                    }
                }

                if (Verify(-1) || Verify(3)) {
                    fprintf(stderr, "FAIL e02_channels: Verify accepted wrong round count\n");
                    g_pool = {};
                    g_method = nullptr;
                    g_db = nullptr;
                    return false;
                }

                for (int32_t i = 0; i < kCount; ++i) {
                    if (!haveReference) {
                        referenceAngles[i] = pool.Data()[i].angle;
                        referenceDirty[i] = pool.Data()[i].dirty;
                    } else if (pool.Data()[i].angle != referenceAngles[i] ||
                               pool.Data()[i].dirty != referenceDirty[i]) {
                        fprintf(stderr, "FAIL e02_channels: channel determinism divergence\n");
                        g_pool = {};
                        g_method = nullptr;
                        g_db = nullptr;
                        return false;
                    }
                }
                haveReference = true;

                // Perturbation detection check.
                pool.Data()[kCount - 1].angle += 1;
                if (Verify(4)) {
                    fprintf(stderr, "FAIL e02_channels: Verify missed perturbed row\n");
                    g_pool = {};
                    g_method = nullptr;
                    g_db = nullptr;
                    return false;
                }

                g_pool = {};
                g_method = nullptr;
                g_db = nullptr;
            }
            if (checkHeap.ActiveCount() != 0u || checkHeap.ActiveBytes() != 0u) {
                fprintf(stderr, "FAIL e02_channels: check iteration leaked memory\n");
                return false;
            }
        }
    }
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && strcmp(argv[1], "--self-test") == 0) {
        if (!RunChannelHardeningChecks()) {
            return 1;
        }
        printf("OK E02-CHANNELS-SELF-TEST boundary=1 oom=1 determinism=1 leaks=0\n");
        return 0;
    }
    if (argc != 3) {
        fprintf(stderr, "usage: nova_e02_channels <1000|10000> <direct|ptr|variant>\n");
        return 1;
    }
    int32_t n = 0;
    Channel channel{};
    if (!ParseSize(argv[1], n) || !ParseChannel(argv[2], channel)) {
        fprintf(stderr, "invalid E02 channel arguments: size=%s channel=%s\n", argv[1], argv[2]);
        return 1;
    }
    if (!RunChannelHardeningChecks()) {
        return 1;
    }
    HeapAllocator heap;
    bool ok = false;
    {
        ClassDB db(heap.Context());
        MethodInfo method;
        Array<Row> pool(heap.Context());
        if (!SetupMethod(heap.Context(), method) || !pool.Reserve(static_cast<size_t>(n))) {
            return 1;
        }
        for (int32_t i = 0; i < n; ++i) {
            if (!pool.TryPushBack({Owner(i), i, 0})) {
                return 1;
            }
        }
        g_channel = channel;
        g_db = &db;
        g_method = &method;
        g_pool = pool.AsSpan();
        ok = MeasureE02(n, argv[2], Update, Verify);
        g_pool = {};
        g_method = nullptr;
        g_db = nullptr;
    }
    return ok && heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u ? 0 : 1;
}

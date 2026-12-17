#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <utility>

#include "test_harness.hpp"

namespace nova::test {

namespace {

struct ActorState {
    int64_t score = 0;
    int64_t kind = 0;
    int32_t calls = 0;
    uint32_t dirtyFlags = 0;
    int64_t checksum = 0;
    bool failNext = false;
};

bool SameActorState(const ActorState& left, const ActorState& right) noexcept {
    return left.score == right.score && left.kind == right.kind && left.calls == right.calls &&
           left.dirtyFlags == right.dirtyFlags && left.checksum == right.checksum;
}

int64_t AddScoreImpl(ActorState* state, int64_t delta, int64_t bonus, int64_t cap) {
    state->calls += 1;
    state->score += delta + bonus;
    if (state->score > cap) {
        state->score = cap;
    }
    state->dirtyFlags |= 1u;
    state->checksum = state->score * 31 + state->calls;
    return state->score;
}

int64_t AddScoreDirect(void* instance, int64_t delta, int64_t bonus, int64_t cap) {
    return AddScoreImpl(static_cast<ActorState*>(instance), delta, bonus, cap);
}

void AddScorePtrCall(void* instance, const void* const* rawArgs, void* rawRet) {
    const int64_t delta = *static_cast<const int64_t*>(rawArgs[0]);
    const int64_t bonus = *static_cast<const int64_t*>(rawArgs[1]);
    const int64_t cap = *static_cast<const int64_t*>(rawArgs[2]);
    *static_cast<int64_t*>(rawRet) = AddScoreImpl(static_cast<ActorState*>(instance), delta, bonus, cap);
}

Result<Variant> AddScoreVariantCall(void* instance, Span<const Variant> args) {
    ActorState* state = static_cast<ActorState*>(instance);
    if (state->failNext) {
        state->failNext = false;
        return Result<Variant>::Failure(
                Error{ErrorCode::InternalError, StringView("Reflection.CallTest"), StringView("injected failure"), 0});
    }
    int64_t delta = 0;
    int64_t bonus = 0;
    int64_t cap = 0;
    if (args.Size() != 3 || !args[0].TryGetInt64(delta) || !args[1].TryGetInt64(bonus) ||
        !args[2].TryGetInt64(cap)) {
        return Result<Variant>::Failure(Error{ErrorCode::InvalidArgument, StringView("Reflection.CallTest"),
                                               StringView("bad thunk arguments"), 0});
    }
    return Result<Variant>::Success(Variant::FromInt64(AddScoreImpl(state, delta, bonus, cap)));
}

Result<Variant> SetKindVariantCall(void* instance, Span<const Variant> args) {
    ActorState* state = static_cast<ActorState*>(instance);
    int64_t kind = 0;
    if (args.Size() != 1 || !args[0].TryGetInt64(kind)) {
        return Result<Variant>::Failure(Error{ErrorCode::InvalidArgument, StringView("Reflection.CallTest"),
                                               StringView("bad set_kind arguments"), 0});
    }
    state->kind = kind;
    state->calls += 1;
    state->dirtyFlags |= 2u;
    state->checksum = state->score * 31 + state->calls;
    return Result<Variant>::Success(Variant::FromInt64(kind));
}

Result<Variant> SpawnVariantCall(void* instance, Span<const Variant> args) {
    ActorState* state = static_cast<ActorState*>(instance);
    int64_t kind = 0;
    int64_t count = 0;
    if (args.Size() != 2 || !args[0].TryGetInt64(kind) || !args[1].TryGetInt64(count)) {
        return Result<Variant>::Failure(Error{ErrorCode::InvalidArgument, StringView("Reflection.CallTest"),
                                               StringView("bad spawn arguments"), 0});
    }
    state->kind = kind;
    state->score += count;
    state->calls += 1;
    state->dirtyFlags |= 4u;
    state->checksum = state->score * 31 + state->calls;
    return Result<Variant>::Success(Variant::FromInt64(state->score + state->kind));
}

Result<Variant> ScaleIntVariantCall(void* instance, Span<const Variant> args) {
    ActorState* state = static_cast<ActorState*>(instance);
    int64_t factor = 0;
    if (args.Size() != 1 || !args[0].TryGetInt64(factor)) {
        return Result<Variant>::Failure(Error{ErrorCode::InvalidArgument, StringView("Reflection.CallTest"),
                                               StringView("bad scale int arguments"), 0});
    }
    state->score *= factor;
    state->calls += 1;
    state->dirtyFlags |= 8u;
    state->checksum = state->score * 31 + state->calls;
    return Result<Variant>::Success(Variant::FromInt64(state->score));
}

Result<Variant> ScaleFloatVariantCall(void* instance, Span<const Variant> args) {
    ActorState* state = static_cast<ActorState*>(instance);
    double factor = 0.0;
    if (args.Size() != 1 || !args[0].TryGetFloat64(factor)) {
        return Result<Variant>::Failure(Error{ErrorCode::InvalidArgument, StringView("Reflection.CallTest"),
                                               StringView("bad scale float arguments"), 0});
    }
    state->score = static_cast<int64_t>(static_cast<double>(state->score) * factor);
    state->calls += 1;
    state->dirtyFlags |= 16u;
    state->checksum = state->score * 31 + state->calls;
    return Result<Variant>::Success(Variant::FromInt64(state->score));
}

Result<Variant> FailVariantCall(void* /*instance*/, Span<const Variant> /*args*/) {
    return Result<Variant>::Failure(
            Error{ErrorCode::InternalError, StringView("Reflection.CallTest"), StringView("injected failure"), 0});
}

Result<Variant> WrongReturnVariantCall(void* /*instance*/, Span<const Variant> /*args*/) {
    return Result<Variant>::Success(Variant::FromBool(true));
}

ParameterInfo MakeCallParameter(ClassDB& db, const char* name, VariantType type) {
    ParameterInfo parameter;
    parameter.name = Name(db, name);
    parameter.variantType = type;
    return parameter;
}

bool AddCallParameter(MethodInfo& method, const ParameterInfo& parameter) {
    return method.parameters.Reserve(method.parameters.Size() + 1) && method.parameters.TryPushBack(parameter);
}

MethodInfo MakeCallMethod(ClassDB& db, const char* name, VariantType returnType) {
    MethodInfo method;
    method.name = Name(db, name);
    method.returnType = returnType;
    method.parameters = Array<ParameterInfo>(db.Allocator());
    return method;
}

bool AddCallMethod(TypeInfo& info, MethodInfo&& method) {
    return info.methods.Reserve(info.methods.Size() + 1) && info.methods.TryPushBack(std::move(method));
}

bool RegisterActorSchema(ClassDB& db, TypeID& outTypeId) {
    EnumInfo kindEnum;
    kindEnum.enumGuid = 101;
    kindEnum.name = Name(db, "EntityKind");
    kindEnum.values = Array<EnumValueInfo>(db.Allocator());
    const char* names[3] = {"Player", "Enemy", "Boss"};
    const int64_t numbers[3] = {1, 2, 4};
    for (int i = 0; i < 3; ++i) {
        EnumValueInfo value;
        value.name = Name(db, names[i]);
        value.value = numbers[i];
        if (!kindEnum.values.Reserve(kindEnum.values.Size() + 1) || !kindEnum.values.TryPushBack(value)) {
            return false;
        }
    }
    if (db.RegisterEnum(kindEnum).IsErr()) {
        return false;
    }
    TypeInfo actor;
    actor.typeGuid = 6001;
    actor.name = Name(db, "Actor");
    actor.size = 48;
    actor.alignment = 8;
    actor.isTriviallyRelocatable = true;
    actor.properties = Array<PropertyInfo>(db.Allocator());
    actor.methods = Array<MethodInfo>(db.Allocator());
    actor.signals = Array<SignalInfo>(db.Allocator());

    MethodInfo addScore = MakeCallMethod(db, "add_score", VariantType::Int64);
    (void)AddCallParameter(addScore, MakeCallParameter(db, "delta", VariantType::Int64));
    ParameterInfo bonus = MakeCallParameter(db, "bonus", VariantType::Int64);
    bonus.hasDefaultValue = true;
    bonus.defaultValue = Variant::FromInt64(5);
    (void)AddCallParameter(addScore, bonus);
    ParameterInfo cap = MakeCallParameter(db, "cap", VariantType::Int64);
    cap.hasDefaultValue = true;
    cap.defaultValue = Variant::FromInt64(100);
    (void)AddCallParameter(addScore, cap);
    addScore.variantCall = &AddScoreVariantCall;
    addScore.ptrCall = &AddScorePtrCall;
    (void)AddCallMethod(actor, std::move(addScore));

    MethodInfo setKind = MakeCallMethod(db, "set_kind", VariantType::Int64);
    ParameterInfo kindParameter = MakeCallParameter(db, "kind", VariantType::Int64);
    kindParameter.enumTypeGuid = 101;
    (void)AddCallParameter(setKind, kindParameter);
    setKind.variantCall = &SetKindVariantCall;
    (void)AddCallMethod(actor, std::move(setKind));

    MethodInfo spawn = MakeCallMethod(db, "spawn", VariantType::Int64);
    ParameterInfo spawnKind = MakeCallParameter(db, "kind", VariantType::Int64);
    spawnKind.enumTypeGuid = 101;
    spawnKind.hasDefaultValue = true;
    spawnKind.defaultValue = Variant::FromInt64(1);
    (void)AddCallParameter(spawn, spawnKind);
    ParameterInfo spawnCount = MakeCallParameter(db, "count", VariantType::Int64);
    spawnCount.hasDefaultValue = true;
    spawnCount.defaultValue = Variant::FromInt64(1);
    (void)AddCallParameter(spawn, spawnCount);
    spawn.variantCall = &SpawnVariantCall;
    (void)AddCallMethod(actor, std::move(spawn));

    MethodInfo scaleInt = MakeCallMethod(db, "scale", VariantType::Int64);
    (void)AddCallParameter(scaleInt, MakeCallParameter(db, "factor", VariantType::Int64));
    scaleInt.variantCall = &ScaleIntVariantCall;
    (void)AddCallMethod(actor, std::move(scaleInt));

    MethodInfo scaleFloat = MakeCallMethod(db, "scale", VariantType::Int64);
    (void)AddCallParameter(scaleFloat, MakeCallParameter(db, "factor", VariantType::Float64));
    scaleFloat.variantCall = &ScaleFloatVariantCall;
    (void)AddCallMethod(actor, std::move(scaleFloat));

    MethodInfo failCall = MakeCallMethod(db, "fail_call", VariantType::Int64);
    (void)AddCallParameter(failCall, MakeCallParameter(db, "delta", VariantType::Int64));
    failCall.variantCall = &FailVariantCall;
    (void)AddCallMethod(actor, std::move(failCall));

    MethodInfo wrongReturn = MakeCallMethod(db, "wrong_return", VariantType::Int64);
    wrongReturn.variantCall = &WrongReturnVariantCall;
    (void)AddCallMethod(actor, std::move(wrongReturn));

    const Result<TypeID> registered = db.RegisterType(actor);
    if (registered.IsErr()) {
        return false;
    }
    outTypeId = registered.Value();
    return true;
}

const MethodInfo* FindMethodByName(const TypeInfo* type, const char* name, size_t parameterCount,
                                   VariantType firstParameterType, bool checkFirstParameter) {
    if (type == nullptr) {
        return nullptr;
    }
    for (size_t i = 0; i < type->methods.Size(); ++i) {
        const MethodInfo* method = type->methods.TryGet(i);
        if (method->name.View() != StringView(name) || method->parameters.Size() != parameterCount) {
            continue;
        }
        if (checkFirstParameter && parameterCount > 0 &&
            method->parameters.TryGet(0)->variantType != firstParameterType) {
            continue;
        }
        return method;
    }
    return nullptr;
}

void Call01DirectCallBaseline(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB db(allocator.Context());
        TypeID typeId = 0;
        NOVA_CHECK(context, RegisterActorSchema(db, typeId));
        const TypeInfo* type = db.FindById(typeId);
        NOVA_CHECK(context, type != nullptr && FindMethodByName(type, "add_score", 3, VariantType::Nil, false) != nullptr);
        const ReflectionEntityRef expected{0x0000000000010001ULL, ReflectionEntityHandle{7, 3}};
        ActorState state;
        const CallTarget target{&state, expected};
        const Result<int64_t> result =
                CallDirect(target, expected, &AddScoreDirect, int64_t(10), int64_t(5), int64_t(100));
        NOVA_CHECK(context, result.IsOk() && result.Value() == 15);
        NOVA_CHECK(context, state.score == 15 && state.calls == 1 && state.dirtyFlags == 1u);
        NOVA_CHECK(context, state.checksum == 15 * 31 + 1);
        const ActorState afterValid = state;

        const CallTarget staleTarget{&state, ReflectionEntityRef{expected.worldKey, ReflectionEntityHandle{7, 4}}};
        NOVA_CHECK(context, CallDirect(staleTarget, expected, &AddScoreDirect, int64_t(10), int64_t(5), int64_t(100))
                                    .IsErr());
        NOVA_CHECK(context, SameActorState(state, afterValid));
        const CallTarget wrongWorld{&state, ReflectionEntityRef{0x0000000000020001ULL, expected.handle}};
        NOVA_CHECK(context, CallDirect(wrongWorld, expected, &AddScoreDirect, int64_t(10), int64_t(5), int64_t(100))
                                    .IsErr());
        NOVA_CHECK(context, SameActorState(state, afterValid));
        const CallTarget nullInstance{nullptr, expected};
        NOVA_CHECK(context, CallDirect(nullInstance, expected, &AddScoreDirect, int64_t(10), int64_t(5), int64_t(100))
                                    .IsErr());
        NOVA_CHECK(context, SameActorState(state, afterValid));
        const CallTarget wrongIndex{&state, ReflectionEntityRef{expected.worldKey, ReflectionEntityHandle{8, 3}}};
        NOVA_CHECK(context, CallDirect(wrongIndex, expected, &AddScoreDirect, int64_t(10), int64_t(5), int64_t(100))
                                    .IsErr());
        NOVA_CHECK(context, SameActorState(state, afterValid));
        const ReflectionEntityRef invalidExpected{};
        NOVA_CHECK(context, CallDirect(target, invalidExpected, &AddScoreDirect, int64_t(10), int64_t(5), int64_t(100))
                                    .IsErr());
        NOVA_CHECK(context, SameActorState(state, afterValid));
        int64_t (*nullFunction)(void*, int64_t, int64_t, int64_t) = nullptr;
        NOVA_CHECK(context, CallDirect(target, expected, nullFunction, int64_t(10), int64_t(5), int64_t(100)).IsErr());
        NOVA_CHECK(context, SameActorState(state, afterValid));
        const Result<int64_t> second =
                CallDirect(target, expected, &AddScoreDirect, int64_t(1), int64_t(0), int64_t(100));
        NOVA_CHECK(context, second.IsOk() && second.Value() == 16 && state.calls == 2);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Call02PtrCallMatchesDirectAndRejectsBadSlots(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB db(allocator.Context());
        TypeID typeId = 0;
        NOVA_CHECK(context, RegisterActorSchema(db, typeId));
        const TypeInfo* type = db.FindById(typeId);
        const MethodInfo* addScore = FindMethodByName(type, "add_score", 3, VariantType::Nil, false);
        const MethodInfo* setKind = FindMethodByName(type, "set_kind", 1, VariantType::Nil, false);
        NOVA_CHECK(context, addScore != nullptr && setKind != nullptr);
        if (addScore == nullptr || setKind == nullptr) {
            return;
        }
        const ReflectionEntityRef expected{0x0000000000010001ULL, ReflectionEntityHandle{7, 3}};
        ActorState directState;
        const Result<int64_t> direct = CallDirect(CallTarget{&directState, expected}, expected, &AddScoreDirect,
                                                   int64_t(10), int64_t(5), int64_t(100));
        NOVA_CHECK(context, direct.IsOk() && direct.Value() == 15);

        ActorState ptrState;
        int64_t delta = 10;
        int64_t bonus = 5;
        int64_t cap = 100;
        int64_t pointerResult = 0;
        PtrArgSlot slots[3] = {
                {&delta, sizeof(delta), alignof(int64_t), VariantType::Int64},
                {&bonus, sizeof(bonus), alignof(int64_t), VariantType::Int64},
                {&cap, sizeof(cap), alignof(int64_t), VariantType::Int64},
        };
        const PtrReturnSlot returnSlot{&pointerResult, sizeof(pointerResult), alignof(int64_t)};
        const Result<void> ptrCall = InvokePtrCall(*addScore, &ptrState, Span<const PtrArgSlot>(slots, 3), returnSlot);
        NOVA_CHECK(context, ptrCall.IsOk() && pointerResult == 15);
        NOVA_CHECK(context, SameActorState(directState, ptrState));
        NOVA_CHECK(context, ptrState.calls == 1 && ptrState.score == 15 && ptrState.dirtyFlags == 1u);

        ActorState badState;
        int64_t badResult = 999;
        const PtrReturnSlot badReturn{&badResult, sizeof(badResult), alignof(int64_t)};
        PtrArgSlot badSlots[3] = {slots[0], slots[1], slots[2]};
        auto expectRejected = [&](const PtrArgSlot* argumentSlots, size_t slotCount, const PtrReturnSlot& retSlot,
                                  const MethodInfo* method) {
            const Result<void> call =
                    InvokePtrCall(*method, &badState, Span<const PtrArgSlot>(argumentSlots, slotCount), retSlot);
            NOVA_CHECK(context, call.IsErr());
            NOVA_CHECK(context, badState.calls == 0 && badState.score == 0 && badResult == 999);
        };
        badSlots[1].type = VariantType::Float64;
        expectRejected(badSlots, 3, badReturn, addScore);
        badSlots[1].type = VariantType::Int64;
        badSlots[0].sizeBytes = 4;
        expectRejected(badSlots, 3, badReturn, addScore);
        badSlots[0].sizeBytes = sizeof(int64_t);
        badSlots[0].alignment = 1;
        expectRejected(badSlots, 3, badReturn, addScore);
        badSlots[0].alignment = alignof(int64_t);
        alignas(int64_t) unsigned char rawBuffer[32] = {};
        const size_t badOffsets[3] = {1, 2, 4};
        for (size_t offsetIndex = 0; offsetIndex < 3; ++offsetIndex) {
            const size_t offset = badOffsets[offsetIndex];
            memcpy(rawBuffer + offset, &delta, sizeof(delta));
            PtrArgSlot misalignedSlot{rawBuffer + offset, sizeof(int64_t), alignof(int64_t), VariantType::Int64};
            badSlots[0] = misalignedSlot;
            expectRejected(badSlots, 3, badReturn, addScore);
        }
        badSlots[0] = slots[0];
        badSlots[0].data = nullptr;
        expectRejected(badSlots, 3, badReturn, addScore);
        badSlots[0] = slots[0];
        expectRejected(badSlots, 2, badReturn, addScore);
        PtrReturnSlot nullReturn{nullptr, sizeof(int64_t), alignof(int64_t)};
        expectRejected(badSlots, 3, nullReturn, addScore);
        PtrReturnSlot smallReturn{&badResult, 4, alignof(int64_t)};
        expectRejected(badSlots, 3, smallReturn, addScore);
        for (size_t offsetIndex = 0; offsetIndex < 3; ++offsetIndex) {
            PtrReturnSlot misalignedReturn{rawBuffer + badOffsets[offsetIndex], sizeof(int64_t), alignof(int64_t)};
            expectRejected(badSlots, 3, misalignedReturn, addScore);
        }
        const Result<void> nullThunkCall =
                InvokePtrCall(*setKind, &badState, Span<const PtrArgSlot>(), badReturn);
        NOVA_CHECK(context, nullThunkCall.IsErr() && nullThunkCall.Code() == ErrorCode::UnsupportedPlatform);
        NOVA_CHECK(context, badState.calls == 0 && badResult == 999);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Call03VariantCallAndDefaults(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB db(allocator.Context());
        TypeID typeId = 0;
        NOVA_CHECK(context, RegisterActorSchema(db, typeId));
        const TypeInfo* type = db.FindById(typeId);
        const MethodInfo* addScore = FindMethodByName(type, "add_score", 3, VariantType::Nil, false);
        const MethodInfo* setKind = FindMethodByName(type, "set_kind", 1, VariantType::Nil, false);
        const MethodInfo* spawn = FindMethodByName(type, "spawn", 2, VariantType::Nil, false);
        const MethodInfo* failCall = FindMethodByName(type, "fail_call", 1, VariantType::Nil, false);
        const MethodInfo* wrongReturn = FindMethodByName(type, "wrong_return", 0, VariantType::Nil, false);
        const MethodInfo* scaleInt = FindMethodByName(type, "scale", 1, VariantType::Int64, true);
        const MethodInfo* scaleFloat = FindMethodByName(type, "scale", 1, VariantType::Float64, true);
        NOVA_CHECK(context, addScore != nullptr && setKind != nullptr && spawn != nullptr && failCall != nullptr &&
                               wrongReturn != nullptr && scaleInt != nullptr && scaleFloat != nullptr);
        if (addScore == nullptr || setKind == nullptr || spawn == nullptr || failCall == nullptr ||
            wrongReturn == nullptr || scaleInt == nullptr || scaleFloat == nullptr) {
            return;
        }
        NOVA_CHECK(context, addScore->parameters.TryGet(1)->hasDefaultValue &&
                               addScore->parameters.TryGet(2)->hasDefaultValue);
        NOVA_CHECK(context, addScore->parameters.TryGet(1)->defaultValue.Type() == VariantType::Int64);
        NOVA_CHECK(context, spawn->parameters.TryGet(0)->enumTypeGuid == 101 &&
                               spawn->parameters.TryGet(1)->hasDefaultValue);

        {
            ActorState state;
            Variant args[3] = {Variant::FromInt64(10), Variant(), Variant()};
            Variant out = Variant::FromInt64(999);
            const Result<void> call = InvokeVariantCall(db, *addScore, &state, Span<const Variant>(args, 1), out);
            int64_t result = 0;
            NOVA_CHECK(context, call.IsOk() && out.Type() == VariantType::Int64 && out.TryGetInt64(result) &&
                                   result == 15);
            NOVA_CHECK(context, state.score == 15 && state.calls == 1);
        }
        {
            ActorState state;
            Variant args[2] = {Variant::FromInt64(10), Variant::FromInt64(10)};
            Variant out;
            const Result<void> call = InvokeVariantCall(db, *addScore, &state, Span<const Variant>(args, 2), out);
            int64_t result = 0;
            NOVA_CHECK(context, call.IsOk() && out.TryGetInt64(result) && result == 20);
            NOVA_CHECK(context, state.score == 20 && state.calls == 1);
        }
        {
            ActorState state;
            Variant args[3] = {Variant::FromInt64(10), Variant::FromInt64(10), Variant::FromInt64(12)};
            Variant out;
            const Result<void> call = InvokeVariantCall(db, *addScore, &state, Span<const Variant>(args, 3), out);
            int64_t result = 0;
            NOVA_CHECK(context, call.IsOk() && out.TryGetInt64(result) && result == 12);
            NOVA_CHECK(context, state.score == 12 && state.calls == 1);
        }
        {
            ActorState state;
            Variant out = Variant::FromInt64(999);
            const Result<void> noArgs = InvokeVariantCall(db, *addScore, &state, Span<const Variant>(), out);
            int64_t sentinel = 0;
            NOVA_CHECK(context, noArgs.IsErr() && noArgs.Code() == ErrorCode::InvalidArgument);
            NOVA_CHECK(context, out.Type() == VariantType::Int64 && out.TryGetInt64(sentinel) && sentinel == 999);
            NOVA_CHECK(context, state.calls == 0 && state.score == 0);
            Variant fourArgs[4] = {Variant::FromInt64(1), Variant::FromInt64(1), Variant::FromInt64(1),
                                   Variant::FromInt64(1)};
            const Result<void> tooMany =
                    InvokeVariantCall(db, *addScore, &state, Span<const Variant>(fourArgs, 4), out);
            NOVA_CHECK(context, tooMany.IsErr() && out.TryGetInt64(sentinel) && sentinel == 999);
            Variant wrongType[1] = {Variant::FromFloat64(10.0)};
            const Result<void> typeMismatch =
                    InvokeVariantCall(db, *addScore, &state, Span<const Variant>(wrongType, 1), out);
            NOVA_CHECK(context, typeMismatch.IsErr() && typeMismatch.Code() == ErrorCode::InvalidArgument);
            NOVA_CHECK(context, out.TryGetInt64(sentinel) && sentinel == 999);
            NOVA_CHECK(context, state.calls == 0);
            const Result<void> nullInstance = InvokeVariantCall(db, *addScore, nullptr, Span<const Variant>(), out);
            NOVA_CHECK(context, nullInstance.IsErr() && out.TryGetInt64(sentinel) && sentinel == 999);
            Variant validArg[1] = {Variant::FromInt64(10)};
            state.failNext = true;
            const Result<void> thunkFailure =
                    InvokeVariantCall(db, *addScore, &state, Span<const Variant>(validArg, 1), out);
            NOVA_CHECK(context, thunkFailure.IsErr() && thunkFailure.Code() == ErrorCode::InternalError);
            NOVA_CHECK(context, out.TryGetInt64(sentinel) && sentinel == 999);
            NOVA_CHECK(context, state.calls == 0 && state.score == 0 && !state.failNext);
            const Result<void> wrongReturnCall =
                    InvokeVariantCall(db, *wrongReturn, &state, Span<const Variant>(), out);
            NOVA_CHECK(context, wrongReturnCall.IsErr() &&
                                   wrongReturnCall.Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, out.TryGetInt64(sentinel) && sentinel == 999);
            MethodInfo noThunk;
            noThunk.name = Name(db, "no_thunk");
            noThunk.parameters = Array<ParameterInfo>(db.Allocator());
            const Result<void> missingThunk =
                    InvokeVariantCall(db, noThunk, &state, Span<const Variant>(), out);
            NOVA_CHECK(context, missingThunk.IsErr() &&
                                   missingThunk.Code() == ErrorCode::UnsupportedPlatform);
            NOVA_CHECK(context, out.TryGetInt64(sentinel) && sentinel == 999);

            // Invalid poked-tag argument must be rejected on both exact-arg fast path and defaults path.
            Variant invalidFastArgs[3] = {Variant::FromInt64(1), Variant::FromInt64(2), Variant::FromInt64(3)};
            reinterpret_cast<unsigned char*>(&invalidFastArgs[2])[0] = 250;
            const Result<void> invalidFastCall =
                    InvokeVariantCall(db, *addScore, &state, Span<const Variant>(invalidFastArgs, 3), out);
            NOVA_CHECK(context, invalidFastCall.IsErr() && invalidFastCall.Code() == ErrorCode::InvalidArgument &&
                                   invalidFastCall.GetError().position == 2u);
            NOVA_CHECK(context, out.TryGetInt64(sentinel) && sentinel == 999 && state.calls == 0);
            invalidFastArgs[2].SetNil();

            Variant invalidDefaultArgs[1] = {Variant::FromInt64(1)};
            reinterpret_cast<unsigned char*>(&invalidDefaultArgs[0])[0] = 250;
            const Result<void> invalidDefaultCall =
                    InvokeVariantCall(db, *addScore, &state, Span<const Variant>(invalidDefaultArgs, 1), out);
            NOVA_CHECK(context, invalidDefaultCall.IsErr() &&
                                   invalidDefaultCall.Code() == ErrorCode::InvalidArgument &&
                                   invalidDefaultCall.GetError().position == 0u);
            NOVA_CHECK(context, out.TryGetInt64(sentinel) && sentinel == 999 && state.calls == 0);
            invalidDefaultArgs[0].SetNil();
        }
        {
            ActorState state;
            Variant out = Variant::FromInt64(999);
            Variant invalidEnum[1] = {Variant::FromInt64(3)};
            const Result<void> invalidCall =
                    InvokeVariantCall(db, *setKind, &state, Span<const Variant>(invalidEnum, 1), out);
            int64_t sentinel = 0;
            NOVA_CHECK(context, invalidCall.IsErr() && invalidCall.Code() == ErrorCode::InvalidArgument);
            NOVA_CHECK(context, out.TryGetInt64(sentinel) && sentinel == 999);
            NOVA_CHECK(context, state.calls == 0 && state.kind == 0);
            Variant validEnum[1] = {Variant::FromInt64(2)};
            const Result<void> validCall =
                    InvokeVariantCall(db, *setKind, &state, Span<const Variant>(validEnum, 1), out);
            NOVA_CHECK(context, validCall.IsOk() && out.TryGetInt64(sentinel) && sentinel == 2);
            NOVA_CHECK(context, state.kind == 2 && state.calls == 1);
            Variant secondEnum[1] = {Variant::FromInt64(4)};
            const Result<void> secondCall =
                    InvokeVariantCall(db, *setKind, &state, Span<const Variant>(secondEnum, 1), out);
            NOVA_CHECK(context, secondCall.IsOk() && out.TryGetInt64(sentinel) && sentinel == 4);
            NOVA_CHECK(context, state.kind == 4 && state.calls == 2);
            Variant zeroEnum[1] = {Variant::FromInt64(0)};
            NOVA_CHECK(context, InvokeVariantCall(db, *setKind, &state, Span<const Variant>(zeroEnum, 1), out).IsErr());
            NOVA_CHECK(context, state.kind == 4 && state.calls == 2);
        }
        {
            ActorState state;
            Variant out = Variant::FromInt64(999);
            const Result<void> spawnDefault =
                    InvokeVariantCall(db, *spawn, &state, Span<const Variant>(), out);
            int64_t result = 0;
            NOVA_CHECK(context, spawnDefault.IsOk() && out.TryGetInt64(result) && result == 2);
            NOVA_CHECK(context, state.kind == 1 && state.score == 1 && state.calls == 1);
            ActorState secondState;
            Variant kindTwo[1] = {Variant::FromInt64(2)};
            const Result<void> spawnKind =
                    InvokeVariantCall(db, *spawn, &secondState, Span<const Variant>(kindTwo, 1), out);
            NOVA_CHECK(context, spawnKind.IsOk() && out.TryGetInt64(result) && result == 3);
            NOVA_CHECK(context, secondState.kind == 2 && secondState.score == 1 && secondState.calls == 1);
            ActorState thirdState;
            Variant spawnArgs[2] = {Variant::FromInt64(4), Variant::FromInt64(5)};
            const Result<void> spawnBoth =
                    InvokeVariantCall(db, *spawn, &thirdState, Span<const Variant>(spawnArgs, 2), out);
            NOVA_CHECK(context, spawnBoth.IsOk() && out.TryGetInt64(result) && result == 9);
            NOVA_CHECK(context, thirdState.kind == 4 && thirdState.score == 5 && thirdState.calls == 1);
        }
        {
            const StringName scaleName = Name(db, "scale");
            ActorState intState;
            intState.score = 5;
            Variant intArg[1] = {Variant::FromInt64(3)};
            const Result<Variant> intScaled =
                    CallVariantByName(db, typeId, scaleName, &intState, Span<const Variant>(intArg, 1));
            int64_t result = 0;
            NOVA_CHECK(context, intScaled.IsOk() && intScaled.Value().TryGetInt64(result) && result == 15);
            NOVA_CHECK(context, intState.score == 15 && intState.calls == 1 && intState.dirtyFlags == 8u);
            ActorState floatState;
            floatState.score = 5;
            Variant floatArg[1] = {Variant::FromFloat64(2.0)};
            const Result<Variant> floatScaled =
                    CallVariantByName(db, typeId, scaleName, &floatState, Span<const Variant>(floatArg, 1));
            NOVA_CHECK(context, floatScaled.IsOk() && floatScaled.Value().TryGetInt64(result) && result == 10);
            NOVA_CHECK(context, floatState.score == 10 && floatState.calls == 1 && floatState.dirtyFlags == 16u);
            ActorState missingState;
            Variant boolArg[1] = {Variant::FromBool(true)};
            const Result<Variant> unresolved =
                    CallVariantByName(db, typeId, scaleName, &missingState, Span<const Variant>(boolArg, 1));
            NOVA_CHECK(context, unresolved.IsErr() && unresolved.Code() == ErrorCode::NotFound);
            NOVA_CHECK(context, missingState.calls == 0);
            const Result<Variant> unknownName =
                    CallVariantByName(db, typeId, Name(db, "does_not_exist"), &missingState,
                                      Span<const Variant>(intArg, 1));
            NOVA_CHECK(context, unknownName.IsErr() && unknownName.Code() == ErrorCode::NotFound);
            Variant out;
            const Result<void> missingMethod =
                    CallVariant(db, typeId, 99999, &missingState, Span<const Variant>(intArg, 1), out);
            NOVA_CHECK(context, missingMethod.IsErr() && missingMethod.Code() == ErrorCode::NotFound);
            const Result<void> missingType =
                    CallVariant(db, 999, addScore->id, &missingState, Span<const Variant>(intArg, 1), out);
            NOVA_CHECK(context, missingType.IsErr() && missingType.Code() == ErrorCode::NotFound);
        }
        {
            const ReflectionEntityRef expected{0x0000000000010001ULL, ReflectionEntityHandle{7, 3}};
            ActorState directState;
            ActorState ptrState;
            ActorState variantState;
            const Result<int64_t> direct = CallDirect(CallTarget{&directState, expected}, expected, &AddScoreDirect,
                                                       int64_t(7), int64_t(3), int64_t(50));
            int64_t delta = 7;
            int64_t bonus = 3;
            int64_t cap = 50;
            int64_t pointerResult = 0;
            PtrArgSlot slots[3] = {
                    {&delta, sizeof(delta), alignof(int64_t), VariantType::Int64},
                    {&bonus, sizeof(bonus), alignof(int64_t), VariantType::Int64},
                    {&cap, sizeof(cap), alignof(int64_t), VariantType::Int64},
            };
            const PtrReturnSlot returnSlot{&pointerResult, sizeof(pointerResult), alignof(int64_t)};
            const Result<void> ptrCall = InvokePtrCall(*addScore, &ptrState, Span<const PtrArgSlot>(slots, 3),
                                                       returnSlot);
            Variant args[3] = {Variant::FromInt64(7), Variant::FromInt64(3), Variant::FromInt64(50)};
            Variant variantResult;
            const Result<void> variantCall =
                    InvokeVariantCall(db, *addScore, &variantState, Span<const Variant>(args, 3), variantResult);
            int64_t variantInteger = 0;
            NOVA_CHECK(context, direct.IsOk() && direct.Value() == 10);
            NOVA_CHECK(context, ptrCall.IsOk() && pointerResult == 10);
            NOVA_CHECK(context, variantCall.IsOk() && variantResult.TryGetInt64(variantInteger) &&
                                   variantInteger == 10);
            NOVA_CHECK(context, SameActorState(directState, ptrState) &&
                                   SameActorState(directState, variantState));
            NOVA_CHECK(context, directState.score == 10 && directState.calls == 1 &&
                                   directState.dirtyFlags == 1u && directState.checksum == 10 * 31 + 1);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Call04HardeningBoundaryGuards(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB db(allocator.Context());
        TypeID typeId = 0;
        NOVA_CHECK(context, RegisterActorSchema(db, typeId));
        const TypeInfo* type = db.FindById(typeId);
        const MethodInfo* addScore = FindMethodByName(type, "add_score", 3, VariantType::Nil, false);
        NOVA_CHECK(context, addScore != nullptr);
        if (addScore == nullptr) {
            return;
        }

        // [R5] Manually constructed non-trailing default MethodInfo must not invoke callee with uninitialized default.
        {
            MethodInfo malformed = MakeCallMethod(db, "malformed_def", VariantType::Int64);
            ParameterInfo p0 = MakeCallParameter(db, "a", VariantType::Int64);
            p0.hasDefaultValue = true;
            p0.defaultValue = Variant::FromInt64(1);
            ParameterInfo p1 = MakeCallParameter(db, "b", VariantType::Int64);
            p1.hasDefaultValue = false;
            p1.defaultValue = Variant::FromInt64(99);
            (void)AddCallParameter(malformed, p0);
            (void)AddCallParameter(malformed, p1);
            malformed.variantCall = &SpawnVariantCall;
            ActorState state;
            Variant out = Variant::FromInt64(777);
            const Result<void> res = InvokeVariantCall(db, malformed, &state, Span<const Variant>(), out);
            int64_t sentinel = 0;
            NOVA_CHECK(context, res.IsErr() && res.Code() == ErrorCode::InvalidState && res.GetError().position == 1u);
            NOVA_CHECK(context, state.calls == 0 && out.TryGetInt64(sentinel) && sentinel == 777);
        }

        // [R5] InvokePtrCall rejects non-power-of-two slot/return alignment and null Span buffers.
        {
            ActorState state;
            int64_t a = 1;
            int64_t b = 2;
            int64_t c = 3;
            int64_t ret = 888;
            PtrArgSlot slots[3] = {
                    {&a, sizeof(a), 12u, VariantType::Int64}, // 12 >= 8, NOT power of two
                    {&b, sizeof(b), alignof(int64_t), VariantType::Int64},
                    {&c, sizeof(c), alignof(int64_t), VariantType::Int64},
            };
            const PtrReturnSlot okRet{&ret, sizeof(ret), alignof(int64_t)};
            const Result<void> badArgAlign = InvokePtrCall(*addScore, &state, Span<const PtrArgSlot>(slots, 3), okRet);
            NOVA_CHECK(context, badArgAlign.IsErr() && badArgAlign.Code() == ErrorCode::InvalidAlignment);
            NOVA_CHECK(context, state.calls == 0 && ret == 888);

            slots[0].alignment = alignof(int64_t);
            const PtrReturnSlot badRetAlign{&ret, sizeof(ret), 12u};
            const Result<void> badRetRes = InvokePtrCall(*addScore, &state, Span<const PtrArgSlot>(slots, 3), badRetAlign);
            NOVA_CHECK(context, badRetRes.IsErr() && badRetRes.Code() == ErrorCode::InvalidAlignment);
            NOVA_CHECK(context, state.calls == 0 && ret == 888);

            const Result<void> nullSpanPtr = InvokePtrCall(*addScore, &state, Span<const PtrArgSlot>(nullptr, 3), okRet);
            NOVA_CHECK(context, nullSpanPtr.IsErr() && nullSpanPtr.Code() == ErrorCode::InvalidArgument);
            NOVA_CHECK(context, state.calls == 0);
        }

        // [R5] CallVariantByName validates reserved Array/Dictionary & poked-tag arguments before lookup.
        {
            ActorState state;
            Variant arrArg;
            reinterpret_cast<unsigned char*>(&arrArg)[0] = static_cast<uint8_t>(VariantType::Array);
            const Result<Variant> arrRes =
                    CallVariantByName(db, typeId, Name(db, "scale"), &state, Span<const Variant>(&arrArg, 1));
            NOVA_CHECK(context, arrRes.IsErr() && arrRes.Code() == ErrorCode::UnsupportedPlatform);
            arrArg.SetNil();

            Variant dictArg;
            reinterpret_cast<unsigned char*>(&dictArg)[0] = static_cast<uint8_t>(VariantType::Dictionary);
            const Result<Variant> dictRes =
                    CallVariantByName(db, typeId, Name(db, "scale"), &state, Span<const Variant>(&dictArg, 1));
            NOVA_CHECK(context, dictRes.IsErr() && dictRes.Code() == ErrorCode::UnsupportedPlatform);
            dictArg.SetNil();

            Variant pokedArg;
            reinterpret_cast<unsigned char*>(&pokedArg)[0] = 250u;
            const Result<Variant> pokedRes =
                    CallVariantByName(db, typeId, Name(db, "scale"), &state, Span<const Variant>(&pokedArg, 1));
            NOVA_CHECK(context, pokedRes.IsErr() && pokedRes.Code() == ErrorCode::InvalidArgument);
            pokedArg.SetNil();

            const Result<Variant> nullSpanRes =
                    CallVariantByName(db, typeId, Name(db, "scale"), &state, Span<const Variant>(nullptr, 1));
            NOVA_CHECK(context, nullSpanRes.IsErr() && nullSpanRes.Code() == ErrorCode::NotFound);
            NOVA_CHECK(context, state.calls == 0);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

} // namespace

void RunCallTests(TestContext& context) {
    RunCase(context, "CALL-01 static direct-call baseline and stale target rejection", Call01DirectCallBaseline);
    RunCase(context, "CALL-02 PtrCall parity and slot validation", Call02PtrCallMatchesDirectAndRejectsBadSlots);
    RunCase(context, "CALL-03 VariantCall defaults, enums and result isolation", Call03VariantCallAndDefaults);
    RunCase(context, "CALL-04 hardening guards for malformed defaults, alignment and reserved tags",
            Call04HardeningBoundaryGuards);
}

} // namespace nova::test

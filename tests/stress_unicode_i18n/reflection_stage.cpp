#include "reflection_stage.hpp"

#include <stdio.h>
#include <string.h>
#include <new>
#include <utility>

#include "foundation.hpp"
#include "reflection.hpp"
#include "unicode_corpus.hpp"

namespace nova::stress_unicode {

namespace {

struct UnicodeLabelComponent {
    AllocatorContext allocator{};
    String lastText;
    String lastLocale;
    int64_t updateCount = 0;
    uint64_t digest = kFnvOffset;

    explicit UnicodeLabelComponent(AllocatorContext alloc) noexcept
        : allocator(alloc), lastText(alloc), lastLocale(alloc) {}
};

Result<Variant> SetLocalizedBannerVariantCall(void* instance, Span<const Variant> args) noexcept {
    UnicodeLabelComponent* comp = static_cast<UnicodeLabelComponent*>(instance);
    if (comp == nullptr || args.Size() != 3u) {
        return Result<Variant>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("StressUnicode.Refl"), StringView("expected 3 args"), 0});
    }
    if (args[0].Type() != VariantType::String || args[1].Type() != VariantType::String) {
        return Result<Variant>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("StressUnicode.Refl"), StringView("expected String args"), 1});
    }
    int64_t seq = 0;
    if (!args[2].TryGetInt64(seq)) {
        return Result<Variant>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("StressUnicode.Refl"), StringView("expected Int64 seq"), 2});
    }
    const StringView text = args[0].AsStringView();
    const StringView locale = args[1].AsStringView();
    if (!comp->lastText.TryAssign(text) || !comp->lastLocale.TryAssign(locale)) {
        return Result<Variant>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("StressUnicode.Refl"), StringView("assign oom"), 3});
    }
    comp->updateCount += 1;
    comp->digest = FoldStr(comp->digest, text);
    comp->digest = FoldStr(comp->digest, locale);
    comp->digest = FoldI64(comp->digest, seq);

    return Variant::TryFromString(comp->allocator, comp->lastText.View());
}

void RecordSeqPtrCall(void* instance, const void* const* rawArgs, void* rawRet) noexcept {
    UnicodeLabelComponent* comp = static_cast<UnicodeLabelComponent*>(instance);
    const int64_t seq = *static_cast<const int64_t*>(rawArgs[0]);
    comp->updateCount += seq;
    *static_cast<int64_t*>(rawRet) = comp->updateCount;
}

Result<Variant> RecordSeqVariantCall(void* instance, Span<const Variant> args) noexcept {
    UnicodeLabelComponent* comp = static_cast<UnicodeLabelComponent*>(instance);
    int64_t seq = 0;
    if (comp == nullptr || args.Size() != 1u || !args[0].TryGetInt64(seq)) {
        return Result<Variant>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("StressUnicode.Refl"), StringView("bad seq"), 0});
    }
    comp->updateCount += seq;
    return Result<Variant>::Success(Variant::FromInt64(comp->updateCount));
}

[[nodiscard]] bool RegisterUnicodeLabelClass(ClassDB& db, TypeID& outTypeId, StringName& outBannerMethod,
                                             StringName& outSeqMethod) noexcept {
    Result<StringName> typeName = db.InternName("UnicodeLabelComponent");
    Result<StringName> propTextName = db.InternName("banner_text");
    Result<StringName> propLocaleName = db.InternName("locale_tag");
    Result<StringName> bannerName = db.InternName("set_localized_banner");
    Result<StringName> seqName = db.InternName("record_seq");
    Result<StringName> pText = db.InternName("text");
    Result<StringName> pLocale = db.InternName("locale");
    Result<StringName> pSeq = db.InternName("seq");
    if (typeName.IsErr() || propTextName.IsErr() || propLocaleName.IsErr() || bannerName.IsErr() || seqName.IsErr() ||
        pText.IsErr() || pLocale.IsErr() || pSeq.IsErr()) {
        return false;
    }

    TypeInfo info{};
    info.typeGuid = UINT64_C(0x554E49434F444501);
    info.schemaVersion = 1u;
    info.name = typeName.Value();
    // Fixed platform-independent schema layout metadata so ExportApiSchemaJson is
    // bit-identical across x64 (8-byte pointers) and wasm32 (4-byte pointers).
    info.size = 64u;
    info.alignment = 8u;
    info.properties = Array<PropertyInfo>(db.Allocator());
    info.methods = Array<MethodInfo>(db.Allocator());
    info.signals = Array<SignalInfo>(db.Allocator());

    Result<Variant> emptyStr1 = Variant::TryFromString(db.Allocator(), "");
    Result<Variant> emptyStr2 = Variant::TryFromString(db.Allocator(), "");
    if (emptyStr1.IsErr() || emptyStr2.IsErr()) {
        return false;
    }

    PropertyInfo prop1{};
    prop1.stableFieldId = 1001u;
    prop1.name = propTextName.Value();
    prop1.variantType = VariantType::String;
    prop1.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;
    prop1.defaultValue = std::move(emptyStr1.Value());

    PropertyInfo prop2{};
    prop2.stableFieldId = 1002u;
    prop2.name = propLocaleName.Value();
    prop2.variantType = VariantType::String;
    prop2.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;
    prop2.defaultValue = std::move(emptyStr2.Value());

    if (!info.properties.Reserve(2u) || !info.properties.TryPushBack(std::move(prop1)) ||
        !info.properties.TryPushBack(std::move(prop2))) {
        return false;
    }

    MethodInfo mBanner{};
    mBanner.name = bannerName.Value();
    mBanner.returnType = VariantType::String;
    mBanner.parameters = Array<ParameterInfo>(db.Allocator());
    mBanner.variantCall = &SetLocalizedBannerVariantCall;

    ParameterInfo a0{};
    a0.name = pText.Value();
    a0.variantType = VariantType::String;
    ParameterInfo a1{};
    a1.name = pLocale.Value();
    a1.variantType = VariantType::String;
    ParameterInfo a2{};
    a2.name = pSeq.Value();
    a2.variantType = VariantType::Int64;
    a2.hasDefaultValue = true;
    a2.defaultValue = Variant::FromInt64(1);

    if (!mBanner.parameters.Reserve(3u) || !mBanner.parameters.TryPushBack(std::move(a0)) ||
        !mBanner.parameters.TryPushBack(std::move(a1)) || !mBanner.parameters.TryPushBack(std::move(a2))) {
        return false;
    }

    MethodInfo mSeq{};
    mSeq.name = seqName.Value();
    mSeq.returnType = VariantType::Int64;
    mSeq.parameters = Array<ParameterInfo>(db.Allocator());
    mSeq.variantCall = &RecordSeqVariantCall;
    mSeq.ptrCall = &RecordSeqPtrCall;

    ParameterInfo s0{};
    s0.name = pSeq.Value();
    s0.variantType = VariantType::Int64;
    if (!mSeq.parameters.Reserve(1u) || !mSeq.parameters.TryPushBack(std::move(s0))) {
        return false;
    }

    if (!info.methods.Reserve(2u) || !info.methods.TryPushBack(std::move(mBanner)) ||
        !info.methods.TryPushBack(std::move(mSeq))) {
        return false;
    }

    Result<TypeID> reg = db.RegisterType(info);
    if (reg.IsErr() || db.Freeze().IsErr()) {
        return false;
    }
    outTypeId = reg.Value();
    outBannerMethod = bannerName.Value();
    outSeqMethod = seqName.Value();
    return true;
}

} // namespace

struct ReflectionPipelineHost {
    AllocatorContext allocator{};
    ClassDB db;
    UnicodeLabelComponent comp;
    TypeID typeId = kInvalidTypeId;
    StringName bannerMethod{};
    StringName seqMethod{};

    explicit ReflectionPipelineHost(AllocatorContext alloc) noexcept : allocator(alloc), db(alloc), comp(alloc) {}
};

ReflectionPipelineHost* CreateReflectionPipelineHost(AllocatorContext allocator) noexcept {
    void* mem = allocator.AllocateRaw(sizeof(ReflectionPipelineHost), alignof(ReflectionPipelineHost));
    if (mem == nullptr) {
        return nullptr;
    }
    ReflectionPipelineHost* host = ::new (mem) ReflectionPipelineHost(allocator);
    if (!RegisterUnicodeLabelClass(host->db, host->typeId, host->bannerMethod, host->seqMethod)) {
        host->~ReflectionPipelineHost();
        allocator.DeallocateRaw(host, sizeof(ReflectionPipelineHost), alignof(ReflectionPipelineHost));
        return nullptr;
    }
    return host;
}

void DestroyReflectionPipelineHost(ReflectionPipelineHost* host) noexcept {
    if (host == nullptr) {
        return;
    }
    const AllocatorContext alloc = host->allocator;
    host->~ReflectionPipelineHost();
    alloc.DeallocateRaw(host, sizeof(ReflectionPipelineHost), alignof(ReflectionPipelineHost));
}

Result<void> DispatchReflectionBanner(ReflectionPipelineHost* host, StringView localizedText, StringView localeTag,
                                      int64_t sequence, String& outReflected, uint64_t& outChecksAdded) noexcept {
    if (host == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, "StressUnicode.Refl", "null host", 0});
    }
    Result<Variant> varTextRes = Variant::TryFromString(host->allocator, localizedText);
    Result<Variant> varLocRes = Variant::TryFromString(host->allocator, localeTag);
    if (varTextRes.IsErr()) {
        return Result<void>::Failure(varTextRes.GetError());
    }
    if (varLocRes.IsErr()) {
        return Result<void>::Failure(varLocRes.GetError());
    }
    Variant varText = std::move(varTextRes.Value());
    if (sizeof(Variant) != 32u || alignof(Variant) != 8u || varText.StringUseCount() != 1u) {
        return Result<void>::Failure(Error{ErrorCode::InternalError, "StressUnicode.Refl", "variant layout/rc bad", 1});
    }
    ++outChecksAdded;
    {
        Variant cow1(varText);
        Variant cow2 = cow1;
        if (varText.StringUseCount() != 3u || cow2.AsStringView() != localizedText) {
            return Result<void>::Failure(Error{ErrorCode::InternalError, "StressUnicode.Refl", "cow mismatch", 2});
        }
        ++outChecksAdded;
    }
    if (varText.StringUseCount() != 1u) {
        return Result<void>::Failure(Error{ErrorCode::InternalError, "StressUnicode.Refl", "cow release mismatch", 3});
    }
    ++outChecksAdded;

    Variant callArgs[3] = {varText, std::move(varLocRes.Value()), Variant::FromInt64(sequence)};
    Result<Variant> ret =
        CallVariantByName(host->db, host->typeId, host->bannerMethod, &host->comp, Span<const Variant>(callArgs, 3u));
    if (ret.IsErr()) {
        return Result<void>::Failure(ret.GetError());
    }
    if (ret.Value().Type() != VariantType::String || ret.Value().AsStringView() != localizedText) {
        return Result<void>::Failure(Error{ErrorCode::InvalidEncoding, "StressUnicode.Refl", "reflected text corrupted", 4});
    }
    ++outChecksAdded;
    if (!outReflected.TryAssign(ret.Value().AsStringView())) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, "StressUnicode.Refl", "out assign oom", 5});
    }
    return Result<void>::Success();
}

int64_t GetReflectionHostUpdateCount(const ReflectionPipelineHost* host) noexcept {
    return host != nullptr ? host->comp.updateCount : 0;
}

uint64_t GetReflectionHostDigest(const ReflectionPipelineHost* host) noexcept {
    return host != nullptr ? host->comp.digest : 0u;
}

ReflectionSuiteResult RunReflectionVariantCowUnicodeSuite() noexcept {
    static constexpr const char* kSuite = "REFLECTION_VARIANT_COW_UNICODE_STRESS";
    ReflectionSuiteResult res{};
    uint64_t fp = kFnvOffset;

    auto check = [&](bool cond, const char* expr, int line) noexcept {
        ++res.checks;
        if (!cond) {
            printf("FAIL [%s] line %d: %s\n", kSuite, line, expr);
            ++res.failures;
        }
    };
#define RCHECK(expr) check(static_cast<bool>(expr), #expr, __LINE__)

    HeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();
        RCHECK(sizeof(Variant) == 32u && alignof(Variant) == 8u);

        ClassDB db(alloc);
        TypeID compTypeId = kInvalidTypeId;
        StringName bannerMethod{};
        StringName seqMethod{};
        RCHECK(RegisterUnicodeLabelClass(db, compTypeId, bannerMethod, seqMethod));
        UnicodeLabelComponent comp(alloc);

        // 1. 256 multi-script Variants in Array with COW sharing, moves, StringName -> String conversions
        StringInternTable internTable(alloc);
        Array<Variant> variants(alloc);
        RCHECK(variants.Reserve(256u));

        for (uint32_t i = 0u; i < 256u; ++i) {
            const ScriptSample& base = kScriptCorpus[i % kScriptCorpusCount];
            char suffix[32]{};
            snprintf(suffix, sizeof(suffix), "#%03u", i);
            String s(alloc);
            RCHECK(s.TryAssign(StringView(base.utf8Bytes, base.byteLength)));
            RCHECK(s.TryAppend(suffix));

            StringName sn{};
            RCHECK(internTable.TryIntern(s.View(), sn));
            Variant vSn = Variant::FromStringName(sn);
            Variant vStr;
            RCHECK(vSn.TryConvertTo(VariantType::String, alloc, vStr).IsOk());
            RCHECK(vStr.AsStringView() == s.View());
            RCHECK(vStr.StringUseCount() == 1u);

            Variant copyA(vStr);
            Variant copyB(copyA);
            RCHECK(vStr.StringUseCount() == 3u);
            RCHECK(variants.TryPushBack(std::move(copyB)));
            RCHECK(vStr.StringUseCount() == 3u);
            fp = FoldStr(fp, variants.Data()[i].AsStringView());
        }

        for (uint32_t i = 0u; i < 256u; ++i) {
            RCHECK(variants.Data()[i].StringUseCount() == 1u);
            RCHECK(variants.Data()[i].AsStringView().CheckUtf8().IsValid());
        }

        // 2. PtrCall vs VariantCall parity on registered ClassDB method
        const TypeInfo* ti = db.FindById(compTypeId);
        RCHECK(ti != nullptr);
        VariantType seqArgTypes[1] = {VariantType::Int64};
        Result<MethodID> seqMidRes = db.ResolveMethod(compTypeId, seqMethod, Span<const VariantType>(seqArgTypes, 1u));
        RCHECK(seqMidRes.IsOk());
        const MethodInfo* seqMethodInfo = db.FindMethod(compTypeId, seqMidRes.Value());
        RCHECK(seqMethodInfo != nullptr);

        int64_t argVal = 17;
        int64_t ptrRetVal = 0;
        PtrArgSlot ptrArgs[1] = {{&argVal, sizeof(int64_t), alignof(int64_t), VariantType::Int64}};
        PtrReturnSlot ptrRetSlot{&ptrRetVal, sizeof(int64_t), alignof(int64_t)};
        RCHECK(InvokePtrCall(*seqMethodInfo, &comp, Span<const PtrArgSlot>(ptrArgs, 1u), ptrRetSlot).IsOk());
        RCHECK(ptrRetVal == 17);

        Variant varSeqArg[1] = {Variant::FromInt64(17)};
        Result<Variant> varSeqRet = CallVariantByName(db, compTypeId, seqMethod, &comp, Span<const Variant>(varSeqArg, 1u));
        RCHECK(varSeqRet.IsOk());
        int64_t varSeqVal = 0;
        RCHECK(varSeqRet.Value().TryGetInt64(varSeqVal) && varSeqVal == 34);

        // 3. Embedded NUL byte inside Unicode String & Variant
        const char nulBytes[] = "\xE4\xBD\xA0\xE5\xA5\xBD\0\xE4\xB8\x96\xE7\x95\x8C";
        const StringView nulView(nulBytes, sizeof(nulBytes) - 1u);
        String nulStr(alloc);
        RCHECK(nulStr.TryAssign(nulView));
        RCHECK(nulStr.Size() == 13u);
        RCHECK(nulStr.ContainsEmbeddedNul());
        RCHECK(nulStr.TryCStr() == nullptr);
        RCHECK(nulStr.CheckUtf8().IsValid());

        String guarded(alloc);
        RCHECK(guarded.TryAssignCString(StringView(kSampleZhHans, sizeof(kSampleZhHans) - 1u)));
        RCHECK(!guarded.TryAssignCString(nulView));
        RCHECK(guarded.View() == StringView(kSampleZhHans, sizeof(kSampleZhHans) - 1u));

        Result<Variant> nulVarRes = Variant::TryFromString(alloc, nulView);
        RCHECK(nulVarRes.IsOk());
        RCHECK(nulVarRes.Value().AsStringView() == nulView);
        RCHECK(nulVarRes.Value().AsStringView().Size() == 13u);

        // 4. OOM injection on String, Variant::TrySetString, and StringName -> String TryConvertTo
        FailingAllocator failAlloc(&heap);
        const AllocatorContext failCtx = MakeAllocatorContext(failAlloc);

        String oomStr(failCtx);
        RCHECK(oomStr.TryAssign(StringView(kSampleArBidi, sizeof(kSampleArBidi) - 1u)));
        const uint64_t genBefore = oomStr.StorageGeneration();
        failAlloc.SetFailAfter(0u);
        RCHECK(!oomStr.TryAppend(StringView(kSampleZhHans, sizeof(kSampleZhHans) - 1u)));
        RCHECK(!oomStr.TryAppend("01234567890123456789012345678901234567890123456789"));
        RCHECK(oomStr.View() == StringView(kSampleArBidi, sizeof(kSampleArBidi) - 1u));
        RCHECK(oomStr.StorageGeneration() == genBefore);
        failAlloc.Disarm();

        Result<Variant> oomVarRes =
            Variant::TryFromString(failCtx, StringView(kSampleEmojiComplex, sizeof(kSampleEmojiComplex) - 1u));
        RCHECK(oomVarRes.IsOk());
        Variant oomVar = std::move(oomVarRes.Value());
        failAlloc.SetFailAfter(0u);
        RCHECK(!oomVar.TrySetString(failCtx, StringView(kSampleZhHantExtB, sizeof(kSampleZhHantExtB) - 1u)));
        RCHECK(oomVar.AsStringView() == StringView(kSampleEmojiComplex, sizeof(kSampleEmojiComplex) - 1u));
        RCHECK(oomVar.StringUseCount() == 1u);

        Variant convOut = Variant::FromInt64(999);
        StringName existingSn = internTable.Find(variants.Data()[0].AsStringView());
        RCHECK(existingSn.IsValid());
        Variant snVar = Variant::FromStringName(existingSn);
        RCHECK(snVar.TryConvertTo(VariantType::String, failCtx, convOut).IsErr());
        int64_t sentinel = 0;
        RCHECK(convOut.TryGetInt64(sentinel) && sentinel == 999);
        failAlloc.Disarm();

        RCHECK(failAlloc.InjectedFailures() >= 3u);

        // Canonical schema export determinism
        Result<String> schema1 = db.ExportApiSchemaJson();
        Result<String> schema2 = db.ExportApiSchemaJson();
        RCHECK(schema1.IsOk() && schema2.IsOk() && schema1.Value().View() == schema2.Value().View());
        fp = FoldStr(fp, schema1.Value().View());
        fp = FoldU64(fp, failAlloc.InjectedFailures());
    }

    res.allocs = heap.TotalAllocationCount();
    res.deallocs = heap.TotalDeallocationCount();
    res.leaks = heap.ActiveCount();
    RCHECK(heap.ActiveCount() == 0u);
    RCHECK(heap.ActiveBytes() == 0u);
    RCHECK(heap.CrossContextDeallocationCount() == 0u);
    RCHECK(heap.InvalidDeallocationCount() == 0u);
    RCHECK(res.allocs == res.deallocs);

    res.fingerprint = fp;
    res.passed = (res.failures == 0u && res.leaks == 0u);
    if (res.passed) {
        printf("PASS %s checks=%llu leaks=0 fp=%016llx\n", kSuite, static_cast<unsigned long long>(res.checks),
               static_cast<unsigned long long>(fp));
    }
#undef RCHECK
    return res;
}

} // namespace nova::stress_unicode

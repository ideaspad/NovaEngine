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

        // 5. Full corpus (ZWJ / RTL / deep combining) & boundary UTF-8 scalar Reflection round-trip + COW detach
        for (size_t i = 0u; i < kScriptCorpusCount; ++i) {
            const ScriptSample& sample = kScriptCorpus[i];
            const StringView sv(sample.utf8Bytes, sample.byteLength);

            Result<Variant> vRes = Variant::TryFromString(alloc, sv);
            RCHECK(vRes.IsOk());
            Variant v1 = std::move(vRes.Value());
            RCHECK(v1.Validate().IsOk());
            RCHECK(v1.StringUseCount() == 1u);

            // COW share + TryCopyFrom + self-copy + independent detachment on TrySetString
            Variant v2;
            RCHECK(v2.TryCopyFrom(v1).IsOk());
            Variant v3(v2);
            RCHECK(v1.StringUseCount() == 3u);
            RCHECK(v2.TryCopyFrom(v2).IsOk());
            RCHECK(v1.StringUseCount() == 3u);
            RCHECK(v2.TrySetString(alloc, StringView(kSampleEmojiZwjFamily, sizeof(kSampleEmojiZwjFamily) - 1u)));
            RCHECK(v1.StringUseCount() == 2u && v2.StringUseCount() == 1u);
            RCHECK(v1.AsStringView() == sv && v3.AsStringView() == sv);
            v3.SetInt64(static_cast<int64_t>(i));
            RCHECK(v1.StringUseCount() == 1u);

            // Round-trip through CallVariantByName -> VerifyUtf8RoundTripAndExtractCodepoints
            Result<Variant> vLocRes = Variant::TryFromString(alloc, StringView(sample.localeTag));
            RCHECK(vLocRes.IsOk());
            Variant callArgs[3] = {v1, std::move(vLocRes.Value()), Variant::FromInt64(static_cast<int64_t>(100u + i))};
            Result<Variant> ret = CallVariantByName(db, compTypeId, bannerMethod, &comp, Span<const Variant>(callArgs, 3u));
            RCHECK(ret.IsOk());
            RCHECK(ret.Value().Type() == VariantType::String);
            RCHECK(ret.Value().Validate().IsOk());
            RCHECK(ret.Value().AsStringView() == sv);
            RCHECK(comp.lastText.View() == sv);

            Array<uint32_t> cps(alloc);
            RCHECK(VerifyUtf8RoundTripAndExtractCodepoints(alloc, ret.Value().AsStringView(), cps));
            RCHECK(cps.Size() == sample.expectedCodePoints);
            fp = FoldStr(fp, ret.Value().AsStringView());
            fp = FoldU64(fp, static_cast<uint64_t>(cps.Size()));
        }

        // Exact UTF-8 boundary scalar values (1/2/3/4-byte limits + zero-width joiners/BOM) round-trip via Reflection
        {
            static constexpr uint32_t kBoundaryScalars[] = {
                0x0021u, 0x007Fu, 0x0080u, 0x07FFu, 0x0800u, 0x200Bu, 0x200Cu, 0x200Du,
                0xD7FFu, 0xE000u, 0xFEFFu, 0xFFFDu, 0xFFFFu, 0x10000u, 0x10FFFFu,
            };
            constexpr size_t kBoundaryCount = sizeof(kBoundaryScalars) / sizeof(kBoundaryScalars[0]);
            String boundaryStr(alloc);
            for (size_t i = 0u; i < kBoundaryCount; ++i) {
                uint8_t enc[4]{};
                const uint32_t len = EncodeUtf8(kBoundaryScalars[i], enc);
                RCHECK(len >= 1u && len <= 4u);
                RCHECK(boundaryStr.TryAppend(StringView(reinterpret_cast<const char*>(enc), len)));
            }
            Result<Variant> bVarRes = Variant::TryFromString(alloc, boundaryStr.View());
            RCHECK(bVarRes.IsOk() && bVarRes.Value().Validate().IsOk());
            StringName bSn{};
            RCHECK(internTable.TryIntern(bVarRes.Value().AsStringView(), bSn));
            Result<Variant> convRes = Variant::Convert(Variant::FromStringName(bSn), VariantType::String, alloc);
            RCHECK(convRes.IsOk() && convRes.Value().AsStringView() == boundaryStr.View());

            Result<Variant> locEn = Variant::TryFromString(alloc, "en-US");
            RCHECK(locEn.IsOk());
            Variant bArgs[3] = {std::move(convRes.Value()), std::move(locEn.Value()), Variant::FromInt64(999)};
            Result<Variant> bRet = CallVariantByName(db, compTypeId, bannerMethod, &comp, Span<const Variant>(bArgs, 3u));
            RCHECK(bRet.IsOk() && bRet.Value().AsStringView() == boundaryStr.View());

            Array<uint32_t> decodedScalars(alloc);
            RCHECK(VerifyUtf8RoundTripAndExtractCodepoints(alloc, bRet.Value().AsStringView(), decodedScalars));
            RCHECK(decodedScalars.Size() == kBoundaryCount);
            for (size_t i = 0u; i < kBoundaryCount; ++i) {
                RCHECK(decodedScalars.Data()[i] == kBoundaryScalars[i]);
            }
            fp = FoldStr(fp, bRet.Value().AsStringView());

            // Negative EncodeUtf8 checks: surrogates & > U+10FFFF return 0 and preserve output bytes
            static constexpr uint32_t kInvalidScalars[] = {0xD800u, 0xDAAAu, 0xDFFFu, 0x110000u, 0xFFFFFFFFu};
            for (size_t i = 0u; i < sizeof(kInvalidScalars) / sizeof(kInvalidScalars[0]); ++i) {
                uint8_t guard[4] = {0xA5u, 0x5Au, 0xA5u, 0x5Au};
                RCHECK(EncodeUtf8(kInvalidScalars[i], guard) == 0u);
                RCHECK(guard[0] == 0xA5u && guard[1] == 0x5Au && guard[2] == 0xA5u && guard[3] == 0x5Au);
            }
        }

        // 6. Malformed UTF-8 corpus rejection in Reflection Variant::TryFromString & TrySetString (strong exception/value safety)
        {
            const StringView baselineText(kSampleRtlBidiNested, sizeof(kSampleRtlBidiNested) - 1u);
            Result<Variant> keeperRes = Variant::TryFromString(alloc, baselineText);
            RCHECK(keeperRes.IsOk());
            Variant keeper = std::move(keeperRes.Value());

            for (size_t i = 0u; i < kMalformedUtf8CorpusCount; ++i) {
                const MalformedUtf8Sample& bad = kMalformedUtf8Corpus[i];
                const StringView badView(reinterpret_cast<const char*>(bad.bytes), bad.length);

                const Utf8Validation v = badView.CheckUtf8();
                RCHECK(!v.IsValid() && v.error == bad.expectedError && v.errorOffset == bad.expectedOffset &&
                       v.codePointCount == bad.expectedPrecedingCodePoints);

                Result<Variant> badVar = Variant::TryFromString(alloc, badView);
                RCHECK(badVar.IsErr());
                RCHECK(badVar.GetError().code == ErrorCode::InvalidEncoding);
                RCHECK(badVar.GetError().position == static_cast<uint32_t>(bad.expectedOffset));

                RCHECK(!keeper.TrySetString(alloc, badView));
                RCHECK(keeper.Type() == VariantType::String && keeper.AsStringView() == baselineText);
                RCHECK(keeper.StringUseCount() == 1u);
                fp = FoldU64(fp, static_cast<uint64_t>(bad.expectedError));
                fp = FoldU64(fp, static_cast<uint64_t>(bad.expectedOffset));
            }

            // Negative CallVariantByName arg mismatch must preserve component's last Unicode text cleanly
            String savedBefore(alloc);
            RCHECK(savedBefore.TryAssign(comp.lastText.View()));
            Variant badArgs[2] = {keeper, Variant::FromInt64(1)};
            RCHECK(CallVariantByName(db, compTypeId, bannerMethod, &comp, Span<const Variant>(badArgs, 2u)).IsErr());
            RCHECK(comp.lastText.View() == savedBefore.View());
        }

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

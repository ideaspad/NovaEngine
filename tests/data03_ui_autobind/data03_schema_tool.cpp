#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "data03_schema_def.hpp"

namespace {

using namespace nova;
using namespace nova::data03;

int EmitSchema() noexcept {
    HeapAllocator heap{};
    const AllocatorContext alloc = MakeAllocatorContext(heap);
    {
        ClassDB db(alloc);
        const Result<TypeID> reg = RegisterData03Schema(db, alloc);
        if (reg.IsErr()) {
            fprintf(stderr, "schema register failed: %.*s\n",
                    static_cast<int>(reg.GetError().message.Size()),
                    reg.GetError().message.Data() ? reg.GetError().message.Data() : "");
            return 1;
        }
        const Result<String> json = db.ExportApiSchemaJson();
        if (json.IsErr()) {
            fprintf(stderr, "schema export failed: %.*s\n",
                    static_cast<int>(json.GetError().message.Size()),
                    json.GetError().message.Data() ? json.GetError().message.Data() : "");
            return 1;
        }
        const StringView sv = json.Value().View();
        fwrite(sv.Data(), 1u, sv.Size(), stdout);
        if (sv.Size() == 0u || sv.Data()[sv.Size() - 1u] != '\n') {
            fputc('\n', stdout);
        }
    }
    if (heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u) {
        fprintf(stderr, "schema tool leak: active=%llu bytes=%llu\n",
                static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()));
        return 3;
    }
    return 0;
}

int RunSelfTest() noexcept {
    HeapAllocator heap{};
    const AllocatorContext alloc = MakeAllocatorContext(heap);
    uint32_t checks = 0u;
    uint32_t failures = 0u;
    auto check = [&](bool cond, const char* label) noexcept {
        ++checks;
        if (!cond) {
            ++failures;
            fprintf(stderr, "FAIL data03 schema_tool self-test: %s\n", label);
        }
    };

    auto buildReorderedData03 = [&](ClassDB& db) noexcept -> Result<TypeID> {
        TypeInfo hudType{};
        hudType.typeGuid = kHudBindStateTypeGuid;
        hudType.schemaVersion = kHudBindStateSchemaVersion;
        Result<StringName> tn = db.InternName(StringView("HudBindState"));
        if (tn.IsErr()) return Result<TypeID>::Failure(tn.GetError());
        hudType.name = tn.Value();
        hudType.size = kHudBindStateSizeBytes;
        hudType.alignment = kHudBindStateAlignmentBytes;
        hudType.isTriviallyRelocatable = true;
        hudType.properties = Array<PropertyInfo>(alloc);
        hudType.methods = Array<MethodInfo>(alloc);
        hudType.signals = Array<SignalInfo>(alloc);
        const PropertyFlags kSavedObserve = PropertyFlags::Readable | PropertyFlags::Writable |
                                            PropertyFlags::Export | PropertyFlags::Observe | PropertyFlags::Save;
        const PropertyFlags kObserve =
            PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Export | PropertyFlags::Observe;

        // Deliberately register properties in reverse order to prove canonical export determinism.
        if (auto r = data03::detail::AppendProp(db, hudType.properties, kFieldIdBonusActive, "bonus_active", VariantType::Bool,
                                        kObserve, Variant::FromBool(false));
            r.IsErr())
            return Result<TypeID>::Failure(r.GetError());
        {
            Result<Variant> defStr = Variant::TryFromString(alloc, StringView("READY"));
            if (defStr.IsErr()) return Result<TypeID>::Failure(defStr.GetError());
            if (auto r = data03::detail::AppendProp(db, hudType.properties, kFieldIdStatusLabel, "status_label",
                                            VariantType::String, kObserve, static_cast<Variant&&>(defStr.Value()));
                r.IsErr())
                return Result<TypeID>::Failure(r.GetError());
        }
        if (auto r = data03::detail::AppendProp(db, hudType.properties, kFieldIdClicks, "clicks", VariantType::Int64, kObserve,
                                        Variant::FromInt64(0));
            r.IsErr())
            return Result<TypeID>::Failure(r.GetError());
        if (auto r = data03::detail::AppendProp(db, hudType.properties, kFieldIdGold, "gold", VariantType::Int64, kSavedObserve,
                                        Variant::FromInt64(50));
            r.IsErr())
            return Result<TypeID>::Failure(r.GetError());
        if (auto r = data03::detail::AppendProp(db, hudType.properties, kFieldIdScore, "score", VariantType::Int64,
                                        kSavedObserve, Variant::FromInt64(1789));
            r.IsErr())
            return Result<TypeID>::Failure(r.GetError());

        MethodInfo claimMethod{};
        Result<StringName> mn = db.InternName(StringView("ClaimGold"));
        Result<StringName> p0 = db.InternName(StringView("amount"));
        if (mn.IsErr() || p0.IsErr()) {
            return Result<TypeID>::Failure(Error{ErrorCode::OutOfMemory, "DATA03.Schema", "intern failed", 1u});
        }
        claimMethod.name = mn.Value();
        claimMethod.returnType = VariantType::Int64;
        claimMethod.hasSideEffects = true;
        claimMethod.parameters = Array<ParameterInfo>(alloc);
        ParameterInfo paramAmount{};
        paramAmount.name = p0.Value();
        paramAmount.variantType = VariantType::Int64;
        paramAmount.hasDefaultValue = true;
        paramAmount.defaultValue = Variant::FromInt64(25);
        if (!claimMethod.parameters.Reserve(1u) || !claimMethod.parameters.TryPushBack(paramAmount) ||
            !hudType.methods.Reserve(1u) ||
            !hudType.methods.TryPushBack(static_cast<MethodInfo&&>(claimMethod))) {
            return Result<TypeID>::Failure(Error{ErrorCode::OutOfMemory, "DATA03.Schema", "method push failed", 2u});
        }
        Result<TypeID> tid = db.RegisterType(hudType);
        if (tid.IsErr()) return tid;
        if (auto f = db.Freeze(); f.IsErr()) return Result<TypeID>::Failure(f.GetError());
        return tid;
    };

    auto makeValidBaseType = [&](ClassDB& db, TypeInfo& out, TypeGUID guid, const char* name) noexcept -> bool {
        out = TypeInfo{};
        out.typeGuid = guid;
        out.schemaVersion = kHudBindStateSchemaVersion;
        Result<StringName> tn = db.InternName(StringView(name));
        if (tn.IsErr()) return false;
        out.name = tn.Value();
        out.size = kHudBindStateSizeBytes;
        out.alignment = kHudBindStateAlignmentBytes;
        out.isTriviallyRelocatable = true;
        out.properties = Array<PropertyInfo>(alloc);
        out.methods = Array<MethodInfo>(alloc);
        out.signals = Array<SignalInfo>(alloc);
        out.tombstoneFieldIds = Array<uint64_t>(alloc);
        return true;
    };

    {
        ClassDB db1(alloc);
        ClassDB db2(alloc);
        ClassDB dbReordered(alloc);
        const Result<TypeID> t1 = RegisterData03Schema(db1, alloc);
        check(t1.IsOk(), "register db1");
        check(RegisterData03Schema(db2, alloc).IsOk(), "register db2");
        check(buildReorderedData03(dbReordered).IsOk(), "register reordered db");
        check(db2.CheckCompatibilityWith(db1).IsOk(), "identical compatibility");
        check(dbReordered.CheckCompatibilityWith(db1).IsOk(), "reordered compatibility");

        const Result<uint64_t> h1 = db1.ComputeSchemaHash();
        const Result<uint64_t> h2 = db2.ComputeSchemaHash();
        const Result<uint64_t> hReordered = dbReordered.ComputeSchemaHash();
        check(h1.IsOk() && h2.IsOk() && h1.Value() == h2.Value() && h1.Value() != 0u, "schema hash deterministic");
        check(hReordered.IsOk() && hReordered.Value() == h1.Value(), "schema hash order-independent");

        const Result<String> j1 = db1.ExportApiSchemaJson();
        const Result<String> j2 = db2.ExportApiSchemaJson();
        const Result<String> jReordered = dbReordered.ExportApiSchemaJson();
        check(j1.IsOk() && j2.IsOk() && j1.Value().View() == j2.Value().View(), "schema json deterministic");
        check(jReordered.IsOk() && jReordered.Value().View() == j1.Value().View(), "schema json order-independent");

        // Import -> Export round-trip preserves exact hash, canonical JSON, and compatibility.
        ClassDB dbImported(alloc);
        check(j1.IsOk() && dbImported.ImportApiSchemaJson(j1.Value().View()).IsOk(), "import exported schema json");
        const Result<uint64_t> hImported = dbImported.ComputeSchemaHash();
        const Result<String> jImported = dbImported.ExportApiSchemaJson();
        check(hImported.IsOk() && h1.IsOk() && hImported.Value() == h1.Value(), "imported schema hash matches");
        check(jImported.IsOk() && j1.IsOk() && jImported.Value().View() == j1.Value().View(),
              "imported schema json matches");
        check(dbImported.CheckCompatibilityWith(db1).IsOk(), "imported schema compatible with baseline");

        // Frozen ClassDB rejects new registrations and unseen intern names; Reset invalidates CachedType.
        check(db1.IsFrozen(), "db1 frozen");
        check(db1.InternName(StringView("unseen_after_freeze")).Code() == ErrorCode::InvalidState,
              "frozen db rejects new InternName");
        if (t1.IsOk()) {
            const Result<ClassDB::CachedType> cached = db1.CacheType(t1.Value());
            check(cached.IsOk() && db1.Resolve(cached.Value()) != nullptr, "cached type resolves before reset");
            const uint64_t genBeforeReset = db1.Generation();
            db1.Reset();
            check(!db1.IsFrozen() && db1.TypeCount() == 0u && db1.Generation() > genBeforeReset,
                  "reset clears db and bumps generation");
            check(cached.IsOk() && db1.Resolve(cached.Value()) == nullptr, "stale CachedType rejected after reset");
        }

        // Corrupt & duplicate field/type/method rejection (transactional: ClassDB remains untouched on failure).
        {
            ClassDB badDb(alloc);
            const PropertyFlags kObs = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Observe;

            // 1. Duplicate stableFieldId within same type.
            TypeInfo dupId{};
            check(makeValidBaseType(badDb, dupId, UINT64_C(0x4E560001), "DupIdType"), "build DupIdType");
            check(data03::detail::AppendProp(badDb, dupId.properties, 3001u, "a", VariantType::Int64, kObs,
                                     Variant::FromInt64(1))
                      .IsOk(),
                  "append a");
            check(data03::detail::AppendProp(badDb, dupId.properties, 3001u, "b", VariantType::Int64, kObs,
                                     Variant::FromInt64(2))
                      .IsOk(),
                  "append dup id b");
            check(badDb.RegisterType(dupId).Code() == ErrorCode::AlreadyExists && badDb.TypeCount() == 0u,
                  "reject duplicate stableFieldId");

            // 2. Duplicate property name within same type.
            TypeInfo dupName{};
            check(makeValidBaseType(badDb, dupName, UINT64_C(0x4E560002), "DupNameType"), "build DupNameType");
            check(data03::detail::AppendProp(badDb, dupName.properties, 3001u, "score", VariantType::Int64, kObs,
                                     Variant::FromInt64(1))
                      .IsOk(),
                  "append score 1");
            check(data03::detail::AppendProp(badDb, dupName.properties, 3002u, "score", VariantType::Int64, kObs,
                                     Variant::FromInt64(2))
                      .IsOk(),
                  "append dup name score");
            check(badDb.RegisterType(dupName).Code() == ErrorCode::AlreadyExists && badDb.TypeCount() == 0u,
                  "reject duplicate property name");

            // 3. Zero stableFieldId, zero typeGuid, zero schemaVersion, non-power-of-two alignment.
            TypeInfo zeroId{};
            check(makeValidBaseType(badDb, zeroId, UINT64_C(0x4E560003), "ZeroIdType"), "build ZeroIdType");
            check(data03::detail::AppendProp(badDb, zeroId.properties, 0u, "bad", VariantType::Int64, kObs,
                                     Variant::FromInt64(0))
                      .IsOk(),
                  "append zero id");
            check(badDb.RegisterType(zeroId).Code() == ErrorCode::InvalidArgument, "reject zero stableFieldId");

            TypeInfo badHeader{};
            check(makeValidBaseType(badDb, badHeader, UINT64_C(0x4E560004), "BadHeader"), "build BadHeader");
            badHeader.typeGuid = 0u;
            check(badDb.RegisterType(badHeader).Code() == ErrorCode::InvalidArgument, "reject zero typeGuid");
            badHeader.typeGuid = UINT64_C(0x4E560004);
            badHeader.schemaVersion = 0u;
            check(badDb.RegisterType(badHeader).Code() == ErrorCode::InvalidArgument, "reject zero schemaVersion");
            badHeader.schemaVersion = 1u;
            badHeader.alignment = 3u;
            check(badDb.RegisterType(badHeader).Code() == ErrorCode::InvalidAlignment, "reject non-pow2 alignment");

            // 4. Forbidden Transient+Save flags, default type mismatch, non-finite Float64 default.
            TypeInfo badFlags{};
            check(makeValidBaseType(badDb, badFlags, UINT64_C(0x4E560005), "BadFlags"), "build BadFlags");
            check(data03::detail::AppendProp(badDb, badFlags.properties, 3010u, "ts", VariantType::Int64,
                                     PropertyFlags::Transient | PropertyFlags::Save, Variant::FromInt64(0))
                      .IsOk(),
                  "append Transient+Save");
            check(badDb.RegisterType(badFlags).Code() == ErrorCode::InvalidArgument, "reject Transient+Save");

            TypeInfo badDefault{};
            check(makeValidBaseType(badDb, badDefault, UINT64_C(0x4E560006), "BadDefault"), "build BadDefault");
            check(data03::detail::AppendProp(badDb, badDefault.properties, 3011u, "mismatch", VariantType::Int64, kObs,
                                     Variant::FromBool(true))
                      .IsOk(),
                  "append mismatched default");
            check(badDb.RegisterType(badDefault).Code() == ErrorCode::InvalidArgument, "reject default type mismatch");

            TypeInfo badFloat{};
            check(makeValidBaseType(badDb, badFloat, UINT64_C(0x4E560007), "BadFloat"), "build BadFloat");
            check(data03::detail::AppendProp(badDb, badFloat.properties, 3012u, "nan_val", VariantType::Float64, kObs,
                                     Variant::FromFloat64(static_cast<double>(NAN)))
                      .IsOk(),
                  "append NaN default");
            check(badDb.RegisterType(badFloat).Code() == ErrorCode::InvalidArgument, "reject NaN default");

            // 5. Tombstone collision: stableFieldId reuses tombstoneFieldIds entry.
            TypeInfo badTomb{};
            check(makeValidBaseType(badDb, badTomb, UINT64_C(0x4E560008), "BadTomb"), "build BadTomb");
            check(data03::detail::AppendProp(badDb, badTomb.properties, 3020u, "live", VariantType::Int64, kObs,
                                     Variant::FromInt64(0))
                      .IsOk(),
                  "append live prop");
            check(badTomb.tombstoneFieldIds.Reserve(1u) && badTomb.tombstoneFieldIds.TryPushBack(3020u),
                  "push colliding tombstone");
            check(badDb.RegisterType(badTomb).Code() == ErrorCode::AlreadyExists, "reject tombstone reuse");

            // 6. Ambiguous duplicate method overload & non-trailing default parameter.
            TypeInfo badMethod{};
            check(makeValidBaseType(badDb, badMethod, UINT64_C(0x4E560009), "BadMethod"), "build BadMethod");
            Result<StringName> fn = badDb.InternName(StringView("Ping"));
            Result<StringName> pa = badDb.InternName(StringView("a"));
            Result<StringName> pb = badDb.InternName(StringView("b"));
            check(fn.IsOk() && pa.IsOk() && pb.IsOk(), "intern method names");
            if (fn.IsOk() && pa.IsOk() && pb.IsOk()) {
                MethodInfo mBadParam{};
                mBadParam.name = fn.Value();
                mBadParam.returnType = VariantType::Int64;
                mBadParam.parameters = Array<ParameterInfo>(alloc);
                ParameterInfo pDef{};
                pDef.name = pa.Value();
                pDef.variantType = VariantType::Int64;
                pDef.hasDefaultValue = true;
                pDef.defaultValue = Variant::FromInt64(1);
                ParameterInfo pReq{};
                pReq.name = pb.Value();
                pReq.variantType = VariantType::Int64;
                pReq.hasDefaultValue = false;
                check(mBadParam.parameters.Reserve(2u) && mBadParam.parameters.TryPushBack(pDef) &&
                          mBadParam.parameters.TryPushBack(pReq) && badMethod.methods.Reserve(1u) &&
                          badMethod.methods.TryPushBack(static_cast<MethodInfo&&>(mBadParam)),
                      "push non-trailing default method");
                check(badDb.RegisterType(badMethod).Code() == ErrorCode::InvalidArgument,
                      "reject non-trailing default param");

                badMethod.methods.Clear();
                for (int k = 0; k < 2; ++k) {
                    MethodInfo dupM{};
                    dupM.name = fn.Value();
                    dupM.returnType = VariantType::Int64;
                    dupM.parameters = Array<ParameterInfo>(alloc);
                    check(badMethod.methods.Reserve(2u) &&
                              badMethod.methods.TryPushBack(static_cast<MethodInfo&&>(dupM)),
                          "push dup method");
                }
                check(badDb.RegisterType(badMethod).Code() == ErrorCode::AlreadyExists,
                      "reject duplicate method signature");
            }

            // 7. Invalid identifier encoding (embedded NUL & invalid UTF-8).
            const char nulName[4] = {'a', '\0', 'b', '\0'};
            check(badDb.InternName(StringView(nulName, 3u)).Code() == ErrorCode::InvalidEncoding,
                  "reject embedded NUL identifier");
            check(badDb.InternName(StringView("\xFF\xFE", 2u)).Code() == ErrorCode::InvalidEncoding,
                  "reject invalid UTF-8 identifier");

            // 8. Duplicate TypeGUID / duplicate type name across registrations leaves original intact.
            TypeInfo validA{};
            check(makeValidBaseType(badDb, validA, UINT64_C(0x4E560010), "ValidA"), "build ValidA");
            check(badDb.RegisterType(validA).IsOk() && badDb.TypeCount() == 1u, "register ValidA");
            TypeInfo dupGuid{};
            check(makeValidBaseType(badDb, dupGuid, UINT64_C(0x4E560010), "OtherName"), "build dupGuid");
            check(badDb.RegisterType(dupGuid).Code() == ErrorCode::AlreadyExists && badDb.TypeCount() == 1u,
                  "reject duplicate TypeGUID");
            TypeInfo dupTypeName{};
            check(makeValidBaseType(badDb, dupTypeName, UINT64_C(0x4E560011), "ValidA"), "build dupTypeName");
            check(badDb.RegisterType(dupTypeName).Code() == ErrorCode::AlreadyExists && badDb.TypeCount() == 1u,
                  "reject duplicate type name");
        }

        // Corrupt JSON import rejection (must fail cleanly and preserve existing db contents).
        {
            const char* corruptInputs[] = {
                "",
                "not json",
                "{\"types\":[",
                "{\"schemaVersion\":999,\"types\":[]}",
                "{\"schemaVersion\":1,\"types\":[{\"name\":\"Bad\",\"typeGuid\":\"0x0\"}]}",
            };
            for (size_t i = 0u; i < sizeof(corruptInputs) / sizeof(corruptInputs[0]); ++i) {
                ClassDB tmpDb(alloc);
                check(tmpDb.ImportApiSchemaJson(StringView(corruptInputs[i])).IsErr(), "reject corrupt schema json");
                check(tmpDb.TypeCount() == 0u, "corrupt import leaves ClassDB empty");
            }
            // Transactional import: failed import into an already populated ClassDB does not corrupt existing state.
            check(dbImported.ImportApiSchemaJson(StringView("{\"types\":[broken")).IsErr(),
                  "corrupt import rejected on populated db");
            check(dbImported.TypeCount() == 1u && dbImported.FindByGuid(kHudBindStateTypeGuid) != nullptr,
                  "populated db preserved after corrupt import");
        }

        // Schema compatibility regression detection (CheckCompatibilityDetailed).
        {
            const PropertyFlags kNoSave = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Export |
                                          PropertyFlags::Observe;

            // 1. Narrowing retype: score (2001) Int64 -> Bool (also omits Save flag).
            ClassDB narrowedDb(alloc);
            TypeInfo narrowedType{};
            check(makeValidBaseType(narrowedDb, narrowedType, kHudBindStateTypeGuid, "HudBindState"),
                  "build narrowed compat type");
            check(data03::detail::AppendProp(narrowedDb, narrowedType.properties, kFieldIdScore, "score",
                                             VariantType::Bool, kNoSave, Variant::FromBool(false))
                      .IsOk(),
                  "append narrowed score");
            check(narrowedDb.RegisterType(narrowedType).IsOk() && narrowedDb.Freeze().IsOk(),
                  "register narrowed compat type");
            CompatibilityIssue narrowedIssue{};
            const Result<void> narrowedCompat = narrowedDb.CheckCompatibilityDetailed(db2, narrowedIssue);
            check(narrowedCompat.IsErr() && narrowedIssue.kind == CompatibilityIssue::Kind::PropertyTypeNarrowed &&
                      narrowedIssue.stableFieldId == kFieldIdScore,
                  "detect narrowed score incompatibility");

            // 2. Non-narrowing incompatible retype: score (2001) Int64 -> String.
            ClassDB changedDb(alloc);
            TypeInfo changedType{};
            check(makeValidBaseType(changedDb, changedType, kHudBindStateTypeGuid, "HudBindState"),
                  "build changed compat type");
            Result<Variant> strDef = Variant::TryFromString(alloc, StringView("0"));
            check(strDef.IsOk(), "alloc string default for retyped score");
            if (strDef.IsOk()) {
                check(data03::detail::AppendProp(changedDb, changedType.properties, kFieldIdScore, "score",
                                                 VariantType::String, kNoSave, static_cast<Variant&&>(strDef.Value()))
                          .IsOk(),
                      "append retyped score");
                check(changedDb.RegisterType(changedType).IsOk() && changedDb.Freeze().IsOk(),
                      "register changed compat type");
                CompatibilityIssue changedIssue{};
                const Result<void> changedCompat = changedDb.CheckCompatibilityDetailed(db2, changedIssue);
                check(changedCompat.IsErr() && changedIssue.kind == CompatibilityIssue::Kind::PropertyTypeChanged &&
                          changedIssue.stableFieldId == kFieldIdScore,
                      "detect retyped score incompatibility");
            }

            // 3. Layout ABI incompatibility: HudBindState loses trivial relocatability.
            ClassDB badLayoutDb(alloc);
            TypeInfo badLayoutType{};
            check(makeValidBaseType(badLayoutDb, badLayoutType, kHudBindStateTypeGuid, "HudBindState"),
                  "build bad layout compat type");
            badLayoutType.isTriviallyRelocatable = false;
            check(badLayoutDb.RegisterType(badLayoutType).IsOk() && badLayoutDb.Freeze().IsOk(),
                  "register bad layout compat type");
            CompatibilityIssue layoutIssue{};
            const Result<void> layoutCompat = badLayoutDb.CheckCompatibilityDetailed(db2, layoutIssue);
            check(layoutCompat.IsErr() && layoutIssue.kind == CompatibilityIssue::Kind::TypeLayoutIncompatible &&
                      layoutIssue.ownerGuid == kHudBindStateTypeGuid,
                  "detect layout relocatability incompatibility");
        }
    }

    check(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u, "zero leaks");
    printf("DATA03_SCHEMA_TOOL_SELFTEST checks=%u failures=%u leaks=%llu\n", checks, failures,
           static_cast<unsigned long long>(heap.ActiveCount()));
    return failures == 0u ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && strcmp(argv[1], "--emit-schema") == 0) {
        return EmitSchema();
    }
    if (argc >= 2 && strcmp(argv[1], "--self-test") == 0) {
        return RunSelfTest();
    }
    fprintf(stderr, "Usage: nova_data03_schema_tool [--emit-schema | --self-test]\n");
    return 1;
}

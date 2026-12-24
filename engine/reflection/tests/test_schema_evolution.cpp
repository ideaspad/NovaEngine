#include <limits>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <utility>

#include "registry/schema_evolution.hpp"
#include "test_harness.hpp"

namespace nova::test {

namespace {

size_t FindSubstr(StringView haystack, const char* needle) {
    const size_t needleLen = strlen(needle);
    if (needleLen > haystack.Size()) {
        return static_cast<size_t>(-1);
    }
    for (size_t i = 0; i + needleLen <= haystack.Size(); ++i) {
        if (needleLen == 0 || memcmp(haystack.Data() + i, needle, needleLen) == 0) {
            return i;
        }
    }
    return static_cast<size_t>(-1);
}

bool HasSubstr(StringView haystack, const char* needle) {
    return FindSubstr(haystack, needle) != static_cast<size_t>(-1);
}

PropertyInfo MakeEvolProperty(ClassDB& db, uint64_t stableFieldId, const char* name, VariantType type,
                              PropertyFlags flags, const Variant& defaultValue) {
    PropertyInfo prop;
    prop.stableFieldId = stableFieldId;
    prop.name = Name(db, name);
    prop.variantType = type;
    prop.flags = flags;
    prop.defaultValue = defaultValue;
    return prop;
}

bool PushProp(TypeInfo& type, const PropertyInfo& prop) {
    return type.properties.Reserve(type.properties.Size() + 1) && type.properties.TryPushBack(prop);
}

bool PushTombstone(TypeInfo& type, uint64_t fieldId) {
    return type.tombstoneFieldIds.Reserve(type.tombstoneFieldIds.Size() + 1) &&
           type.tombstoneFieldIds.TryPushBack(fieldId);
}

bool RegisterStatusEnum(ClassDB& db, bool includeStunned) {
    EnumInfo status;
    status.enumGuid = 801;
    status.name = Name(db, "UnitStatus");
    status.values = Array<EnumValueInfo>(db.Allocator());
    (void)status.values.Reserve(includeStunned ? 3 : 2);
    (void)status.values.TryPushBack(EnumValueInfo{Name(db, "Alive"), 1});
    (void)status.values.TryPushBack(EnumValueInfo{Name(db, "Dead"), 2});
    if (includeStunned) {
        (void)status.values.TryPushBack(EnumValueInfo{Name(db, "Stunned"), 3});
    }
    return db.RegisterEnum(status).IsOk();
}

bool BuildPlayerV1(ClassDB& db) {
    if (!RegisterStatusEnum(db, false)) {
        return false;
    }
    TypeInfo player;
    player.typeGuid = 8001;
    player.name = Name(db, "PlayerProfile");
    player.schemaVersion = 1;
    player.semanticVersion = SchemaSemVer{1, 0, 0};
    player.compatibilityPolicy = CompatibilityPolicy::StrictBackward;
    player.size = 64;
    player.alignment = 8;
    player.properties = Array<PropertyInfo>(db.Allocator());
    player.methods = Array<MethodInfo>(db.Allocator());
    player.signals = Array<SignalInfo>(db.Allocator());
    player.tombstoneFieldIds = Array<uint64_t>(db.Allocator());

    PropertyInfo hp = MakeEvolProperty(db, 10, "hp", VariantType::Int64,
                                       PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save,
                                       Variant::FromInt64(100));
    hp.hint.minValue = 0.0f;
    hp.hint.maxValue = 1000.0f;
    (void)PushProp(player, hp);

    PropertyInfo status = MakeEvolProperty(db, 20, "status", VariantType::Int64,
                                           PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save,
                                           Variant::FromInt64(1));
    status.exactTypeGuid = 801;
    (void)PushProp(player, status);

    PropertyInfo legacyFlag = MakeEvolProperty(db, 30, "legacy_flag", VariantType::Bool,
                                               PropertyFlags::Readable | PropertyFlags::Save, Variant::FromBool(false));
    (void)PushProp(player, legacyFlag);

    (void)PushTombstone(player, 5);
    return db.RegisterType(player).IsOk();
}

bool BuildPlayerV2Additive(ClassDB& db, bool reversePropOrder, bool recordAlias) {
    if (!RegisterStatusEnum(db, true)) {
        return false;
    }
    TypeInfo player;
    player.typeGuid = 8001;
    player.name = Name(db, "PlayerProfile");
    player.schemaVersion = 2;
    player.semanticVersion = SchemaSemVer{1, 1, 0};
    player.compatibilityPolicy =
            recordAlias ? CompatibilityPolicy::StrictAliasRequired : CompatibilityPolicy::StrictBackward;
    player.size = 96;
    player.alignment = 8;
    player.properties = Array<PropertyInfo>(db.Allocator());
    player.methods = Array<MethodInfo>(db.Allocator());
    player.signals = Array<SignalInfo>(db.Allocator());
    player.tombstoneFieldIds = Array<uint64_t>(db.Allocator());

    PropertyInfo hp = MakeEvolProperty(
            db, 10, "health_points", VariantType::Int64,
            PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save | PropertyFlags::Observe,
            Variant::FromInt64(100));
    hp.hint.minValue = 0.0f;
    hp.hint.maxValue = 1000.0f;
    hp.evolution.introducedInVersion = 1;
    if (recordAlias) {
        (void)hp.evolution.TryAddAlias(Name(db, "hp"));
        (void)hp.evolution.TryAddAlias(Name(db, "hit_points"));
    }

    PropertyInfo status = MakeEvolProperty(db, 20, "status", VariantType::Int64,
                                           PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save,
                                           Variant::FromInt64(1));
    status.exactTypeGuid = 801;
    status.evolution.introducedInVersion = 1;

    PropertyInfo legacyFlag = MakeEvolProperty(db, 30, "legacy_flag", VariantType::Bool,
                                               PropertyFlags::Readable | PropertyFlags::Save, Variant::FromBool(false));
    legacyFlag.evolution.introducedInVersion = 1;
    legacyFlag.evolution.isDeprecated = true;
    legacyFlag.evolution.deprecatedInVersion = 2;
    legacyFlag.evolution.deprecationMessage = Name(db, "replaced by status");

    Variant defaultTag;
    if (!defaultTag.TrySetString(db.Allocator(), StringView("rookie"))) {
        return false;
    }
    PropertyInfo title = MakeEvolProperty(db, 40, "title", VariantType::String,
                                          PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save,
                                          defaultTag);
    title.evolution.introducedInVersion = 2;

    PropertyInfo spawn = MakeEvolProperty(db, 50, "spawn_pos", VariantType::Vec2,
                                          PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save,
                                          Variant::FromVec2(Vec2(4.0f, 8.0f)));
    spawn.evolution.introducedInVersion = 2;

    if (reversePropOrder) {
        (void)PushProp(player, spawn);
        (void)PushProp(player, title);
        (void)PushProp(player, legacyFlag);
        (void)PushProp(player, status);
        (void)PushProp(player, hp);
    } else {
        (void)PushProp(player, hp);
        (void)PushProp(player, status);
        (void)PushProp(player, legacyFlag);
        (void)PushProp(player, title);
        (void)PushProp(player, spawn);
    }

    (void)PushTombstone(player, 5);
    return db.RegisterType(player).IsOk();
}

Result<Variant> CentsToDollarsTransform(void* userContext, const Variant& oldValue, const PropertyInfo& targetProp,
                                        AllocatorContext allocator) noexcept {
    (void)userContext;
    (void)allocator;
    if (targetProp.variantType != VariantType::Float64) {
        return Result<Variant>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("TestTransform"), StringView("expected Float64"), 0});
    }
    int64_t cents = 0;
    if (!oldValue.TryGetInt64(cents) || cents < 0) {
        return Result<Variant>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("TestTransform"), StringView("negative cents rejected"), 0});
    }
    return Result<Variant>::Success(Variant::FromFloat64(static_cast<double>(cents) / 100.0));
}

Result<Variant> FailingTransform(void* userContext, const Variant& oldValue, const PropertyInfo& targetProp,
                                 AllocatorContext allocator) noexcept {
    (void)userContext;
    (void)oldValue;
    (void)targetProp;
    (void)allocator;
    return Result<Variant>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("TestTransform"), StringView("injected transform failure"), 0});
}

void C19Evol01SafeAdditiveUpgrade(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB v1(allocator.Context());
        ClassDB v2A(allocator.Context());
        ClassDB v2B(allocator.Context());
        NOVA_CHECK(context, BuildPlayerV1(v1) && v1.Freeze().IsOk());
        NOVA_CHECK(context, BuildPlayerV2Additive(v2A, false, true) && v2A.Freeze().IsOk());
        NOVA_CHECK(context, BuildPlayerV2Additive(v2B, true, true) && v2B.Freeze().IsOk());

        const Result<SchemaDiffReport> diffA =
                CompareSchemas(v1, v2A, CompatibilityPolicy::StrictAliasRequired, allocator.Context());
        const Result<SchemaDiffReport> diffB =
                CompareSchemas(v1, v2B, CompatibilityPolicy::StrictAliasRequired, allocator.Context());
        NOVA_CHECK(context, diffA.IsOk() && diffB.IsOk());
        if (diffA.IsErr() || diffB.IsErr()) {
            return;
        }
        const SchemaDiffReport& rep = diffA.Value();
        NOVA_CHECK(context, rep.isCompatible && !rep.HasBreakingChanges() && rep.breakingCount == 0);
        NOVA_CHECK(context, rep.additiveCount >= 6); // enum val + alias rename + perm widen + deprecated + 2 new props

        bool sawEnumAdded = false;
        bool sawRenamedWithAlias = false;
        bool sawPermWidened = false;
        bool sawDeprecated = false;
        bool sawTitleAdded = false;
        bool sawSpawnAdded = false;
        for (size_t i = 0; i < rep.entries.Size(); ++i) {
            const SchemaDiffEntry& e = *rep.entries.TryGet(i);
            if (e.kind == SchemaChangeKind::EnumValueAdded && e.memberName == StringView("Stunned")) {
                sawEnumAdded = true;
            }
            if (e.kind == SchemaChangeKind::PropertyRenamedWithAlias && e.stableFieldId == 10 &&
                e.previousName == StringView("hp") && e.memberName == StringView("health_points")) {
                sawRenamedWithAlias = true;
            }
            if (e.kind == SchemaChangeKind::PropertyPermissionWidened && e.stableFieldId == 10 &&
                HasFlag(e.addedFlags, PropertyFlags::Observe)) {
                sawPermWidened = true;
            }
            if (e.kind == SchemaChangeKind::PropertyDeprecated && e.stableFieldId == 30) {
                sawDeprecated = true;
            }
            if (e.kind == SchemaChangeKind::PropertyAdded && e.stableFieldId == 40) {
                sawTitleAdded = true;
            }
            if (e.kind == SchemaChangeKind::PropertyAdded && e.stableFieldId == 50) {
                sawSpawnAdded = true;
            }
        }
        NOVA_CHECK(context, sawEnumAdded && sawRenamedWithAlias && sawPermWidened && sawDeprecated && sawTitleAdded &&
                                    sawSpawnAdded);

        // Machine-readable diff JSON determinism independent of registration order.
        const Result<String> jsonA = FormatSchemaDiffJson(diffA.Value(), allocator.Context());
        const Result<String> jsonB = FormatSchemaDiffJson(diffB.Value(), allocator.Context());
        NOVA_CHECK(context, jsonA.IsOk() && jsonB.IsOk() && jsonA.Value().View() == jsonB.Value().View());
        if (jsonA.IsOk()) {
            NOVA_CHECK(context, HasSubstr(jsonA.Value().View(), "\"compatible\": true"));
            NOVA_CHECK(context, HasSubstr(jsonA.Value().View(), "\"PropertyRenamedWithAlias\""));
            NOVA_CHECK(context, HasSubstr(jsonA.Value().View(), "\"PropertyAdded\""));
            NOVA_CHECK(context, HasSubstr(jsonA.Value().View(), "\"PropertyDeprecated\""));
        }

        // Migrate v1 ID-keyed bag -> v2: existing preserved/renamed, new fields hydrated with defaults.
        PropertyBag bag(allocator.Context());
        bag.typeGuid = 8001;
        bag.schemaVersion = 1;
        bag.semanticVersion = SchemaSemVer{1, 0, 0};
        NOVA_CHECK(context, bag.SetById(10, StringView("hp"), Variant::FromInt64(88)).IsOk());
        NOVA_CHECK(context, bag.SetById(20, StringView("status"), Variant::FromInt64(1)).IsOk());
        NOVA_CHECK(context, bag.SetById(30, StringView("legacy_flag"), Variant::FromBool(true)).IsOk());

        MigrationReport migReport{};
        const Result<void> migRes =
                MigrateRecord(v1, v2A, bag, migReport, CompatibilityPolicy::StrictAliasRequired);
        NOVA_CHECK(context, migRes.IsOk() && !migReport.rolledBack);
        NOVA_CHECK(context, bag.schemaVersion == 2 && bag.semanticVersion == SchemaSemVer{1, 1, 0});
        NOVA_CHECK(context, bag.Count() == 5);
        NOVA_CHECK(context, migReport.fieldsPreserved == 2 && migReport.fieldsRenamed == 1 &&
                                    migReport.fieldsHydrated == 2 && migReport.fieldsDropped == 0);

        const PropertyBagEntry* hpEntry = bag.FindById(10);
        const PropertyBagEntry* titleEntry = bag.FindById(40);
        const PropertyBagEntry* spawnEntry = bag.FindById(50);
        NOVA_CHECK(context, hpEntry != nullptr && hpEntry->name == StringView("health_points"));
        int64_t hpVal = 0;
        NOVA_CHECK(context, hpEntry != nullptr && hpEntry->value.TryGetInt64(hpVal) && hpVal == 88);
        NOVA_CHECK(context, titleEntry != nullptr && titleEntry->value.AsStringView() == StringView("rookie"));
        Vec2 spawnVal;
        NOVA_CHECK(context, spawnEntry != nullptr && spawnEntry->value.TryGetVec2(spawnVal) && spawnVal.x == 4.0f &&
                                    spawnVal.y == 8.0f);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C19Evol02AliasRenameAndLookup(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB v1(allocator.Context());
        ClassDB v2Aliased(allocator.Context());
        ClassDB v2Unaliased(allocator.Context());
        NOVA_CHECK(context, BuildPlayerV1(v1) && v1.Freeze().IsOk());
        NOVA_CHECK(context, BuildPlayerV2Additive(v2Aliased, false, true) && v2Aliased.Freeze().IsOk());
        NOVA_CHECK(context, BuildPlayerV2Additive(v2Unaliased, false, false) && v2Unaliased.Freeze().IsOk());

        // FindPropertyByNameOrAlias checks.
        const TypeInfo* t2 = v2Aliased.FindByGuid(8001);
        NOVA_CHECK(context, t2 != nullptr);
        if (t2 != nullptr) {
            bool viaAlias = false;
            const PropertyInfo* direct = v2Aliased.FindPropertyByNameOrAlias(t2->typeId, StringView("health_points"), &viaAlias);
            NOVA_CHECK(context, direct != nullptr && direct->stableFieldId == 10 && !viaAlias);
            const PropertyInfo* byHp = v2Aliased.FindPropertyByNameOrAlias(t2->typeId, StringView("hp"), &viaAlias);
            NOVA_CHECK(context, byHp != nullptr && byHp->stableFieldId == 10 && viaAlias);
            const PropertyInfo* byHit = v2Aliased.FindPropertyByNameOrAlias(t2->typeId, StringView("hit_points"), &viaAlias);
            NOVA_CHECK(context, byHit != nullptr && byHit->stableFieldId == 10 && viaAlias);
            NOVA_CHECK(context, v2Aliased.FindPropertyByNameOrAlias(t2->typeId, StringView("missing"), &viaAlias) == nullptr &&
                                        !viaAlias);
        }

        // StrictAliasRequired rejects rename without recorded alias; StrictBackward permits it with migration notice.
        {
            const Result<SchemaDiffReport> strictDiff =
                    CompareSchemas(v1, v2Unaliased, CompatibilityPolicy::StrictAliasRequired, allocator.Context());
            NOVA_CHECK(context, strictDiff.IsOk() && !strictDiff.Value().isCompatible &&
                                        strictDiff.Value().breakingCount == 1);

            const Result<SchemaDiffReport> backwardDiff =
                    CompareSchemas(v1, v2Unaliased, CompatibilityPolicy::StrictBackward, allocator.Context());
            NOVA_CHECK(context, backwardDiff.IsOk() && backwardDiff.Value().isCompatible &&
                                        backwardDiff.Value().requiresMigration && backwardDiff.Value().migrationCount == 1);
        }

        // Name-keyed property bag (e.g. from plugin/JSON save) migrates via alias "hit_points" -> "health_points".
        {
            PropertyBag bag(allocator.Context());
            bag.typeGuid = 8001;
            bag.schemaVersion = 1;
            bag.semanticVersion = SchemaSemVer{1, 0, 0};
            NOVA_CHECK(context, bag.SetByName(StringView("hit_points"), Variant::FromInt64(42)).IsOk());
            NOVA_CHECK(context, bag.SetByName(StringView("status"), Variant::FromInt64(2)).IsOk());

            MigrationReport report{};
            NOVA_CHECK(context, MigrateRecord(v1, v2Aliased, bag, report, CompatibilityPolicy::StrictAliasRequired).IsOk());
            NOVA_CHECK(context, !report.rolledBack && report.fieldsRenamed == 1 && report.fieldsPreserved == 1 &&
                                        report.fieldsHydrated == 3);
            const PropertyBagEntry* migratedHp = bag.FindByName(StringView("health_points"));
            int64_t val = 0;
            NOVA_CHECK(context, migratedHp != nullptr && migratedHp->stableFieldId == 10 &&
                                        migratedHp->value.TryGetInt64(val) && val == 42);
            NOVA_CHECK(context, bag.FindByName(StringView("hit_points")) == nullptr);
        }

        // Conflicting bag with BOTH alias "hp" AND canonical "health_points" must fail and roll back cleanly.
        {
            PropertyBag conflictBag(allocator.Context());
            conflictBag.typeGuid = 8001;
            conflictBag.schemaVersion = 1;
            conflictBag.semanticVersion = SchemaSemVer{1, 0, 0};
            NOVA_CHECK(context, conflictBag.SetByName(StringView("hp"), Variant::FromInt64(10)).IsOk());
            NOVA_CHECK(context, conflictBag.SetByName(StringView("health_points"), Variant::FromInt64(20)).IsOk());
            const Result<PropertyBag> snapshot = conflictBag.TryClone(allocator.Context());
            NOVA_CHECK(context, snapshot.IsOk());

            MigrationReport report{};
            const Result<void> res = MigrateRecord(v1, v2Aliased, conflictBag, report);
            NOVA_CHECK(context, res.IsErr() && res.Code() == ErrorCode::AlreadyExists && report.rolledBack);
            NOVA_CHECK(context, snapshot.IsOk() && conflictBag.Equals(snapshot.Value()));
        }

        // Registration rejects invalid/colliding aliases transactionally.
        {
            ClassDB badDb(allocator.Context());
            TypeInfo t;
            t.typeGuid = 8099;
            t.name = Name(badDb, "BadAliasType");
            t.schemaVersion = 1;
            t.properties = Array<PropertyInfo>(badDb.Allocator());
            t.methods = Array<MethodInfo>(badDb.Allocator());
            t.signals = Array<SignalInfo>(badDb.Allocator());
            PropertyInfo p1 = MakeEvolProperty(badDb, 1, "alpha", VariantType::Int64, PropertyFlags::Save,
                                               Variant::FromInt64(0));
            PropertyInfo p2 = MakeEvolProperty(badDb, 2, "beta", VariantType::Int64, PropertyFlags::Save,
                                               Variant::FromInt64(0));
            (void)p2.evolution.TryAddAlias(Name(badDb, "alpha")); // collides with p1's canonical name
            (void)PushProp(t, p1);
            (void)PushProp(t, p2);
            const Result<TypeID> reg = badDb.RegisterType(t);
            NOVA_CHECK(context, reg.IsErr() && reg.Code() == ErrorCode::AlreadyExists && badDb.TypeCount() == 0);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C19Evol03BreakingChangeRejectionAndMajorPolicy(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB v1(allocator.Context());
        NOVA_CHECK(context, BuildPlayerV1(v1) && v1.Freeze().IsOk());

        // 1. Field removal WITHOUT tombstone rejected under ALL policies (even AllowMajorBreaking + major bump).
        {
            ClassDB removedNoTomb(allocator.Context());
            NOVA_CHECK(context, RegisterStatusEnum(removedNoTomb, false));
            TypeInfo t;
            t.typeGuid = 8001;
            t.name = Name(removedNoTomb, "PlayerProfile");
            t.schemaVersion = 2;
            t.semanticVersion = SchemaSemVer{2, 0, 0};
            t.properties = Array<PropertyInfo>(removedNoTomb.Allocator());
            t.methods = Array<MethodInfo>(removedNoTomb.Allocator());
            t.signals = Array<SignalInfo>(removedNoTomb.Allocator());
            t.tombstoneFieldIds = Array<uint64_t>(removedNoTomb.Allocator());
            (void)PushProp(t, MakeEvolProperty(removedNoTomb, 10, "hp", VariantType::Int64,
                                               PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save,
                                               Variant::FromInt64(100)));
            (void)PushProp(t, MakeEvolProperty(removedNoTomb, 20, "status", VariantType::Int64,
                                               PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save,
                                               Variant::FromInt64(1)));
            // Field 30 dropped WITHOUT adding 30 to tombstoneFieldIds!
            (void)PushTombstone(t, 5);
            NOVA_CHECK(context, removedNoTomb.RegisterType(t).IsOk());

            const Result<SchemaDiffReport> diffStrict =
                    CompareSchemas(v1, removedNoTomb, CompatibilityPolicy::StrictBackward, allocator.Context());
            const Result<SchemaDiffReport> diffMajor =
                    CompareSchemas(v1, removedNoTomb, CompatibilityPolicy::AllowMajorBreaking, allocator.Context());
            NOVA_CHECK(context, diffStrict.IsOk() && !diffStrict.Value().isCompatible);
            NOVA_CHECK(context, diffMajor.IsOk() && !diffMajor.Value().isCompatible);
            bool sawNoTomb = false;
            for (size_t i = 0; diffMajor.IsOk() && i < diffMajor.Value().entries.Size(); ++i) {
                if (diffMajor.Value().entries.TryGet(i)->kind == SchemaChangeKind::PropertyRemovedWithoutTombstone &&
                    diffMajor.Value().entries.TryGet(i)->stableFieldId == 30) {
                    sawNoTomb = true;
                }
            }
            NOVA_CHECK(context, sawNoTomb);
            NOVA_CHECK(context,
                       BuildMigrationDescriptor(v1, removedNoTomb, 8001, CompatibilityPolicy::AllowMajorBreaking,
                                                allocator.Context())
                               .IsErr());
        }

        // 2. Permission downgrade (lost Writable & Save) rejected under StrictBackward.
        {
            ClassDB permDown(allocator.Context());
            NOVA_CHECK(context, RegisterStatusEnum(permDown, false));
            TypeInfo t;
            t.typeGuid = 8001;
            t.name = Name(permDown, "PlayerProfile");
            t.schemaVersion = 2;
            t.semanticVersion = SchemaSemVer{1, 1, 0};
            t.properties = Array<PropertyInfo>(permDown.Allocator());
            t.methods = Array<MethodInfo>(permDown.Allocator());
            t.signals = Array<SignalInfo>(permDown.Allocator());
            t.tombstoneFieldIds = Array<uint64_t>(permDown.Allocator());
            (void)PushProp(t, MakeEvolProperty(permDown, 10, "hp", VariantType::Int64, PropertyFlags::Readable,
                                               Variant::FromInt64(100))); // lost Writable + Save
            PropertyInfo st = MakeEvolProperty(permDown, 20, "status", VariantType::Int64,
                                               PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save,
                                               Variant::FromInt64(1));
            st.exactTypeGuid = 801;
            (void)PushProp(t, st);
            (void)PushProp(t, MakeEvolProperty(permDown, 30, "legacy_flag", VariantType::Bool,
                                               PropertyFlags::Readable | PropertyFlags::Save, Variant::FromBool(false)));
            (void)PushTombstone(t, 5);
            NOVA_CHECK(context, permDown.RegisterType(t).IsOk());

            const Result<SchemaDiffReport> diff =
                    CompareSchemas(v1, permDown, CompatibilityPolicy::StrictBackward, allocator.Context());
            NOVA_CHECK(context, diff.IsOk() && !diff.Value().isCompatible);
            bool sawPermDown = false;
            for (size_t i = 0; diff.IsOk() && i < diff.Value().entries.Size(); ++i) {
                const SchemaDiffEntry& e = *diff.Value().entries.TryGet(i);
                if (e.kind == SchemaChangeKind::PropertyPermissionDowngraded && e.stableFieldId == 10 &&
                    HasFlag(e.lostFlags, PropertyFlags::Writable) && HasFlag(e.lostFlags, PropertyFlags::Save)) {
                    sawPermDown = true;
                }
            }
            NOVA_CHECK(context, sawPermDown);
        }

        // 3. Type narrowing (Int64 -> Bool) and tombstone reuse (stableFieldId=5) rejected.
        {
            ClassDB narrowAndReuse(allocator.Context());
            NOVA_CHECK(context, RegisterStatusEnum(narrowAndReuse, false));
            TypeInfo t;
            t.typeGuid = 8001;
            t.name = Name(narrowAndReuse, "PlayerProfile");
            t.schemaVersion = 2;
            t.semanticVersion = SchemaSemVer{2, 0, 0};
            t.properties = Array<PropertyInfo>(narrowAndReuse.Allocator());
            t.methods = Array<MethodInfo>(narrowAndReuse.Allocator());
            t.signals = Array<SignalInfo>(narrowAndReuse.Allocator());
            t.tombstoneFieldIds = Array<uint64_t>(narrowAndReuse.Allocator());
            (void)PushProp(t, MakeEvolProperty(narrowAndReuse, 10, "hp", VariantType::Bool,
                                               PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save,
                                               Variant::FromBool(true))); // narrowed Int64 -> Bool
            PropertyInfo st = MakeEvolProperty(narrowAndReuse, 20, "status", VariantType::Int64,
                                               PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save,
                                               Variant::FromInt64(1));
            st.exactTypeGuid = 801;
            (void)PushProp(t, st);
            (void)PushProp(t, MakeEvolProperty(narrowAndReuse, 30, "legacy_flag", VariantType::Bool,
                                               PropertyFlags::Readable | PropertyFlags::Save, Variant::FromBool(false)));
            // Reuses baseline tombstone ID 5!
            (void)PushProp(t, MakeEvolProperty(narrowAndReuse, 5, "reused_id", VariantType::Int64, PropertyFlags::Save,
                                               Variant::FromInt64(0)));
            NOVA_CHECK(context, narrowAndReuse.RegisterType(t).IsOk());

            const Result<SchemaDiffReport> diffStrict =
                    CompareSchemas(v1, narrowAndReuse, CompatibilityPolicy::StrictBackward, allocator.Context());
            const Result<SchemaDiffReport> diffMajor =
                    CompareSchemas(v1, narrowAndReuse, CompatibilityPolicy::AllowMajorBreaking, allocator.Context());
            NOVA_CHECK(context, diffStrict.IsOk() && !diffStrict.Value().isCompatible);
            NOVA_CHECK(context, diffMajor.IsOk() && !diffMajor.Value().isCompatible); // tombstone reuse ALWAYS breaking!

            bool sawNarrow = false;
            bool sawTombReuse = false;
            for (size_t i = 0; diffStrict.IsOk() && i < diffStrict.Value().entries.Size(); ++i) {
                const SchemaDiffEntry& e = *diffStrict.Value().entries.TryGet(i);
                if (e.kind == SchemaChangeKind::PropertyTypeNarrowed && e.stableFieldId == 10) {
                    sawNarrow = true;
                }
                if (e.kind == SchemaChangeKind::TombstoneReused && e.stableFieldId == 5) {
                    sawTombReuse = true;
                }
            }
            NOVA_CHECK(context, sawNarrow && sawTombReuse);
        }

        // 4. Controlled major-version evolution (AllowMajorBreaking + major 1 -> 2):
        //    retire field 30 WITH tombstone + transform field 10 (Int64 cents -> Float64 dollars).
        {
            ClassDB v2Major(allocator.Context());
            NOVA_CHECK(context, RegisterStatusEnum(v2Major, true));
            TypeInfo t;
            t.typeGuid = 8001;
            t.name = Name(v2Major, "PlayerProfile");
            t.schemaVersion = 2;
            t.semanticVersion = SchemaSemVer{2, 0, 0};
            t.compatibilityPolicy = CompatibilityPolicy::AllowMajorBreaking;
            t.properties = Array<PropertyInfo>(v2Major.Allocator());
            t.methods = Array<MethodInfo>(v2Major.Allocator());
            t.signals = Array<SignalInfo>(v2Major.Allocator());
            t.tombstoneFieldIds = Array<uint64_t>(v2Major.Allocator());
            (void)PushProp(t, MakeEvolProperty(v2Major, 10, "hp_float", VariantType::Float64,
                                               PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save,
                                               Variant::FromFloat64(1.0)));
            PropertyInfo st = MakeEvolProperty(v2Major, 20, "status", VariantType::Int64,
                                               PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save,
                                               Variant::FromInt64(1));
            st.exactTypeGuid = 801;
            (void)PushProp(t, st);
            (void)PushTombstone(t, 5);
            (void)PushTombstone(t, 30); // properly tombstoned!
            NOVA_CHECK(context, v2Major.RegisterType(t).IsOk());

            // Rejected under StrictBackward, allowed with migration under AllowMajorBreaking.
            NOVA_CHECK(context,
                       BuildMigrationDescriptor(v1, v2Major, 8001, CompatibilityPolicy::StrictBackward,
                                                allocator.Context())
                               .IsErr());
            Result<MigrationDescriptor> desc = BuildMigrationDescriptor(
                    v1, v2Major, 8001, CompatibilityPolicy::AllowMajorBreaking, allocator.Context());
            NOVA_CHECK(context, desc.IsOk());
            if (desc.IsOk()) {
                NOVA_CHECK(context, AttachFieldTransform(desc.Value(), 10, CentsToDollarsTransform, nullptr).IsOk());

                PropertyBag bag(allocator.Context());
                bag.typeGuid = 8001;
                bag.schemaVersion = 1;
                bag.semanticVersion = SchemaSemVer{1, 0, 0};
                NOVA_CHECK(context, bag.SetById(10, StringView("hp"), Variant::FromInt64(250)).IsOk());
                NOVA_CHECK(context, bag.SetById(20, StringView("status"), Variant::FromInt64(1)).IsOk());
                NOVA_CHECK(context, bag.SetById(30, StringView("legacy_flag"), Variant::FromBool(true)).IsOk());

                MigrationReport report{};
                NOVA_CHECK(context, MigrateRecord(v2Major, desc.Value(), bag, report).IsOk());
                NOVA_CHECK(context, !report.rolledBack && report.fieldsTransformed == 1 && report.fieldsPreserved == 1 &&
                                            report.fieldsDropped == 1);
                NOVA_CHECK(context, bag.FindById(30) == nullptr);
                const PropertyBagEntry* converted = bag.FindById(10);
                double dollars = 0.0;
                NOVA_CHECK(context, converted != nullptr && converted->value.TryGetFloat64(dollars) && dollars == 2.5);
            }
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C19Evol04TransactionalRollbackOnInvalidValues(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB v1(allocator.Context());
        ClassDB v2(allocator.Context());
        NOVA_CHECK(context, BuildPlayerV1(v1) && v1.Freeze().IsOk());
        NOVA_CHECK(context, BuildPlayerV2Additive(v2, false, true) && v2.Freeze().IsOk());

        auto verifyRollback = [&](PropertyBag& bag, ErrorCode expectedCode, uint64_t expectedFieldId) {
            const Result<PropertyBag> before = bag.TryClone(allocator.Context());
            NOVA_CHECK(context, before.IsOk());
            MigrationReport report{};
            const Result<void> res = MigrateRecord(v1, v2, bag, report, CompatibilityPolicy::StrictAliasRequired);
            NOVA_CHECK(context, res.IsErr() && res.Code() == expectedCode && report.rolledBack);
            if (expectedFieldId != 0) {
                NOVA_CHECK(context, report.failedFieldId == expectedFieldId);
            }
            NOVA_CHECK(context, before.IsOk() && bag.Equals(before.Value()));
        };

        // 4a. Type mismatch (Bool value for Int64 hp field).
        {
            PropertyBag bag(allocator.Context());
            bag.typeGuid = 8001;
            bag.schemaVersion = 1;
            bag.semanticVersion = SchemaSemVer{1, 0, 0};
            NOVA_CHECK(context, bag.SetById(10, StringView("hp"), Variant::FromBool(true)).IsOk());
            NOVA_CHECK(context, bag.SetById(20, StringView("status"), Variant::FromInt64(1)).IsOk());
            verifyRollback(bag, ErrorCode::IncompatibleContent, 10);
        }

        // 4b. Value outside PropertyHint bounds (hp maxValue = 1000, supplied 5000).
        {
            PropertyBag bag(allocator.Context());
            bag.typeGuid = 8001;
            bag.schemaVersion = 1;
            bag.semanticVersion = SchemaSemVer{1, 0, 0};
            NOVA_CHECK(context, bag.SetById(10, StringView("hp"), Variant::FromInt64(5000)).IsOk());
            NOVA_CHECK(context, bag.SetById(20, StringView("status"), Variant::FromInt64(1)).IsOk());
            verifyRollback(bag, ErrorCode::InvalidArgument, 10);
        }

        // 4c. Invalid enum member for status (99 not in UnitStatus).
        {
            PropertyBag bag(allocator.Context());
            bag.typeGuid = 8001;
            bag.schemaVersion = 1;
            bag.semanticVersion = SchemaSemVer{1, 0, 0};
            NOVA_CHECK(context, bag.SetById(10, StringView("hp"), Variant::FromInt64(50)).IsOk());
            NOVA_CHECK(context, bag.SetById(20, StringView("status"), Variant::FromInt64(99)).IsOk());
            verifyRollback(bag, ErrorCode::InvalidArgument, 20);
        }

        // 4d. Non-finite Vec2 component (NaN).
        {
            PropertyBag bag(allocator.Context());
            bag.typeGuid = 8001;
            bag.schemaVersion = 1;
            bag.semanticVersion = SchemaSemVer{1, 0, 0};
            NOVA_CHECK(context, bag.SetById(10, StringView("hp"), Variant::FromInt64(50)).IsOk());
            NOVA_CHECK(context, bag.SetById(50, StringView("spawn_pos"),
                                            Variant::FromVec2(Vec2(std::numeric_limits<float>::quiet_NaN(), 1.0f)))
                                        .IsOk());
            verifyRollback(bag, ErrorCode::InvalidArgument, 50);
        }

        // 4e. Unknown field in bag rejected and rolled back.
        {
            PropertyBag bag(allocator.Context());
            bag.typeGuid = 8001;
            bag.schemaVersion = 1;
            bag.semanticVersion = SchemaSemVer{1, 0, 0};
            NOVA_CHECK(context, bag.SetById(10, StringView("hp"), Variant::FromInt64(50)).IsOk());
            NOVA_CHECK(context, bag.SetById(999, StringView("mystery"), Variant::FromInt64(7)).IsOk());
            verifyRollback(bag, ErrorCode::NotFound, 999);
        }

        // 4f. Custom transform fails mid-record (after field 10 already staged): full rollback.
        {
            Result<MigrationDescriptor> desc =
                    BuildMigrationDescriptor(v1, v2, 8001, CompatibilityPolicy::StrictAliasRequired, allocator.Context());
            NOVA_CHECK(context, desc.IsOk());
            if (desc.IsOk()) {
                NOVA_CHECK(context, AttachFieldTransform(desc.Value(), 20, FailingTransform, nullptr).IsOk());
                PropertyBag bag(allocator.Context());
                bag.typeGuid = 8001;
                bag.schemaVersion = 1;
                bag.semanticVersion = SchemaSemVer{1, 0, 0};
                NOVA_CHECK(context, bag.SetById(10, StringView("hp"), Variant::FromInt64(50)).IsOk());
                NOVA_CHECK(context, bag.SetById(20, StringView("status"), Variant::FromInt64(1)).IsOk());
                const Result<PropertyBag> before = bag.TryClone(allocator.Context());
                NOVA_CHECK(context, before.IsOk());

                MigrationReport report{};
                const Result<void> res = MigrateRecord(v2, desc.Value(), bag, report);
                NOVA_CHECK(context, res.IsErr() && res.Code() == ErrorCode::InvalidArgument && report.rolledBack &&
                                            report.failedFieldId == 20);
                NOVA_CHECK(context, before.IsOk() && bag.Equals(before.Value()));
            }
        }

        // 4g. Allocator OOM failure mid-migration rolls back cleanly with zero leaks.
        {
            Result<MigrationDescriptor> desc =
                    BuildMigrationDescriptor(v1, v2, 8001, CompatibilityPolicy::StrictAliasRequired, allocator.Context());
            NOVA_CHECK(context, desc.IsOk());
            if (desc.IsOk()) {
                PropertyBag bag(allocator.Context());
                bag.typeGuid = 8001;
                bag.schemaVersion = 1;
                bag.semanticVersion = SchemaSemVer{1, 0, 0};
                NOVA_CHECK(context, bag.SetById(10, StringView("hp"), Variant::FromInt64(77)).IsOk());
                NOVA_CHECK(context, bag.SetById(20, StringView("status"), Variant::FromInt64(1)).IsOk());
                const Result<PropertyBag> before = bag.TryClone(allocator.Context());
                NOVA_CHECK(context, before.IsOk());

                allocator.FailAll();
                MigrationReport report{};
                const Result<void> res = MigrateRecord(v2, desc.Value(), bag, report);
                allocator.AllowAll();
                NOVA_CHECK(context, res.IsErr() && res.Code() == ErrorCode::OutOfMemory && report.rolledBack);
                NOVA_CHECK(context, before.IsOk() && bag.Equals(before.Value()));
            }
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C19Evol05JsonSchemaExportRoundTrip(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB source(allocator.Context());
        NOVA_CHECK(context, BuildPlayerV2Additive(source, false, true));

        // Add a second type exercising diverse Variant defaults, escaped deprecation message, and unsorted aliases.
        TypeInfo config;
        config.typeGuid = 8002;
        config.name = Name(source, "PluginConfig");
        config.schemaVersion = 3;
        config.semanticVersion = SchemaSemVer{2, 3, 1};
        config.compatibilityPolicy = CompatibilityPolicy::AllowMajorBreaking;
        config.size = 128;
        config.alignment = 16;
        config.isTriviallyRelocatable = false;
        config.properties = Array<PropertyInfo>(source.Allocator());
        config.methods = Array<MethodInfo>(source.Allocator());
        config.signals = Array<SignalInfo>(source.Allocator());
        config.tombstoneFieldIds = Array<uint64_t>(source.Allocator());

        PropertyInfo tint = MakeEvolProperty(source, 1, "tint", VariantType::Color,
                                             PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Export,
                                             Variant::FromColor(Color{0.25f, 0.5f, 0.75f, 1.0f}));
        tint.evolution.introducedInVersion = 1;
        tint.evolution.isDeprecated = true;
        tint.evolution.deprecatedInVersion = 2;
        tint.evolution.deprecationMessage = Name(source, "use \"albedo\"\ninstead");
        (void)tint.evolution.TryAddAlias(Name(source, "zeta_color"));
        (void)tint.evolution.TryAddAlias(Name(source, "alpha_color"));
        (void)PushProp(config, tint);

        PropertyInfo asset = MakeEvolProperty(source, 2, "icon", VariantType::AssetHandle,
                                              PropertyFlags::Readable | PropertyFlags::Save,
                                              Variant::FromAssetHandle(AssetHandle{UINT64_C(9876543210)}));
        asset.evolution.introducedInVersion = 2;
        (void)PushProp(config, asset);

        PropertyInfo tag = MakeEvolProperty(source, 3, "tag", VariantType::StringName,
                                            PropertyFlags::Readable | PropertyFlags::Export,
                                            Variant::FromStringName(Name(source, "PluginConfig")));
        tag.evolution.introducedInVersion = 3;
        (void)PushProp(config, tag);

        (void)PushTombstone(config, 99);
        NOVA_CHECK(context, source.RegisterType(config).IsOk());
        NOVA_CHECK(context, source.Freeze().IsOk());

        // Export JSON and verify evolution metadata & canonical sorted alias order.
        const Result<String> json1 = source.ExportApiSchemaJson();
        const Result<uint64_t> hash1 = source.ComputeSchemaHash();
        NOVA_CHECK(context, json1.IsOk() && hash1.IsOk());
        if (json1.IsErr() || hash1.IsErr()) {
            return;
        }
        const StringView text1 = json1.Value().View();
        NOVA_CHECK(context, HasSubstr(text1, "\"semanticVersion\":"));
        NOVA_CHECK(context, HasSubstr(text1, "\"major\": 2"));
        NOVA_CHECK(context, HasSubstr(text1, "\"minor\": 3"));
        NOVA_CHECK(context, HasSubstr(text1, "\"patch\": 1"));
        NOVA_CHECK(context, HasSubstr(text1, "\"compatibilityPolicy\": \"AllowMajorBreaking\""));
        NOVA_CHECK(context, HasSubstr(text1, "\"deprecated\": true"));
        NOVA_CHECK(context, HasSubstr(text1, "\"introducedInVersion\": 1"));
        NOVA_CHECK(context, HasSubstr(text1, "\"deprecatedInVersion\": 2"));
        NOVA_CHECK(context, HasSubstr(text1, "\"aliases\": [\"alpha_color\", \"zeta_color\"]"));

        // Import into fresh ClassDB and verify byte-identical JSON, identical hash, and zero schema diff.
        ClassDB restored(allocator.Context());
        const Result<void> importRes = restored.ImportApiSchemaJson(text1);
        NOVA_CHECK(context, importRes.IsOk());
        if (importRes.IsErr()) {
            return;
        }
        NOVA_CHECK(context, restored.Freeze().IsOk());

        const Result<String> json2 = restored.ExportApiSchemaJson();
        const Result<uint64_t> hash2 = restored.ComputeSchemaHash();
        NOVA_CHECK(context, json2.IsOk() && hash2.IsOk());
        if (json2.IsOk() && hash2.IsOk()) {
            NOVA_CHECK(context, json2.Value().View() == text1);
            NOVA_CHECK(context, hash2.Value() == hash1.Value());
        }

        const Result<SchemaDiffReport> roundTripDiff =
                CompareSchemas(source, restored, CompatibilityPolicy::StrictAliasRequired, allocator.Context());
        NOVA_CHECK(context, roundTripDiff.IsOk() && roundTripDiff.Value().isCompatible &&
                                    roundTripDiff.Value().entries.IsEmpty());

        // Verify imported aliases and evolution fields work at runtime.
        const TypeInfo* restoredCfg = restored.FindByGuid(8002);
        NOVA_CHECK(context, restoredCfg != nullptr);
        if (restoredCfg != nullptr) {
            NOVA_CHECK(context, restoredCfg->semanticVersion == SchemaSemVer{2, 3, 1});
            NOVA_CHECK(context, restoredCfg->compatibilityPolicy == CompatibilityPolicy::AllowMajorBreaking);
            bool viaAlias = false;
            const PropertyInfo* found = restored.FindPropertyByNameOrAlias(restoredCfg->typeId, StringView("zeta_color"), &viaAlias);
            NOVA_CHECK(context, found != nullptr && found->stableFieldId == 1 && viaAlias &&
                                        found->evolution.isDeprecated && found->evolution.deprecatedInVersion == 2 &&
                                        found->evolution.deprecationMessage.View() == StringView("use \"albedo\"\ninstead"));
        }

        // Cross-version migration using a JSON-round-tripped v1 baseline!
        {
            ClassDB v1Orig(allocator.Context());
            NOVA_CHECK(context, BuildPlayerV1(v1Orig));
            const Result<String> v1Json = v1Orig.ExportApiSchemaJson();
            NOVA_CHECK(context, v1Json.IsOk());
            ClassDB v1Restored(allocator.Context());
            NOVA_CHECK(context, v1Json.IsOk() && v1Restored.ImportApiSchemaJson(v1Json.Value().View()).IsOk());

            PropertyBag bag(allocator.Context());
            bag.typeGuid = 8001;
            bag.schemaVersion = 1;
            bag.semanticVersion = SchemaSemVer{1, 0, 0};
            NOVA_CHECK(context, bag.SetByName(StringView("hp"), Variant::FromInt64(64)).IsOk());
            NOVA_CHECK(context, bag.SetByName(StringView("status"), Variant::FromInt64(1)).IsOk());

            MigrationReport report{};
            NOVA_CHECK(context, MigrateRecord(v1Restored, restored, bag, report,
                                              CompatibilityPolicy::StrictAliasRequired)
                                        .IsOk());
            NOVA_CHECK(context, !report.rolledBack && bag.schemaVersion == 2 && bag.Count() == 5);
        }

        // Negative JSON import checks: malformed JSON, bad ABI major, frozen target.
        {
            ClassDB scratch(allocator.Context());
            NOVA_CHECK(context, scratch.ImportApiSchemaJson(StringView("{invalid")).IsErr() && scratch.TypeCount() == 0);
            NOVA_CHECK(context, scratch.ImportApiSchemaJson(StringView(
                                        "{\"schemaVersion\": 1, \"abi\": {\"major\": 99, \"minor\": 0}, "
                                        "\"enums\": [], \"types\": []}"))
                                        .Code() == ErrorCode::VersionMismatch);
            NOVA_CHECK(context, restored.ImportApiSchemaJson(text1).Code() == ErrorCode::InvalidState);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C19Evol06DuplicateAliasCyclesAndSelfAlias(TestContext& context) {
    TestAllocator allocator;
    {
        // 1. Direct ValidateTypeAliasesAndNames checks: self-alias, duplicate alias, intra-type alias cycle.
        {
            ClassDB db(allocator.Context());
            TypeInfo t{};
            t.typeGuid = 9101;
            t.name = Name(db, "AliasGuardType");
            t.schemaVersion = 1;
            t.properties = Array<PropertyInfo>(db.Allocator());
            t.methods = Array<MethodInfo>(db.Allocator());
            t.signals = Array<SignalInfo>(db.Allocator());

            // 1a. Self-alias (hp aliases "hp") -> InvalidArgument
            PropertyInfo selfProp = MakeEvolProperty(db, 1, "hp", VariantType::Int64, PropertyFlags::Save,
                                                     Variant::FromInt64(10));
            (void)selfProp.evolution.TryAddAlias(Name(db, "hp"));
            (void)PushProp(t, selfProp);
            const Result<void> selfRes = ValidateTypeAliasesAndNames(t);
            NOVA_CHECK(context, selfRes.IsErr() && selfRes.Code() == ErrorCode::InvalidArgument);
            const Result<TypeID> regSelf = db.RegisterType(t);
            NOVA_CHECK(context, regSelf.IsErr() && regSelf.Code() == ErrorCode::InvalidArgument && db.TypeCount() == 0);

            // 1b. Duplicate alias within same property (bypassing TryAddAlias) -> AlreadyExists
            t.properties.Clear();
            PropertyInfo dupAlias = MakeEvolProperty(db, 1, "hp", VariantType::Int64, PropertyFlags::Save,
                                                     Variant::FromInt64(10));
            dupAlias.evolution.aliases[0] = Name(db, "old_hp");
            dupAlias.evolution.aliases[1] = Name(db, "old_hp");
            dupAlias.evolution.aliasCount = 2;
            (void)PushProp(t, dupAlias);
            const Result<void> dupRes = ValidateTypeAliasesAndNames(t);
            NOVA_CHECK(context, dupRes.IsErr() && dupRes.Code() == ErrorCode::AlreadyExists);

            // 1c. Intra-type 2-cycle: prop1("alpha", alias="beta") <-> prop2("beta", alias="alpha") -> CyclicDependency
            t.properties.Clear();
            PropertyInfo p1 = MakeEvolProperty(db, 1, "alpha", VariantType::Int64, PropertyFlags::Save,
                                               Variant::FromInt64(1));
            PropertyInfo p2 = MakeEvolProperty(db, 2, "beta", VariantType::Int64, PropertyFlags::Save,
                                               Variant::FromInt64(2));
            (void)p1.evolution.TryAddAlias(Name(db, "beta"));
            (void)p2.evolution.TryAddAlias(Name(db, "alpha"));
            (void)PushProp(t, p1);
            (void)PushProp(t, p2);
            const Result<void> cycRes = ValidateTypeAliasesAndNames(t);
            NOVA_CHECK(context, cycRes.IsErr() && cycRes.Code() == ErrorCode::CyclicDependency);

            // 1d. Duplicate alias shared across two distinct properties -> AlreadyExists
            t.properties.Clear();
            PropertyInfo q1 = MakeEvolProperty(db, 1, "alpha", VariantType::Int64, PropertyFlags::Save,
                                               Variant::FromInt64(1));
            PropertyInfo q2 = MakeEvolProperty(db, 2, "beta", VariantType::Int64, PropertyFlags::Save,
                                               Variant::FromInt64(2));
            (void)q1.evolution.TryAddAlias(Name(db, "legacy_shared"));
            (void)q2.evolution.TryAddAlias(Name(db, "legacy_shared"));
            (void)PushProp(t, q1);
            (void)PushProp(t, q2);
            const Result<void> sharedRes = ValidateTypeAliasesAndNames(t);
            NOVA_CHECK(context, sharedRes.IsErr() && sharedRes.Code() == ErrorCode::AlreadyExists);
        }

        // 2. Cross-version 2-cycle (id=10 "a"->"b", id=20 "b"->"a") rejected under ALL policies including AllowMajorBreaking.
        {
            ClassDB baseDb(allocator.Context());
            ClassDB swapDb(allocator.Context());
            auto buildPair = [](ClassDB& db, uint32_t ver, uint32_t maj, const char* n10, const char* n20) -> bool {
                TypeInfo t{};
                t.typeGuid = 9102;
                t.name = Name(db, "SwapType");
                t.schemaVersion = ver;
                t.semanticVersion = SchemaSemVer{maj, 0, 0};
                t.properties = Array<PropertyInfo>(db.Allocator());
                t.methods = Array<MethodInfo>(db.Allocator());
                t.signals = Array<SignalInfo>(db.Allocator());
                (void)PushProp(t, MakeEvolProperty(db, 10, n10, VariantType::Int64, PropertyFlags::Save,
                                                   Variant::FromInt64(1)));
                (void)PushProp(t, MakeEvolProperty(db, 20, n20, VariantType::Int64, PropertyFlags::Save,
                                                   Variant::FromInt64(2)));
                return db.RegisterType(t).IsOk();
            };
            NOVA_CHECK(context, buildPair(baseDb, 1, 1, "a", "b") && baseDb.Freeze().IsOk());
            NOVA_CHECK(context, buildPair(swapDb, 2, 2, "b", "a") && swapDb.Freeze().IsOk());

            const Result<SchemaDiffReport> diffStrict =
                    CompareSchemas(baseDb, swapDb, CompatibilityPolicy::StrictBackward, allocator.Context());
            const Result<SchemaDiffReport> diffMajor =
                    CompareSchemas(baseDb, swapDb, CompatibilityPolicy::AllowMajorBreaking, allocator.Context());
            NOVA_CHECK(context, diffStrict.IsOk() && !diffStrict.Value().isCompatible);
            NOVA_CHECK(context, diffMajor.IsOk() && !diffMajor.Value().isCompatible);
            bool sawCycle = false;
            for (size_t i = 0; diffMajor.IsOk() && i < diffMajor.Value().entries.Size(); ++i) {
                const SchemaDiffEntry& e = *diffMajor.Value().entries.TryGet(i);
                if (e.kind == SchemaChangeKind::PropertyAliasCycle && e.errorCode == ErrorCode::CyclicDependency) {
                    sawCycle = true;
                }
            }
            NOVA_CHECK(context, sawCycle);

            const Result<MigrationDescriptor> desc = BuildMigrationDescriptor(
                    baseDb, swapDb, 9102, CompatibilityPolicy::AllowMajorBreaking, allocator.Context());
            NOVA_CHECK(context, desc.IsErr() && desc.Code() == ErrorCode::CyclicDependency);
        }

        // 3. Cross-version 3-cycle (a -> b -> c -> a) and alias hijack across fields -> CyclicDependency.
        {
            ClassDB baseDb(allocator.Context());
            ClassDB rotDb(allocator.Context());
            auto buildTri = [](ClassDB& db, uint32_t ver, const char* n1, const char* n2, const char* n3) -> bool {
                TypeInfo t{};
                t.typeGuid = 9103;
                t.name = Name(db, "Cycle3Type");
                t.schemaVersion = ver;
                t.semanticVersion = SchemaSemVer{ver, 0, 0};
                t.properties = Array<PropertyInfo>(db.Allocator());
                t.methods = Array<MethodInfo>(db.Allocator());
                t.signals = Array<SignalInfo>(db.Allocator());
                (void)PushProp(t, MakeEvolProperty(db, 1, n1, VariantType::Int64, PropertyFlags::Save,
                                                   Variant::FromInt64(1)));
                (void)PushProp(t, MakeEvolProperty(db, 2, n2, VariantType::Int64, PropertyFlags::Save,
                                                   Variant::FromInt64(2)));
                (void)PushProp(t, MakeEvolProperty(db, 3, n3, VariantType::Int64, PropertyFlags::Save,
                                                   Variant::FromInt64(3)));
                return db.RegisterType(t).IsOk();
            };
            NOVA_CHECK(context, buildTri(baseDb, 1, "a", "b", "c"));
            NOVA_CHECK(context, buildTri(rotDb, 2, "b", "c", "a"));
            const Result<MigrationDescriptor> desc = BuildMigrationDescriptor(
                    baseDb, rotDb, 9103, CompatibilityPolicy::AllowMajorBreaking, allocator.Context());
            NOVA_CHECK(context, desc.IsErr() && desc.Code() == ErrorCode::CyclicDependency);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C19Evol07EmptyAndOversizedFieldNames(TestContext& context) {
    TestAllocator allocator;
    {
        // Build boundary strings: exact limit (128), oversized (129), embedded NUL, control char.
        char exactName[kMaxSchemaFieldNameLength + 1];
        memset(exactName, 'a', kMaxSchemaFieldNameLength);
        exactName[kMaxSchemaFieldNameLength] = '\0';

        char oversizedName[kMaxSchemaFieldNameLength + 2];
        memset(oversizedName, 'b', kMaxSchemaFieldNameLength + 1);
        oversizedName[kMaxSchemaFieldNameLength + 1] = '\0';

        const char nulName[] = {'f', 'o', '\0', 'o'};
        const char ctrlName[] = "bad\nname";

        NOVA_CHECK(context, ValidateSchemaEvolutionName(StringView()).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, ValidateSchemaEvolutionName(StringView(exactName, kMaxSchemaFieldNameLength)).IsOk());
        NOVA_CHECK(context,
                   ValidateSchemaEvolutionName(StringView(oversizedName, kMaxSchemaFieldNameLength + 1)).Code() ==
                           ErrorCode::OutOfCapacity);
        NOVA_CHECK(context, ValidateSchemaEvolutionName(StringView(nulName, sizeof(nulName))).Code() ==
                                    ErrorCode::InvalidEncoding);
        NOVA_CHECK(context, ValidateSchemaEvolutionName(StringView(ctrlName)).Code() == ErrorCode::InvalidEncoding);

        // PropertyBag SetByName / SetById guards (must not mutate bag on error).
        PropertyBag bag(allocator.Context());
        bag.typeGuid = 8001;
        NOVA_CHECK(context, bag.SetByName(StringView(), Variant::FromInt64(1)).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, bag.SetByName(StringView(oversizedName, kMaxSchemaFieldNameLength + 1), Variant::FromInt64(1))
                                    .Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(context, bag.SetByName(StringView(ctrlName), Variant::FromInt64(1)).Code() ==
                                    ErrorCode::InvalidEncoding);
        NOVA_CHECK(context, bag.SetById(10, StringView(oversizedName, kMaxSchemaFieldNameLength + 1),
                                        Variant::FromInt64(1))
                                    .Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(context, bag.SetById(10, StringView(nulName, sizeof(nulName)), Variant::FromInt64(1)).Code() ==
                                    ErrorCode::InvalidEncoding);
        NOVA_CHECK(context, bag.Count() == 0);
        NOVA_CHECK(context, bag.SetByName(StringView(exactName, kMaxSchemaFieldNameLength), Variant::FromInt64(7)).IsOk());
        NOVA_CHECK(context, bag.Count() == 1);

        // CompareSchemas & BuildMigrationDescriptor fail-closed on oversized property name in candidate ClassDB.
        ClassDB baseDb(allocator.Context());
        ClassDB overDb(allocator.Context());
        {
            TypeInfo t1{};
            t1.typeGuid = 9201;
            t1.name = Name(baseDb, "NameBoundType");
            t1.schemaVersion = 1;
            t1.properties = Array<PropertyInfo>(baseDb.Allocator());
            t1.methods = Array<MethodInfo>(baseDb.Allocator());
            t1.signals = Array<SignalInfo>(baseDb.Allocator());
            (void)PushProp(t1, MakeEvolProperty(baseDb, 1, "ok_name", VariantType::Int64, PropertyFlags::Save,
                                                Variant::FromInt64(0)));
            NOVA_CHECK(context, baseDb.RegisterType(t1).IsOk());

            TypeInfo t2{};
            t2.typeGuid = 9201;
            t2.name = Name(overDb, "NameBoundType");
            t2.schemaVersion = 2;
            t2.properties = Array<PropertyInfo>(overDb.Allocator());
            t2.methods = Array<MethodInfo>(overDb.Allocator());
            t2.signals = Array<SignalInfo>(overDb.Allocator());
            (void)PushProp(t2, MakeEvolProperty(overDb, 1, "ok_name", VariantType::Int64, PropertyFlags::Save,
                                                Variant::FromInt64(0)));
            PropertyInfo bigProp = MakeEvolProperty(overDb, 2, oversizedName, VariantType::Int64, PropertyFlags::Save,
                                                    Variant::FromInt64(0));
            (void)PushProp(t2, bigProp);
            NOVA_CHECK(context, overDb.RegisterType(t2).IsOk());
        }
        const Result<SchemaDiffReport> overDiff =
                CompareSchemas(baseDb, overDb, CompatibilityPolicy::StrictBackward, allocator.Context());
        NOVA_CHECK(context, overDiff.IsOk() && !overDiff.Value().isCompatible);
        const Result<MigrationDescriptor> overDesc = BuildMigrationDescriptor(
                baseDb, overDb, 9201, CompatibilityPolicy::StrictBackward, allocator.Context());
        NOVA_CHECK(context, overDesc.IsErr() && overDesc.Code() == ErrorCode::OutOfCapacity);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C19Evol08VersionDowngradeAndScalarNarrowing(TestContext& context) {
    TestAllocator allocator;
    {
        // 1. Direct scalar narrowing table verification: u64->u32, i64->i32, f64->f32, u64->i64, i32->u32, f64->i64.
        NOVA_CHECK(context, IsNarrowingExactTypeChange(kExactTypeGuidUInt64, kExactTypeGuidUInt32));
        NOVA_CHECK(context, IsNarrowingExactTypeChange(kExactTypeGuidInt64, kExactTypeGuidInt32));
        NOVA_CHECK(context, IsNarrowingExactTypeChange(kExactTypeGuidFloat64, kExactTypeGuidFloat32));
        NOVA_CHECK(context, IsNarrowingExactTypeChange(kExactTypeGuidUInt64, kExactTypeGuidInt64));
        NOVA_CHECK(context, IsNarrowingExactTypeChange(kExactTypeGuidInt32, kExactTypeGuidUInt32));
        NOVA_CHECK(context, IsNarrowingExactTypeChange(kExactTypeGuidFloat64, kExactTypeGuidInt64));
        NOVA_CHECK(context, !IsNarrowingExactTypeChange(kExactTypeGuidUInt32, kExactTypeGuidUInt64));
        NOVA_CHECK(context, !IsNarrowingExactTypeChange(kExactTypeGuidFloat32, kExactTypeGuidFloat64));
        NOVA_CHECK(context, !IsNarrowingExactTypeChange(kExactTypeGuidInt32, kExactTypeGuidInt64));
        NOVA_CHECK(context, IsNarrowingPropertyTypeChange(VariantType::Int64, kInvalidTypeGuid, VariantType::Int64,
                                                          kExactTypeGuidUInt32));
        NOVA_CHECK(context, IsNarrowingPropertyTypeChange(VariantType::Float64, kInvalidTypeGuid, VariantType::Float64,
                                                          kExactTypeGuidFloat32));

        // 2. CompareSchemas detects u64->u32 and f64->f32 as PropertyTypeNarrowed (Breaking / IncompatibleContent).
        {
            ClassDB v1(allocator.Context());
            ClassDB v2Narrow(allocator.Context());
            auto buildNumeric = [](ClassDB& db, uint32_t ver, TypeGUID comboExact, TypeGUID dtExact) -> bool {
                TypeInfo t{};
                t.typeGuid = 9301;
                t.name = Name(db, "NumericContract");
                t.schemaVersion = ver;
                t.semanticVersion = SchemaSemVer{1, ver, 0};
                t.properties = Array<PropertyInfo>(db.Allocator());
                t.methods = Array<MethodInfo>(db.Allocator());
                t.signals = Array<SignalInfo>(db.Allocator());
                PropertyInfo combo = MakeEvolProperty(db, 10, "combo_id", VariantType::Int64,
                                                      PropertyFlags::Readable | PropertyFlags::Save,
                                                      Variant::FromInt64(1));
                combo.exactTypeGuid = comboExact;
                PropertyInfo dt = MakeEvolProperty(db, 20, "fixed_dt", VariantType::Float64,
                                                   PropertyFlags::Readable | PropertyFlags::Save,
                                                   Variant::FromFloat64(0.016666666666666666));
                dt.exactTypeGuid = dtExact;
                (void)PushProp(t, combo);
                (void)PushProp(t, dt);
                return db.RegisterType(t).IsOk();
            };
            NOVA_CHECK(context, buildNumeric(v1, 1, kExactTypeGuidUInt64, kExactTypeGuidFloat64));
            NOVA_CHECK(context, buildNumeric(v2Narrow, 2, kExactTypeGuidUInt32, kExactTypeGuidFloat32));

            const Result<SchemaDiffReport> diff =
                    CompareSchemas(v1, v2Narrow, CompatibilityPolicy::StrictBackward, allocator.Context());
            NOVA_CHECK(context, diff.IsOk() && !diff.Value().isCompatible && diff.Value().breakingCount == 2);
            bool sawU64ToU32 = false;
            bool sawF64ToF32 = false;
            for (size_t i = 0; diff.IsOk() && i < diff.Value().entries.Size(); ++i) {
                const SchemaDiffEntry& e = *diff.Value().entries.TryGet(i);
                if (e.kind == SchemaChangeKind::PropertyTypeNarrowed && e.stableFieldId == 10 &&
                    e.errorCode == ErrorCode::IncompatibleContent) {
                    sawU64ToU32 = true;
                }
                if (e.kind == SchemaChangeKind::PropertyTypeNarrowed && e.stableFieldId == 20 &&
                    e.errorCode == ErrorCode::IncompatibleContent) {
                    sawF64ToF32 = true;
                }
            }
            NOVA_CHECK(context, sawU64ToU32 && sawF64ToF32);
            const Result<MigrationDescriptor> desc = BuildMigrationDescriptor(
                    v1, v2Narrow, 9301, CompatibilityPolicy::StrictBackward, allocator.Context());
            NOVA_CHECK(context, desc.IsErr() && desc.Code() == ErrorCode::IncompatibleContent);
        }

        // 3. Schema version downgrade (schemaVersion 2->1 and semanticVersion 1.1.0->1.0.0) rejected fail-closed.
        {
            ClassDB v1(allocator.Context());
            ClassDB v2(allocator.Context());
            NOVA_CHECK(context, BuildPlayerV1(v1) && v1.Freeze().IsOk());
            NOVA_CHECK(context, BuildPlayerV2Additive(v2, false, true) && v2.Freeze().IsOk());

            const Result<SchemaDiffReport> downDiff =
                    CompareSchemas(v2, v1, CompatibilityPolicy::AllowMajorBreaking, allocator.Context());
            NOVA_CHECK(context, downDiff.IsOk() && !downDiff.Value().isCompatible);
            bool sawSchemaDown = false;
            bool sawSemVerDown = false;
            for (size_t i = 0; downDiff.IsOk() && i < downDiff.Value().entries.Size(); ++i) {
                const SchemaDiffEntry& e = *downDiff.Value().entries.TryGet(i);
                if (e.kind == SchemaChangeKind::SchemaVersionDowngraded && e.errorCode == ErrorCode::VersionMismatch) {
                    sawSchemaDown = true;
                }
                if (e.kind == SchemaChangeKind::SemanticVersionDowngraded && e.errorCode == ErrorCode::VersionMismatch) {
                    sawSemVerDown = true;
                }
            }
            NOVA_CHECK(context, sawSchemaDown && sawSemVerDown);

            const Result<MigrationDescriptor> downDesc = BuildMigrationDescriptor(
                    v2, v1, 8001, CompatibilityPolicy::AllowMajorBreaking, allocator.Context());
            NOVA_CHECK(context, downDesc.IsErr() && downDesc.Code() == ErrorCode::VersionMismatch);

            // MigrateRecord rejects downgrading descriptor & version-0 record with full rollback.
            PropertyBag bag(allocator.Context());
            bag.typeGuid = 8001;
            bag.schemaVersion = 2;
            bag.semanticVersion = SchemaSemVer{1, 1, 0};
            NOVA_CHECK(context, bag.SetById(10, StringView("health_points"), Variant::FromInt64(99)).IsOk());
            const Result<PropertyBag> snap = bag.TryClone(allocator.Context());
            NOVA_CHECK(context, snap.IsOk());

            MigrationDescriptor badDesc{};
            badDesc.typeGuid = 8001;
            badDesc.fromSchemaVersion = 2;
            badDesc.toSchemaVersion = 1;
            badDesc.fromSemanticVersion = SchemaSemVer{1, 1, 0};
            badDesc.toSemanticVersion = SchemaSemVer{1, 0, 0};
            badDesc.steps = Array<MigrationStep>(allocator.Context());
            badDesc.isValid = true;
            MigrationReport rep{};
            const Result<void> migDown = MigrateRecord(v1, badDesc, bag, rep);
            NOVA_CHECK(context, migDown.IsErr() && migDown.Code() == ErrorCode::VersionMismatch && rep.rolledBack);
            NOVA_CHECK(context, snap.IsOk() && bag.Equals(snap.Value()));

            bag.schemaVersion = 0;
            Result<MigrationDescriptor> validDesc =
                    BuildMigrationDescriptor(v1, v2, 8001, CompatibilityPolicy::StrictAliasRequired, allocator.Context());
            NOVA_CHECK(context, validDesc.IsOk());
            if (validDesc.IsOk()) {
                const Result<void> migZero = MigrateRecord(v2, validDesc.Value(), bag, rep);
                NOVA_CHECK(context, migZero.IsErr() && migZero.Code() == ErrorCode::VersionMismatch && rep.rolledBack);
            }
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C19Evol09TruncatedAndCorruptJsonSchemaImport(TestContext& context) {
    TestAllocator allocator;
    {
        // Export a canonical baseline JSON to slice for deterministic truncation fuzzing.
        ClassDB source(allocator.Context());
        NOVA_CHECK(context, BuildPlayerV2Additive(source, false, true) && source.Freeze().IsOk());
        const Result<String> exported = source.ExportApiSchemaJson();
        NOVA_CHECK(context, exported.IsOk());
        if (exported.IsErr()) {
            return;
        }
        const StringView fullJson = exported.Value().View();

        // 1. Clean import succeeds via ImportSchemaForEvolution.
        {
            ClassDB clean(allocator.Context());
            NOVA_CHECK(context, ImportSchemaForEvolution(clean, fullJson).IsOk() && clean.TypeCount() == 1);
            // Frozen target rejected with InvalidState.
            NOVA_CHECK(context, clean.Freeze().IsOk());
            NOVA_CHECK(context, ImportSchemaForEvolution(clean, fullJson).Code() == ErrorCode::InvalidState);
        }

        // 2. Truncated prefixes across the entire JSON must fail closed with deterministic error & 0 leaks.
        size_t trimmedEnd = fullJson.Size();
        while (trimmedEnd > 0 &&
               (fullJson[trimmedEnd - 1] == '\n' || fullJson[trimmedEnd - 1] == '\r' ||
                fullJson[trimmedEnd - 1] == ' ' || fullJson[trimmedEnd - 1] == '\t')) {
            --trimmedEnd;
        }
        for (size_t cut = 0; cut < trimmedEnd; cut += (cut < 64 ? 7 : 37)) {
            ClassDB scratch(allocator.Context());
            const Result<void> res = ImportSchemaForEvolution(scratch, StringView(fullJson.Data(), cut));
            const ErrorCode expected = (cut == 0) ? ErrorCode::InvalidArgument : ErrorCode::InvalidEncoding;
            NOVA_CHECK(context, res.IsErr() && res.Code() == expected && scratch.TypeCount() == 0 &&
                                        scratch.EnumCount() == 0);
        }
        // Final-byte truncation (missing closing '}').
        {
            ClassDB scratch(allocator.Context());
            const Result<void> res =
                    ImportSchemaForEvolution(scratch, StringView(fullJson.Data(), trimmedEnd - 1));
            NOVA_CHECK(context, res.IsErr() && res.Code() == ErrorCode::InvalidEncoding && scratch.TypeCount() == 0);
        }

        // 3. Corrupt JSON payloads: trailing garbage, embedded NUL, bad escape, non-finite float, overflow uint64,
        //    unknown VariantType, self-alias in JSON, oversized field name (>128 chars).
        {
            ClassDB scratch(allocator.Context());
            String withTrailing(allocator.Context());
            NOVA_CHECK(context, withTrailing.TryAssign(fullJson) && withTrailing.TryAppend(StringView(" trailing")));
            NOVA_CHECK(context, ImportSchemaForEvolution(scratch, withTrailing.View()).Code() ==
                                        ErrorCode::InvalidEncoding);

            const char embeddedNul[] = "{\"schemaVersion\":1,\0\"abi\":{\"major\":1,\"minor\":0}}";
            NOVA_CHECK(context, ImportSchemaForEvolution(scratch, StringView(embeddedNul, sizeof(embeddedNul) - 1))
                                        .Code() == ErrorCode::InvalidEncoding);

            NOVA_CHECK(context, ImportSchemaForEvolution(
                                        scratch, StringView("{\"schemaVersion\":1,\"abi\":{\"major\":1,\"minor\":0},"
                                                            "\"enums\":[],\"types\":[{\"guid\":\"1\",\"name\":\"Bad\\u12\"}]}"))
                                        .Code() == ErrorCode::InvalidEncoding);

            NOVA_CHECK(context, ImportSchemaForEvolution(
                                        scratch, StringView("{\"schemaVersion\":1,\"abi\":{\"major\":1,\"minor\":0},"
                                                            "\"enums\":[],\"types\":[{\"guid\":\"99999999999999999999999999\",\"name\":\"T\"}]}"))
                                        .Code() == ErrorCode::InvalidEncoding);

            NOVA_CHECK(context,
                       ImportSchemaForEvolution(
                               scratch,
                               StringView("{\"schemaVersion\":1,\"abi\":{\"major\":1,\"minor\":0},\"enums\":[],"
                                          "\"types\":[{\"guid\":\"9401\",\"name\":\"BadType\",\"schemaVersion\":1,"
                                          "\"size\":8,\"alignment\":8,\"triviallyRelocatable\":true,"
                                          "\"properties\":[{\"stableFieldId\":\"1\",\"name\":\"x\",\"type\":\"BogusType\","
                                          "\"exactTypeGuid\":\"0\",\"flags\":[\"Save\"],"
                                          "\"defaultValue\":{\"type\":\"Int64\",\"value\":\"0\"}}],"
                                          "\"methods\":[],\"signals\":[],\"tombstoneFieldIds\":[]}]}"))
                               .Code() == ErrorCode::InvalidArgument);

            // Self-alias inside JSON fails closed with InvalidArgument.
            NOVA_CHECK(context,
                       ImportSchemaForEvolution(
                               scratch,
                               StringView("{\"schemaVersion\":1,\"abi\":{\"major\":1,\"minor\":0},\"enums\":[],"
                                          "\"types\":[{\"guid\":\"9402\",\"name\":\"SelfAliasJson\",\"schemaVersion\":1,"
                                          "\"size\":8,\"alignment\":8,\"triviallyRelocatable\":true,"
                                          "\"properties\":[{\"stableFieldId\":\"1\",\"name\":\"hp\",\"type\":\"Int64\","
                                          "\"exactTypeGuid\":\"0\",\"flags\":[\"Save\"],"
                                          "\"defaultValue\":{\"type\":\"Int64\",\"value\":\"0\"},\"aliases\":[\"hp\"]}],"
                                          "\"methods\":[],\"signals\":[],\"tombstoneFieldIds\":[]}]}"))
                               .Code() == ErrorCode::InvalidArgument);

            // Duplicate alias inside JSON fails closed with OutOfCapacity (from TryAddAlias in ClassDB import).
            NOVA_CHECK(context,
                       ImportSchemaForEvolution(
                               scratch,
                               StringView("{\"schemaVersion\":1,\"abi\":{\"major\":1,\"minor\":0},\"enums\":[],"
                                          "\"types\":[{\"guid\":\"9403\",\"name\":\"DupAliasJson\",\"schemaVersion\":1,"
                                          "\"size\":8,\"alignment\":8,\"triviallyRelocatable\":true,"
                                          "\"properties\":[{\"stableFieldId\":\"1\",\"name\":\"hp\",\"type\":\"Int64\","
                                          "\"exactTypeGuid\":\"0\",\"flags\":[\"Save\"],"
                                          "\"defaultValue\":{\"type\":\"Int64\",\"value\":\"0\"},\"aliases\":[\"old\",\"old\"]}],"
                                          "\"methods\":[],\"signals\":[],\"tombstoneFieldIds\":[]}]}"))
                               .Code() == ErrorCode::OutOfCapacity);

            // Oversized field name (129 chars) inside JSON fails closed with OutOfCapacity and leaves scratch untouched.
            String oversizedJson(allocator.Context());
            char bigName[kMaxSchemaFieldNameLength + 2];
            memset(bigName, 'z', kMaxSchemaFieldNameLength + 1);
            bigName[kMaxSchemaFieldNameLength + 1] = '\0';
            NOVA_CHECK(context,
                       oversizedJson.TryAssign(StringView(
                               "{\"schemaVersion\":1,\"abi\":{\"major\":1,\"minor\":0},\"enums\":[],"
                               "\"types\":[{\"guid\":\"9404\",\"name\":\"OverNameJson\",\"schemaVersion\":1,"
                               "\"size\":8,\"alignment\":8,\"triviallyRelocatable\":true,"
                               "\"properties\":[{\"stableFieldId\":\"1\",\"name\":\"")) &&
                               oversizedJson.TryAppend(StringView(bigName, kMaxSchemaFieldNameLength + 1)) &&
                               oversizedJson.TryAppend(StringView(
                                       "\",\"type\":\"Int64\",\"exactTypeGuid\":\"0\",\"flags\":[\"Save\"],"
                                       "\"defaultValue\":{\"type\":\"Int64\",\"value\":\"0\"}}],"
                                       "\"methods\":[],\"signals\":[],\"tombstoneFieldIds\":[]}]}")));
            NOVA_CHECK(context, ImportSchemaForEvolution(scratch, oversizedJson.View()).Code() ==
                                        ErrorCode::OutOfCapacity);
            NOVA_CHECK(context, scratch.TypeCount() == 0 && scratch.EnumCount() == 0);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C19Evol10TypeLayoutCompatibilityGuards(TestContext& context) {
    TestAllocator allocator;
    {
        auto buildLayoutType = [](ClassDB& db, uint32_t ver, SchemaSemVer semVer, uint32_t size, uint32_t align,
                                  bool reloc, bool addField) -> bool {
            TypeInfo t{};
            t.typeGuid = 9601;
            t.name = Name(db, "LayoutEvolType");
            t.schemaVersion = ver;
            t.semanticVersion = semVer;
            t.size = size;
            t.alignment = align;
            t.isTriviallyRelocatable = reloc;
            t.properties = Array<PropertyInfo>(db.Allocator());
            t.methods = Array<MethodInfo>(db.Allocator());
            t.signals = Array<SignalInfo>(db.Allocator());
            (void)PushProp(t, MakeEvolProperty(db, 10, "score", VariantType::Int64,
                                               PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save,
                                               Variant::FromInt64(0)));
            if (addField) {
                (void)PushProp(t, MakeEvolProperty(db, 20, "bonus", VariantType::Int64,
                                                   PropertyFlags::Readable | PropertyFlags::Save,
                                                   Variant::FromInt64(0)));
            }
            return db.RegisterType(t).IsOk() && db.Freeze().IsOk();
        };

        ClassDB baseDb(allocator.Context());
        NOVA_CHECK(context, buildLayoutType(baseDb, 1, SchemaSemVer{1, 0, 0}, 64, 8, true, false));

        // 1. Same-version size/alignment/relocatable mutation is ALWAYS Breaking (even under AllowMajorBreaking).
        {
            ClassDB sameVerDrift(allocator.Context());
            NOVA_CHECK(context, buildLayoutType(sameVerDrift, 1, SchemaSemVer{1, 0, 0}, 80, 16, true, false));
            const Result<SchemaDiffReport> dStrict =
                    CompareSchemas(baseDb, sameVerDrift, CompatibilityPolicy::StrictBackward, allocator.Context());
            const Result<SchemaDiffReport> dMajor =
                    CompareSchemas(baseDb, sameVerDrift, CompatibilityPolicy::AllowMajorBreaking, allocator.Context());
            NOVA_CHECK(context, dStrict.IsOk() && !dStrict.Value().isCompatible);
            NOVA_CHECK(context, dMajor.IsOk() && !dMajor.Value().isCompatible);
            bool sawLayout = false;
            for (size_t i = 0; dStrict.IsOk() && i < dStrict.Value().entries.Size(); ++i) {
                if (dStrict.Value().entries.TryGet(i)->kind == SchemaChangeKind::TypeLayoutChanged &&
                    dStrict.Value().entries.TryGet(i)->errorCode == ErrorCode::IncompatibleContent) {
                    sawLayout = true;
                }
            }
            NOVA_CHECK(context, sawLayout);
            const Result<String> json = FormatSchemaDiffJson(dStrict.Value(), allocator.Context());
            NOVA_CHECK(context, json.IsOk() && HasSubstr(json.Value().View(), "\"TypeLayoutChanged\""));
            const Result<MigrationDescriptor> desc = BuildMigrationDescriptor(
                    baseDb, sameVerDrift, 9601, CompatibilityPolicy::AllowMajorBreaking, allocator.Context());
            NOVA_CHECK(context, desc.IsErr() && desc.Code() == ErrorCode::IncompatibleContent);
        }

        // 1b. Non-multiple size % alignment (72 % 16 != 0) is ALWAYS Breaking (InvalidAlignment) even under AllowMajorBreaking.
        {
            ClassDB misalignedCand(allocator.Context());
            NOVA_CHECK(context, buildLayoutType(misalignedCand, 2, SchemaSemVer{2, 0, 0}, 72, 16, true, false));
            const Result<SchemaDiffReport> dMis =
                    CompareSchemas(baseDb, misalignedCand, CompatibilityPolicy::AllowMajorBreaking, allocator.Context());
            NOVA_CHECK(context, dMis.IsOk() && !dMis.Value().isCompatible);
            const Result<MigrationDescriptor> descMis = BuildMigrationDescriptor(
                    baseDb, misalignedCand, 9601, CompatibilityPolicy::AllowMajorBreaking, allocator.Context());
            NOVA_CHECK(context, descMis.IsErr() && descMis.Code() == ErrorCode::InvalidAlignment);
        }

        // 2. Bumped-version alignment drift (8->16) / size shrink (64->48) / reloc loss (true->false):
        //    Breaking under StrictBackward, CompatibleWithMigration under AllowMajorBreaking + major bump.
        const struct {
            uint32_t size;
            uint32_t align;
            bool reloc;
        } majorCases[] = {
            {64, 16, true},
            {48, 8, true},
            {64, 8, false},
        };
        for (const auto& mc : majorCases) {
            ClassDB majorCand(allocator.Context());
            NOVA_CHECK(context,
                       buildLayoutType(majorCand, 2, SchemaSemVer{2, 0, 0}, mc.size, mc.align, mc.reloc, false));
            const Result<SchemaDiffReport> dStrict =
                    CompareSchemas(baseDb, majorCand, CompatibilityPolicy::StrictBackward, allocator.Context());
            NOVA_CHECK(context, dStrict.IsOk() && !dStrict.Value().isCompatible && dStrict.Value().breakingCount >= 1);
            const Result<SchemaDiffReport> dMajor =
                    CompareSchemas(baseDb, majorCand, CompatibilityPolicy::AllowMajorBreaking, allocator.Context());
            NOVA_CHECK(context, dMajor.IsOk() && dMajor.Value().isCompatible && dMajor.Value().requiresMigration);
            bool sawMigLayout = false;
            for (size_t i = 0; dMajor.IsOk() && i < dMajor.Value().entries.Size(); ++i) {
                const SchemaDiffEntry& e = *dMajor.Value().entries.TryGet(i);
                if (e.kind == SchemaChangeKind::TypeLayoutChanged &&
                    e.severity == SchemaChangeSeverity::CompatibleWithMigration) {
                    sawMigLayout = true;
                }
            }
            NOVA_CHECK(context, sawMigLayout);
        }

        // 3. Bumped-version additive size growth (64->80, same align=8, reloc=true) stays compatible with 0 TypeLayoutChanged.
        {
            ClassDB additive(allocator.Context());
            NOVA_CHECK(context, buildLayoutType(additive, 2, SchemaSemVer{1, 1, 0}, 80, 8, true, true));
            const Result<SchemaDiffReport> dAdd =
                    CompareSchemas(baseDb, additive, CompatibilityPolicy::StrictAliasRequired, allocator.Context());
            NOVA_CHECK(context, dAdd.IsOk() && dAdd.Value().isCompatible && dAdd.Value().breakingCount == 0);
            bool sawLayout = false;
            for (size_t i = 0; dAdd.IsOk() && i < dAdd.Value().entries.Size(); ++i) {
                if (dAdd.Value().entries.TryGet(i)->kind == SchemaChangeKind::TypeLayoutChanged) {
                    sawLayout = true;
                }
            }
            NOVA_CHECK(context, !sawLayout);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

} // namespace

void RunSchemaEvolutionTests(TestContext& context) {
    RunCase(context, "C19-EVOL-01 safe additive upgrade and default hydration", C19Evol01SafeAdditiveUpgrade);
    RunCase(context, "C19-EVOL-02 alias rename migration and lookup guards", C19Evol02AliasRenameAndLookup);
    RunCase(context, "C19-EVOL-03 breaking change rejection and major policy", C19Evol03BreakingChangeRejectionAndMajorPolicy);
    RunCase(context, "C19-EVOL-04 transactional rollback on invalid migration value",
            C19Evol04TransactionalRollbackOnInvalidValues);
    RunCase(context, "C19-EVOL-05 JSON schema export and import round-trip", C19Evol05JsonSchemaExportRoundTrip);
    RunCase(context, "C19-EVOL-06 duplicate alias cycles and self-alias guards",
            C19Evol06DuplicateAliasCyclesAndSelfAlias);
    RunCase(context, "C19-EVOL-07 empty and oversized field name guards", C19Evol07EmptyAndOversizedFieldNames);
    RunCase(context, "C19-EVOL-08 schema version downgrade and scalar narrowing",
            C19Evol08VersionDowngradeAndScalarNarrowing);
    RunCase(context, "C19-EVOL-09 truncated and corrupt JSON schema import",
            C19Evol09TruncatedAndCorruptJsonSchemaImport);
    RunCase(context, "C19-EVOL-10 type layout compatibility across evolution policies",
            C19Evol10TypeLayoutCompatibilityGuards);
}

} // namespace nova::test

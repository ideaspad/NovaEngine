#include "dascript_reload.hpp"

#include <stdio.h>
#include <string.h>

namespace {
using namespace nova;
using namespace nova::reload;
constexpr ProgramId kPlayer = 11;
constexpr ProgramId kPeer = 22;
constexpr EventId kEvent = 17;
constexpr uint64_t kScore = 7;
constexpr uint64_t kBonus = 4294967303ULL;
unsigned g_checks = 0;

#define CHECK(...) do { \
    ++g_checks; \
    if (!(__VA_ARGS__)) { \
        fprintf(stderr, "FAIL line=%d %s phase=%s program=%u detail=%s\n", \
                __LINE__, #__VA_ARGS__, PhaseName(diag.phase), diag.program, diag.detail); \
        return false; \
    } \
} while (false)

struct Fixture {
    char source[4096]{};
    char path[128]{};

    bool Load(const char* name) {
        char relative[128]{};
        snprintf(relative, sizeof(relative), "scripts/%s.das", name);
        snprintf(path, sizeof(path), "res://%s.das", name);
        FILE* file = fopen(relative, "rb");
        if (!file) {
            return false;
        }
        const auto bytes = fread(source, 1, sizeof(source), file);
        const bool valid = bytes && bytes < sizeof(source) && feof(file) && !ferror(file) &&
                           !memchr(source, 0, bytes);
        fclose(file);
        return valid;
    }

    DaScriptSource For(ProgramId program) const {
        return {program, 1000u + program, path, source};
    }
};

bool Has(const ReloadSession& session, InstanceHandle handle, uint64_t id, int64_t expected) {
    const auto* state = session.InstanceState(handle);
    const auto* field = state ? state->Find(id) : nullptr;
    int64_t value = 0;
    return field && field->TryGetInt64(value) && value == expected;
}

bool Run(AllocatorContext allocator) {
    ReloadDiagnostic diag;
    Fixture first, second, broken, changed, wrong;
    CHECK(first.Load("v1") && second.Load("v2") && broken.Load("v3") &&
          changed.Load("incompatible") && wrong.Load("wrong_signature"));
    ReloadSession session(allocator);
    const DaScriptSource initial[] = {first.For(kPlayer), first.For(kPeer)};
    DaScriptReloadFactory original(allocator, session, {initial, 2});
    CHECK(original.Register(kPlayer, diag));
    CHECK(original.Register(kPeer, diag));
    const auto player = session.CreateInstance(kPlayer, &diag);
    const auto peer = session.CreateInstance(kPeer, &diag);
    CHECK(player && peer);
    const auto actor = player.Value();
    const auto other = peer.Value();
    const auto firstClick = session.Call(actor, kDaScriptClick, 1, &diag);
    CHECK(firstClick && firstClick.Value() == 10 && Has(session, actor, kScore, 10));
    CHECK(Has(session, other, kScore, 0));
    const auto subscription = session.ConnectCallback(kEvent, actor, kDaScriptClick, &diag);
    CHECK(subscription);
    const uint64_t oldId = subscription.Value();
    const auto* originalSchema = session.ActiveSchema(kPlayer);

    DependencyGraph graph(allocator);
    const ModuleId root = 1;
    CHECK(graph.AddModule(root, kPlayer, "res://player.das", {}, {}, {}, &diag));
    CHECK(graph.AddModule(2, kPeer, "res://peer.das", {&root, 1}, {}, {}, &diag));
    auto prepare = [&](const Fixture& playerSource, const Fixture& peerSource) {
        const DaScriptSource batch[] = {playerSource.For(kPlayer), peerSource.For(kPeer)};
        DaScriptReloadFactory factory(allocator, session, {batch, 2});
        return session.PrepareFromClosure(graph, {&root, 1}, factory.Factory(), &diag);
    };
    auto untouched = [&]() {
        return session.ProgramVersion(kPlayer) == 1 && session.ProgramVersion(kPeer) == 1 &&
               session.ActiveSchema(kPlayer) == originalSchema && session.IsCallbackActive(oldId) &&
               !session.PreparedProgramCount() && !session.RevokedCallbackCount() &&
               Has(session, actor, kScore, 10) && session.InstanceState(actor)->FieldCount() == 1;
    };
    CHECK(prepare(second, wrong).Code() == ErrorCode::IncompatibleContent);
    CHECK(diag.phase == ReloadPhase::Binding && diag.program == kPeer && untouched());
    CHECK(prepare(second, second) && session.PreparedProgramCount() == 2);
    session.CancelPrepared();
    CHECK(untouched() && session.CanceledBatchCount() == 1);
    const auto oldClick = session.Call(other, kDaScriptClick, 1, &diag);
    CHECK(oldClick && oldClick.Value() == 10 && Has(session, other, kScore, 10));
    printf("PASS RELOAD-01 closure=11,22 last_bind_rollback=1 cancel=1 old_score=10\n");

    CallLease lease;
    CHECK(session.BeginCall(actor, lease, &diag));
    CHECK(prepare(second, second) && session.PreparedProgramCount() == 2);
    CHECK(session.CommitPrepared(1, &diag).Code() == ErrorCode::InvalidState);
    CHECK(diag.phase == ReloadPhase::Drain && session.InFlightCalls() == 1);
    CHECK(session.ProgramVersion(kPlayer) == 1 && session.IsCallbackActive(oldId));
    lease.End();
    CHECK(!session.InFlightCalls());
    CHECK(session.Call(actor, kDaScriptClick, 1, &diag).Code() == ErrorCode::InvalidState);
    CHECK(session.DispatchCallback(kEvent, 1, &diag).Code() == ErrorCode::InvalidState);
    CHECK(Has(session, actor, kScore, 10) && session.BeginTick(&diag));
    CHECK(!session.CommitPrepared(1, &diag) && diag.phase == ReloadPhase::Drain);
    CHECK(session.EndTick(&diag));
    CHECK(!session.CommitPrepared(1, &diag) && diag.phase == ReloadPhase::Commit);
    CHECK(session.CommitPrepared(2, &diag));
    CHECK(session.ProgramVersion(kPlayer) == 2 && session.ProgramVersion(kPeer) == 2);
    CHECK(session.CurrentTick() == 2 && !session.PreparedProgramCount() && session.FailedCommitCount() == 3);
    CHECK(session.LastMigrationStats().preservedFields == 2 && session.LastMigrationStats().addedFields == 2);
    CHECK(Has(session, actor, kScore, 10) && Has(session, actor, kBonus, 5));
    CHECK(Has(session, other, kScore, 10) && Has(session, other, kBonus, 5));
    printf("PASS RELOAD-03 drain=1 tick_boundary=2 blocked_writes=2 versions=2,2\n");

    const uint64_t newId = session.ActiveCallbackId(kEvent, actor, kDaScriptClick.method);
    CHECK(newId && newId != oldId && !session.IsCallbackActive(oldId));
    CHECK(session.IsCallbackActive(newId) && session.ActiveCallbackCount() == 1 && session.RevokedCallbackCount() == 1);
    const auto delivered = session.DispatchCallback(kEvent, 1, &diag);
    CHECK(delivered && delivered.Value() == 1 && Has(session, actor, kScore, 30) && Has(session, actor, kBonus, 5));
    CHECK(Has(session, other, kScore, 10));
    printf("PASS HOT-01 score=10->30 bonus=5 version=2\n");
    printf("PASS HOT-02 old_revoked=1 new_deliveries=1 stale_deliveries=0\n");

    const auto* live = session.ActiveSchema(kPlayer);
    auto stillActive = [&](int64_t score) {
        return session.ActiveSchema(kPlayer) == live && session.ProgramVersion(kPlayer) == 2 &&
               session.ProgramVersion(kPeer) == 2 && !session.PreparedProgramCount() &&
               session.ActiveCallbackId(kEvent, actor, kDaScriptClick.method) == newId &&
               Has(session, actor, kScore, score) && Has(session, actor, kBonus, 5) &&
               Has(session, other, kScore, 10) && !session.InFlightCalls();
    };
    CHECK(prepare(broken, second).Code() == ErrorCode::CompileFailed);
    CHECK(diag.phase == ReloadPhase::Prepare && diag.program == kPlayer && strstr(diag.detail, "v3.das:") &&
          !strstr(diag.detail, "v3.das:0 ") && stillActive(30));
    printf("compiler %s\n", diag.detail);
    const auto retry = session.Call(actor, kDaScriptClick, 1, &diag);
    CHECK(retry && retry.Value() == 50 && stillActive(50));
    printf("PASS SYNTAX v3_rejected=1 active=2 score=50\n");

    // Fail on the second instance after the first migration has been staged.
    CHECK(prepare(second, changed).Code() == ErrorCode::IncompatibleContent);
    CHECK(diag.phase == ReloadPhase::Migration && diag.program == kPeer && diag.fieldId == kScore && stillActive(50));
    printf("migration %s\n", diag.detail);
    CHECK(session.Call(actor, kDaScriptClick, -1, &diag).Code() == ErrorCode::InvalidState);
    CHECK(strstr(diag.detail, "discard this draft") && diag.line && stillActive(50));
    const auto recovered = session.Call(actor, kDaScriptClick, 1, &diag);
    CHECK(recovered && recovered.Value() == 70 && stillActive(70));
    printf("PASS RELOAD-02 field=7 rejected=Int64->Bool last_migration_rollback=1 panic_rollback=1 score=70\n");

    // C20-01 / C19-01 integration: frozen ClassDB + exactTypeGuid (i32->u32) + tombstoneFieldIds.
    {
        constexpr TypeGUID kTypedGuid = 5001u;
        constexpr TypeGUID kI32Guid = 0x101u;
        constexpr TypeGUID kU32Guid = 0x102u;
        constexpr uint64_t kTombstoneId = 99u;
        constexpr uint64_t kComboId = 8u;

        auto makeDb = [&](ClassDB& db, TypeGUID scoreExactGuid, bool includeCombo, bool keepTombstone,
                          bool reuseTombstone) -> bool {
            TypeInfo ti;
            ti.properties = Array<PropertyInfo>(allocator);
            ti.methods = Array<MethodInfo>(allocator);
            ti.signals = Array<SignalInfo>(allocator);
            ti.tombstoneFieldIds = Array<uint64_t>(allocator);
            ti.typeGuid = kTypedGuid;
            ti.schemaVersion = 1;
            auto tname = db.InternName("TypedActor");
            if (!tname) return false;
            ti.name = tname.Value();
            ti.size = 16;
            ti.alignment = 8;

            PropertyInfo pScore;
            pScore.stableFieldId = kScore;
            auto sname = db.InternName("score");
            if (!sname) return false;
            pScore.name = sname.Value();
            pScore.variantType = VariantType::Int64;
            pScore.exactTypeGuid = scoreExactGuid;
            pScore.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save | PropertyFlags::Observe;
            pScore.defaultValue = Variant::FromInt64(0);
            if (!ti.properties.Reserve(3) || !ti.properties.TryPushBack(pScore)) return false;

            if (includeCombo) {
                PropertyInfo pCombo;
                pCombo.stableFieldId = kComboId;
                auto cname = db.InternName("combo");
                if (!cname) return false;
                pCombo.name = cname.Value();
                pCombo.variantType = VariantType::Int64;
                pCombo.exactTypeGuid = kI32Guid;
                pCombo.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save | PropertyFlags::Observe;
                pCombo.defaultValue = Variant::FromInt64(3);
                if (!ti.properties.TryPushBack(pCombo)) return false;
            }
            if (reuseTombstone) {
                PropertyInfo pBad;
                pBad.stableFieldId = kTombstoneId;
                auto bname = db.InternName("legacy_reused");
                if (!bname) return false;
                pBad.name = bname.Value();
                pBad.variantType = VariantType::Int64;
                pBad.exactTypeGuid = kI32Guid;
                pBad.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save | PropertyFlags::Observe;
                pBad.defaultValue = Variant::FromInt64(0);
                if (!ti.properties.TryPushBack(pBad)) return false;
            }
            if (keepTombstone) {
                if (!ti.tombstoneFieldIds.Reserve(1) || !ti.tombstoneFieldIds.TryPushBack(kTombstoneId)) return false;
            }
            return db.RegisterType(ti).IsOk() && db.Freeze().IsOk();
        };

        ClassDB dbV1(allocator);
        ClassDB dbBadExact(allocator);
        ClassDB dbBadDropTomb(allocator);
        ClassDB dbV2Ok(allocator);
        CHECK(makeDb(dbV1, kI32Guid, false, true, false));
        CHECK(makeDb(dbBadExact, kU32Guid, false, true, false));
        CHECK(makeDb(dbBadDropTomb, kI32Guid, false, false, false));
        CHECK(makeDb(dbV2Ok, kI32Guid, true, true, false));

        // Verify C19-01 ClassDB::CheckCompatibilityDetailed integration catches i32->u32 and dropped tombstone.
        CHECK(CheckClassDBMigrationCompatibility(dbV1, dbBadExact, &diag).Code() == ErrorCode::IncompatibleContent);
        CHECK(diag.phase == ReloadPhase::Migration && diag.fieldId == kScore);
        CHECK(CheckClassDBMigrationCompatibility(dbV1, dbBadDropTomb, &diag).Code() == ErrorCode::IncompatibleContent);
        CHECK(diag.phase == ReloadPhase::Migration && diag.fieldId == kTombstoneId);
        CHECK(CheckClassDBMigrationCompatibility(dbV1, dbV2Ok, &diag).IsOk());

        static constexpr const char* kTypedV1 =
            "options gen2\nrequire nova_reload\n"
            "[export]\ndef describe(var layout : ReloadLayout) {\n"
            "  define_int_typed(layout, 7ul, 257ul, 0l)\n"
            "  define_tombstone(layout, 99ul)\n"
            "}\n"
            "[export]\ndef click(var draft : ReloadState; delta : int) : int {\n"
            "  let s = read_int(draft, 7ul) + int64(delta) * 10l\n"
            "  write_int(draft, 7ul, s)\n"
            "  return int(s)\n"
            "}\n";
        static constexpr const char* kTypedBadExact =
            "options gen2\nrequire nova_reload\n"
            "[export]\ndef describe(var layout : ReloadLayout) {\n"
            "  define_int_typed(layout, 7ul, 258ul, 0l)\n"
            "  define_tombstone(layout, 99ul)\n"
            "}\n"
            "[export]\ndef click(var draft : ReloadState; delta : int) : int {\n"
            "  return delta\n"
            "}\n";
        static constexpr const char* kTypedReuseTomb =
            "options gen2\nrequire nova_reload\n"
            "[export]\ndef describe(var layout : ReloadLayout) {\n"
            "  define_int_typed(layout, 7ul, 257ul, 0l)\n"
            "  define_int_typed(layout, 99ul, 257ul, 1l)\n"
            "  define_tombstone(layout, 99ul)\n"
            "}\n"
            "[export]\ndef click(var draft : ReloadState; delta : int) : int {\n"
            "  return delta\n"
            "}\n";
        static constexpr const char* kTypedDropTomb =
            "options gen2\nrequire nova_reload\n"
            "[export]\ndef describe(var layout : ReloadLayout) {\n"
            "  define_int_typed(layout, 7ul, 257ul, 0l)\n"
            "}\n"
            "[export]\ndef click(var draft : ReloadState; delta : int) : int {\n"
            "  return delta\n"
            "}\n";
        static constexpr const char* kTypedV2Ok =
            "options gen2\nrequire nova_reload\n"
            "[export]\ndef describe(var layout : ReloadLayout) {\n"
            "  define_int_typed(layout, 8ul, 257ul, 3l)\n"
            "  define_int_typed(layout, 7ul, 257ul, 0l)\n"
            "  define_tombstone(layout, 99ul)\n"
            "}\n"
            "[export]\ndef click(var draft : ReloadState; delta : int) : int {\n"
            "  let s = read_int(draft, 7ul) + read_int(draft, 8ul) + int64(delta) * 20l\n"
            "  write_int(draft, 7ul, s)\n"
            "  return int(s)\n"
            "}\n";

        constexpr ProgramId kTypedProg = 33;
        ReloadSession typedSession(allocator);
        const DaScriptSource srcV1[] = {{kTypedProg, kTypedGuid, "res://typed_v1.das", kTypedV1, &dbV1}};
        DaScriptReloadFactory regFactory(allocator, typedSession, {srcV1, 1});
        CHECK(regFactory.Register(kTypedProg, diag).IsOk());
        auto instRes = typedSession.CreateInstance(kTypedProg, &diag);
        CHECK(instRes.IsOk());
        const InstanceHandle h = instRes.Value();
        auto c1 = typedSession.Call(h, kDaScriptClick, 2, &diag);
        CHECK(c1.IsOk() && c1.Value() == 20 && Has(typedSession, h, kScore, 20));
        const auto* oldTyped = typedSession.ActiveSchema(kTypedProg);
        CHECK(oldTyped && oldTyped->Find(kScore) &&
              HasFlag(oldTyped->Find(kScore)->flags, PropertyFlags::Readable));

        // Each declared field matches, but V1 omits the frozen V2 combo.
        // Preflight must reject this subset before pending state exists.
        const DaScriptSource incomplete[] = {
            {kTypedProg, kTypedGuid, "res://typed_incomplete.das", kTypedV1, &dbV2Ok}};
        DaScriptReloadFactory missingField(allocator, typedSession, {incomplete, 1});
        CHECK(typedSession.PreparePrograms({&kTypedProg, 1}, missingField.Factory(), &diag).Code() ==
              ErrorCode::IncompatibleContent);
        CHECK(diag.phase == ReloadPhase::Prepare && diag.fieldId == kComboId &&
              typedSession.ActiveSchema(kTypedProg) == oldTyped && typedSession.PreparedProgramCount() == 0 &&
              Has(typedSession, h, kScore, 20));

        // 1) Reject i32->u32 exactTypeGuid mismatch (same VariantType::Int64) during Migration.
        const DaScriptSource srcBadExact[] = {{kTypedProg, kTypedGuid, "res://typed_u32.das", kTypedBadExact, &dbBadExact}};
        DaScriptReloadFactory fBadExact(allocator, typedSession, {srcBadExact, 1});
        CHECK(typedSession.PreparePrograms({&kTypedProg, 1}, fBadExact.Factory(), &diag).Code() ==
              ErrorCode::IncompatibleContent);
        CHECK(diag.phase == ReloadPhase::Migration && diag.fieldId == kScore);
        CHECK(typedSession.ProgramVersion(kTypedProg) == 1 && Has(typedSession, h, kScore, 20));

        // 2) Reject tombstone reuse in candidate schema.
        const DaScriptSource srcReuse[] = {{kTypedProg, kTypedGuid, "res://typed_reuse.das", kTypedReuseTomb, nullptr}};
        DaScriptReloadFactory fReuse(allocator, typedSession, {srcReuse, 1});
        CHECK(typedSession.PreparePrograms({&kTypedProg, 1}, fReuse.Factory(), &diag).Code() ==
              ErrorCode::IncompatibleContent);
        CHECK(diag.fieldId == kTombstoneId && typedSession.ProgramVersion(kTypedProg) == 1);

        // 3) Reject dropped tombstone in candidate schema (both against ClassDB and against V1 StateSchema).
        const DaScriptSource srcDrop[] = {{kTypedProg, kTypedGuid, "res://typed_drop.das", kTypedDropTomb, nullptr}};
        DaScriptReloadFactory fDrop(allocator, typedSession, {srcDrop, 1});
        CHECK(typedSession.PreparePrograms({&kTypedProg, 1}, fDrop.Factory(), &diag).Code() ==
              ErrorCode::IncompatibleContent);
        CHECK(diag.phase == ReloadPhase::Migration && diag.fieldId == kTombstoneId);
        CHECK(typedSession.ProgramVersion(kTypedProg) == 1 && Has(typedSession, h, kScore, 20));

        // 4) Recovery: old V1 still runs cleanly, then valid V2 commits at tick boundary preserving score + adding combo=3.
        auto c2 = typedSession.Call(h, kDaScriptClick, 1, &diag);
        CHECK(c2.IsOk() && c2.Value() == 30 && Has(typedSession, h, kScore, 30));

        const DaScriptSource srcV2[] = {{kTypedProg, kTypedGuid, "res://typed_v2.das", kTypedV2Ok, &dbV2Ok}};
        DaScriptReloadFactory fV2(allocator, typedSession, {srcV2, 1});
        CHECK(typedSession.PreparePrograms({&kTypedProg, 1}, fV2.Factory(), &diag).IsOk());
        CHECK(typedSession.CommitPrepared(1, &diag).IsOk());
        CHECK(typedSession.ProgramVersion(kTypedProg) == 2 && Has(typedSession, h, kScore, 30) &&
              Has(typedSession, h, kComboId, 3));
        auto c3 = typedSession.Call(h, kDaScriptClick, 1, &diag);
        CHECK(c3.IsOk() && c3.Value() == 53 && Has(typedSession, h, kScore, 53));
        printf("PASS C20-SCHEMA exact_i32_to_u32_rejected=1 tombstone_reuse_drop_rejected=1 v2_score=53\n");
    }
    return true;
}
} // namespace

int main() {
    nova::HeapAllocator heap;
    const bool passed = Run(heap.Context());
    const bool clean = !heap.ActiveCount() && !heap.ActiveBytes() && !heap.InvalidDeallocationCount() &&
                       !heap.CrossContextDeallocationCount();
    printf("checks=%u active=%llu bytes=%llu clean=%d\n", g_checks,
           static_cast<unsigned long long>(heap.ActiveCount()), static_cast<unsigned long long>(heap.ActiveBytes()),
           clean ? 1 : 0);
    return passed && clean ? 0 : 1;
}

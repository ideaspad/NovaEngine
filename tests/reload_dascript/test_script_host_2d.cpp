// C20-01 real daScript 0.6.6 verification of DasScriptHost2D (script_bridge_das.cpp + script_host_2d.hpp).
// Pure Foundation consumer: zero daScript headers, zero STL, zero exceptions (ADR-0012).

#include "script_host_2d.hpp"

#include <stdio.h>
#include <string.h>

namespace {

using namespace nova;
using namespace nova::runtime2d;

uint32_t g_checks = 0u;

#define CHECK(...)                                                                    \
    do {                                                                              \
        ++g_checks;                                                                   \
        if (!(__VA_ARGS__)) {                                                         \
            fprintf(stderr, "FAIL line=%d %s\n", __LINE__, #__VA_ARGS__);             \
            return false;                                                             \
        }                                                                             \
    } while (false)

bool FindField(const ScriptFieldKV* fields, uint32_t count, uint64_t id, int64_t& outVal) noexcept {
    for (uint32_t i = 0u; i < count; ++i) {
        if (fields[i].fieldId == id) {
            outVal = fields[i].value;
            return true;
        }
    }
    return false;
}

bool TestFieldCapacityAndTransactions(AllocatorContext alloc) noexcept {
    static constexpr const char* kCapScript =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    let tick = sim_tick(ctx)\n"
        "    if (tick == 1l) {\n"
        "        for (i in range(16)) {\n"
        "            set_field(ctx, int64(i + 1), int64(100 + i + 1))\n"
        "        }\n"
        "        add_score(ctx, 16)\n"
        "    } elif (tick == 2l) {\n"
        "        // Full 16/16: overwrite existing 16th and 1st keys must succeed.\n"
        "        set_field(ctx, 16l, 916l)\n"
        "        set_field(ctx, 1l, 901l)\n"
        "        add_score(ctx, 2)\n"
        "    } elif (tick == 3l) {\n"
        "        // Same step: mutate old key + add_score + request_next_level + write 17th NEW key -> MUST fail!\n"
        "        set_field(ctx, 1l, -999l)\n"
        "        add_score(ctx, 500)\n"
        "        add_progress(ctx, 99)\n"
        "        request_next_level(ctx)\n"
        "        set_status(ctx, \"must_be_discarded\")\n"
        "        set_field(ctx, 17l, 1700l)\n"
        "    } elif (tick == 4l) {\n"
        "        // Recovery step: overwrite existing key 1 cleanly once.\n"
        "        let v = get_field(ctx, 1l, 0l)\n"
        "        set_field(ctx, 1l, v + 1l)\n"
        "        add_score(ctx, 5)\n"
        "    }\n"
        "}\n";

    static constexpr const char* kResetOverflowScript =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_reset(var ctx : Runtime2DStepCtx) {\n"
        "    for (i in range(17)) {\n"
        "        set_field(ctx, int64(i + 1), int64(i * 10))\n"
        "    }\n"
        "}\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    add_score(ctx, 7)\n"
        "}\n";

    static constexpr const char* kResetPanicScript =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_reset(var ctx : Runtime2DStepCtx) {\n"
        "    set_field(ctx, 1l, -777l)\n"
        "    set_field(ctx, 2l, -888l)\n"
        "    panic(\"rec02_reset_boom\")\n"
        "}\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    let v = get_field(ctx, 1l, 0l)\n"
        "    set_field(ctx, 1l, v + 10l)\n"
        "    add_score(ctx, 3)\n"
        "}\n";

    static constexpr const char* kResetCleanScript =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_reset(var ctx : Runtime2DStepCtx) {\n"
        "    set_field(ctx, 1l, 42l)\n"
        "}\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    add_score(ctx, 1)\n"
        "}\n";

    DasScriptHost2D host;
    // Uninitialized host must reject ExportState and Reset explicitly.
    ScriptFieldKV scratch[kMaxScriptFields]{};
    uint32_t scratchCount = 99u;
    CHECK(host.ExportState(Span<ScriptFieldKV>(scratch, kMaxScriptFields), scratchCount).Code() ==
          ErrorCode::InvalidState);
    CHECK(scratchCount == 0u);
    CHECK(host.Reset().Code() == ErrorCode::InvalidState);

    CHECK(host.Initialize(alloc).IsOk());
    CHECK(host.LoadSource(StringView("cap.das"), StringView(kCapScript)).IsOk());
    CHECK(host.CurrentVersion() == 1u);

    // 1. Fill 16 distinct keys -> count=16 (256 B payload).
    static_assert(sizeof(ScriptFieldKV) * kMaxScriptFields == 256u);
    ScriptTickInput in{};
    ScriptTickOutput out{};
    in.simTick = 1u;
    CHECK(host.Step(in, out).IsOk());
    CHECK(out.scoreDelta == 16 && !out.requestLevelAdvance);
    ScriptFieldKV exported[kMaxScriptFields]{};
    uint32_t count = 0u;
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u);
    int64_t val = 0;
    CHECK(FindField(exported, count, 1u, val) && val == 101);
    CHECK(FindField(exported, count, 16u, val) && val == 116);

    // 2. Full 16/16: overwrite existing 16th and 1st items succeeds.
    in.simTick = 2u;
    CHECK(host.Step(in, out).IsOk());
    CHECK(out.scoreDelta == 2);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u);
    CHECK(FindField(exported, count, 1u, val) && val == 901);
    CHECK(FindField(exported, count, 16u, val) && val == 916);

    // 3. Same step: mutate old key + add_score + request_next_level + 17th NEW key -> OutOfCapacity & zeroed out!
    in.simTick = 3u;
    out.scoreDelta = 777;
    out.requestLevelAdvance = true;
    Result<void> ov = host.Step(in, out);
    CHECK(ov.Code() == ErrorCode::OutOfCapacity);
    CHECK(out.scoreDelta == 0 && out.progressDelta == 0 && !out.requestLevelAdvance && !out.statusUpdated);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u);
    CHECK(FindField(exported, count, 1u, val) && val == 901);
    CHECK(FindField(exported, count, 16u, val) && val == 916);

    // 4. Recovery step after overflow advances cleanly ONCE.
    in.simTick = 4u;
    CHECK(host.Step(in, out).IsOk());
    CHECK(out.scoreDelta == 5);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 902);

    // 5. ExportState last-item failure (buffer of 15 when 16 fields exist) -> explicit OutOfCapacity, outCount=0!
    ScriptFieldKV smallBuf[15]{};
    uint32_t smallCount = 99u;
    CHECK(host.ExportState(Span<ScriptFieldKV>(smallBuf, 15u), smallCount).Code() == ErrorCode::OutOfCapacity);
    CHECK(smallCount == 0u);

    // 6. ImportState 17 items -> OutOfCapacity, zero truncation, old 16 items untouched!
    ScriptFieldKV seventeen[17]{};
    for (uint32_t i = 0u; i < 17u; ++i) {
        seventeen[i] = ScriptFieldKV{100u + i, static_cast<int64_t>(i)};
    }
    CHECK(host.ImportState(Span<const ScriptFieldKV>(seventeen, 17u)).Code() == ErrorCode::OutOfCapacity);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 902);

    // 7. ImportState duplicate keys -> AlreadyExists, old 16 items untouched!
    const ScriptFieldKV dupes[3] = {{1u, 11}, {2u, 22}, {1u, 33}};
    CHECK(host.ImportState(Span<const ScriptFieldKV>(dupes, 3u)).Code() == ErrorCode::AlreadyExists);
    CHECK(strstr(host.LastDiagnostic().Data(), "duplicate script fieldId") != nullptr);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 902);

    // 8. Reset() writing 17 keys -> OutOfCapacity, discards candidate, preserves all 16 old fields!
    CHECK(host.TryReload(StringView("reset_ov.das"), StringView(kResetOverflowScript)).IsOk());
    CHECK(host.Reset().Code() == ErrorCode::OutOfCapacity);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 902 &&
          FindField(exported, count, 16u, val) && val == 916);

    // 9. REC-02: Reset() writing fields then panic -> InvalidState, preserves all old fields, next Step works!
    CHECK(host.TryReload(StringView("reset_panic.das"), StringView(kResetPanicScript)).IsOk());
    Result<void> rp = host.Reset();
    CHECK(rp.Code() == ErrorCode::InvalidState);
    CHECK(strstr(host.LastDiagnostic().Data(), "rec02_reset_boom") != nullptr);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 902);
    CHECK(host.ImportState(Span<const ScriptFieldKV>(exported, count)).IsOk());
    CHECK(strstr(host.LastDiagnostic().Data(), "rec02_reset_boom") != nullptr);

    // Next Step after REC-02 Reset panic still executes cleanly on old fields!
    in.simTick = 5u;
    CHECK(host.Step(in, out).IsOk());
    CHECK(strcmp(host.LastDiagnostic().Data(), "ok") == 0);
    CHECK(out.scoreDelta == 3);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 912);

    // Fix reset script -> Reset succeeds cleanly.
    CHECK(host.TryReload(StringView("reset_ok.das"), StringView(kResetCleanScript)).IsOk());
    CHECK(host.Reset().IsOk());
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 1u && FindField(exported, count, 1u, val) && val == 42);

    host.Shutdown();
    printf("PASS R2D-CAP fill16=1 overwrite16=1 overflow17_atomic=1 import17_dup_rejected=1 export15_fail=1 reset_ov_rec02=1\n");
    return true;
}

bool TestIsolatedCandidateAndFrozenSchema(AllocatorContext alloc) noexcept {
    static constexpr const char* kV1 =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    if (secondary_pressed(ctx)) {\n"
        "        // Attempt to write tombstoned field 99 -> schema violation!\n"
        "        set_field(ctx, 99l, 123l)\n"
        "        add_score(ctx, 50)\n"
        "        return\n"
        "    }\n"
        "    let s = get_field(ctx, 7l, 0l) + 10l\n"
        "    set_field(ctx, 7l, s)\n"
        "    add_score(ctx, 10)\n"
        "}\n";

    static constexpr const char* kV2 =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    let s = get_field(ctx, 7l, 0l) + get_field(ctx, 10l, 0l) + 20l\n"
        "    set_field(ctx, 7l, s)\n"
        "    add_score(ctx, 20)\n"
        "}\n";

    DasScriptHost2D host;
    CHECK(host.Initialize(alloc).IsOk());

    // Bind frozen C19-01 schema (typeGuid=0xA001, field 7 exactType=0x101 default=5, tombstone 99).
    ScriptFieldSchemaDesc schemaV1{};
    schemaV1.typeGuid = 0xA001u;
    schemaV1.fieldCount = 1u;
    schemaV1.fields[0] = ScriptFieldDesc{7u, 0x101u, 5,
                                         ScriptFieldReadable | ScriptFieldWritable | ScriptFieldSave | ScriptFieldObserve};
    schemaV1.tombstoneCount = 1u;
    schemaV1.tombstoneFieldIds[0] = 99u;
    CHECK(host.BindFieldSchema(schemaV1).IsOk());
    CHECK(host.HasBoundFieldSchema() && host.BoundTypeGuid() == 0xA001u);

    // Reject mixing a second TypeGUID (0xB002) with same fieldId=7 into the same ScriptFieldKV[16] array!
    ScriptFieldSchemaDesc crossTypeSchema = schemaV1;
    crossTypeSchema.typeGuid = 0xB002u;
    CHECK(host.BindFieldSchema(crossTypeSchema).Code() == ErrorCode::IncompatibleContent);
    CHECK(host.BoundTypeGuid() == 0xA001u);

    CHECK(host.LoadSource(StringView("v1.das"), StringView(kV1)).IsOk());
    CHECK(host.CurrentVersion() == 1u);

    // Step 1: get_field(7) uses schema default 5 -> writes 15!
    ScriptTickInput in{};
    ScriptTickOutput out{};
    in.simTick = 1u;
    CHECK(host.Step(in, out).IsOk());
    CHECK(out.scoreDelta == 10);
    ScriptFieldKV exported[kMaxScriptFields]{};
    uint32_t count = 0u;
    int64_t val = 0;
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 1u && FindField(exported, count, 7u, val) && val == 15);

    // Runtime attempt to write tombstoned field 99 -> IncompatibleContent, out zeroed, field 7 untouched!
    in.simTick = 2u;
    in.secondaryPressed = true;
    CHECK(host.Step(in, out).Code() == ErrorCode::IncompatibleContent);
    CHECK(out.scoreDelta == 0);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 1u && FindField(exported, count, 7u, val) && val == 15);
    in.secondaryPressed = false;

    // ImportState with tombstoned or undeclared fieldId -> rejected, old fields untouched!
    const ScriptFieldKV badTomb[1] = {{99u, 1}};
    CHECK(host.ImportState(Span<const ScriptFieldKV>(badTomb, 1u)).Code() == ErrorCode::IncompatibleContent);
    const ScriptFieldKV badUnknown[1] = {{55u, 1}};
    CHECK(host.ImportState(Span<const ScriptFieldKV>(badUnknown, 1u)).Code() == ErrorCode::IncompatibleContent);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 1u && FindField(exported, count, 7u, val) && val == 15);

    // Isolated candidate rejection checks: syntax, policy override, global var, [init], unsafe, wrong on_step/on_reset sigs!
    static const char* const kBadCandidates[] = {
        "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(\n",
        "options gen2\noptions no_unsafe = false\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx : Runtime2DStepCtx) {}\n",
        "options gen2\nrequire nova_runtime2d\nvar g : int = 1\n[export]\ndef on_step(var ctx : Runtime2DStepCtx) {}\n",
        "options gen2\nrequire nova_runtime2d\n[init]\ndef bad() {}\n[export]\ndef on_step(var ctx : Runtime2DStepCtx) {}\n",
        "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx : Runtime2DStepCtx) { var x = 1; unsafe { var p = addr(x); *p = 2; } }\n",
        "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(x : int) {}\n",
        "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx : Runtime2DStepCtx) {}\n[export]\ndef on_reset(x : int) {}\n",
    };
    const uint32_t failsBefore = host.BindingFailureCount();
    for (uint32_t i = 0u; i < 7u; ++i) {
        Result<void> r = host.TryReload(StringView("bad.das"), StringView(kBadCandidates[i]));
        CHECK(r.IsErr());
        CHECK(host.CurrentVersion() == 1u && !host.HasPreparedReload());
    }
    CHECK(host.BindingFailureCount() == failsBefore + 7u);

    // Schema compatibility rejections on isolated candidate: exactTypeGuid i32->u32, tombstone reuse, tombstone drop, Save loss!
    ScriptFieldSchemaDesc badExact = schemaV1;
    badExact.fields[0].exactTypeGuid = 0x102u;
    CHECK(host.PrepareReloadWithSchema(StringView("v2.das"), StringView(kV2), badExact).Code() ==
          ErrorCode::IncompatibleContent);

    ScriptFieldSchemaDesc badReuseTomb = schemaV1;
    badReuseTomb.fieldCount = 2u;
    badReuseTomb.fields[1] = ScriptFieldDesc{99u, 0x101u, 0, ScriptFieldReadable | ScriptFieldWritable | ScriptFieldSave};
    CHECK(host.PrepareReloadWithSchema(StringView("v2.das"), StringView(kV2), badReuseTomb).Code() ==
          ErrorCode::IncompatibleContent);

    ScriptFieldSchemaDesc badDropTomb = schemaV1;
    badDropTomb.tombstoneCount = 0u;
    CHECK(host.PrepareReloadWithSchema(StringView("v2.das"), StringView(kV2), badDropTomb).Code() ==
          ErrorCode::IncompatibleContent);

    ScriptFieldSchemaDesc badLoseSave = schemaV1;
    badLoseSave.fields[0].flags = ScriptFieldReadable | ScriptFieldWritable | ScriptFieldObserve;
    CHECK(host.PrepareReloadWithSchema(StringView("v2.das"), StringView(kV2), badLoseSave).Code() ==
          ErrorCode::IncompatibleContent);

    // After ALL rejections, active V1 Context/Program still executes cleanly!
    in.simTick = 3u;
    CHECK(host.Step(in, out).IsOk());
    CHECK(out.scoreDelta == 10);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 1u && FindField(exported, count, 7u, val) && val == 25);

    // Two-phase PrepareReloadWithSchema -> V1 still active until CommitPreparedReload (or CancelPreparedReload)!
    ScriptFieldSchemaDesc schemaV2 = schemaV1;
    schemaV2.fieldCount = 2u;
    schemaV2.fields[1] = ScriptFieldDesc{10u, 0x101u, 77,
                                         ScriptFieldReadable | ScriptFieldWritable | ScriptFieldSave | ScriptFieldObserve};
    CHECK(host.PrepareReloadWithSchema(StringView("v2.das"), StringView(kV2), schemaV2).IsOk());
    CHECK(host.HasPreparedReload() && host.PreparedVersion() == 2u && host.CurrentVersion() == 1u);

    // The schema candidate has already captured field 7 = 25. No later write
    // can be acknowledged and then overwritten with that older value at commit.
    const uint64_t pendingGeneration = host.ProgramGeneration();
    const ScriptFieldKV update[] = {{7u, 12345}};
    CHECK(host.ImportState(Span<const ScriptFieldKV>(update, 1u)).Code() == ErrorCode::InvalidState);
    CHECK(host.ImportState(Span<const ScriptFieldKV>()).Code() == ErrorCode::InvalidState);
    CHECK(host.Step(in, out).Code() == ErrorCode::InvalidState && out.scoreDelta == 0);
    CHECK(host.Reset().Code() == ErrorCode::InvalidState);
    CHECK(host.BindFieldSchema(schemaV1).Code() == ErrorCode::InvalidState);
    CHECK(host.LoadSource(StringView("replace.das"), StringView(kV1)).Code() == ErrorCode::InvalidState);
    CHECK(host.Initialize(alloc).Code() == ErrorCode::InvalidState);
    CHECK(host.TryReload(StringView("nested.das"), StringView(kV1)).Code() == ErrorCode::InvalidState);
    CHECK(host.HasPreparedReload() && host.PreparedVersion() == 2u && host.CurrentVersion() == 1u);
    CHECK(host.ProgramGeneration() == pendingGeneration);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 1u && FindField(exported, count, 7u, val) && val == 25);

    // Cancel prepared candidate cleanly, then re-prepare and commit atomically!
    host.CancelPreparedReload();
    CHECK(!host.HasPreparedReload() && host.CurrentVersion() == 1u);
    CHECK(host.ImportState(Span<const ScriptFieldKV>(update, 1u)).IsOk());
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 1u && FindField(exported, count, 7u, val) && val == 12345);

    // Plain source replacement has no captured fields. The active program can still run.
    CHECK(host.PrepareReload(StringView("plain.das"), StringView(kV1)).IsOk());
    CHECK(host.LoadSource(StringView("replace.das"), StringView(kV2)).Code() == ErrorCode::InvalidState);
    CHECK(host.Step(in, out).IsOk() && out.scoreDelta == 10);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 1u && FindField(exported, count, 7u, val) && val == 12355);
    const ScriptFieldKV previous[] = {{7u, 25}};
    CHECK(host.ImportState(Span<const ScriptFieldKV>(previous, 1u)).IsOk());
    host.CancelPreparedReload();
    CHECK(host.ProgramGeneration() == pendingGeneration);

    CHECK(host.PrepareReloadWithSchema(StringView("v2.das"), StringView(kV2), schemaV2).IsOk());
    CHECK(host.ImportState(Span<const ScriptFieldKV>(update, 1u)).Code() == ErrorCode::InvalidState);
    CHECK(host.CommitPreparedReload().IsOk());
    CHECK(host.ProgramGeneration() == pendingGeneration + 1u);
    CHECK(!host.HasPreparedReload() && host.CurrentVersion() == 2u);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 2u && FindField(exported, count, 7u, val) && val == 25 &&
          FindField(exported, count, 10u, val) && val == 77);

    // First Step on V2 uses preserved field 7 (25) + default field 10 (77) + 20 = 122!
    in.simTick = 4u;
    CHECK(host.Step(in, out).IsOk());
    CHECK(out.scoreDelta == 20);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 2u && FindField(exported, count, 7u, val) && val == 122);

    // A reload cannot turn live writable state into an unrestorable snapshot.
    ScriptFieldSchemaDesc narrowed = schemaV2;
    narrowed.fields[0].flags &= ~ScriptFieldWritable;
    CHECK(host.PrepareReloadWithSchema(StringView("bad_ro.das"), StringView(kV2), narrowed).Code() ==
          ErrorCode::IncompatibleContent);
    CHECK(!host.HasPreparedReload() && host.CurrentVersion() == 2u);

    static constexpr const char* kV3 =
        "options gen2\n"
        "require nova_runtime2d\n"
        "[export]\n"
        "def on_step(var ctx : Runtime2DStepCtx) {\n"
        "    set_field(ctx, 7l, get_field(ctx, 7l, 0l) + get_field(ctx, 11l, 0l))\n"
        "    if (secondary_pressed(ctx)) { set_field(ctx, 11l, 100l) }\n"
        "}\n";
    ScriptFieldSchemaDesc schemaV3 = schemaV2;
    schemaV3.fieldCount = 3u;
    schemaV3.fields[2] = ScriptFieldDesc{11u, 0x101u, 9, ScriptFieldReadable | ScriptFieldObserve};
    CHECK(host.PrepareReloadWithSchema(StringView("v3.das"), StringView(kV3), schemaV3).IsOk());
    CHECK(host.CommitPreparedReload().IsOk() && host.CurrentVersion() == 3u);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 2u && FindField(exported, count, 7u, val) && val == 122);
    CHECK(host.ImportState(Span<const ScriptFieldKV>(exported, count)).IsOk());
    in.simTick = 5u;
    in.secondaryPressed = true;
    CHECK(host.Step(in, out).Code() == ErrorCode::IncompatibleContent);
    in.secondaryPressed = false;
    CHECK(host.Step(in, out).IsOk());
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 2u && FindField(exported, count, 7u, val) && val == 131);

    host.Shutdown();
    printf("PASS R2D-ISO cross_typeguid_rejected=1 bad_candidates=7 schema_guards=4 two_phase_v2=122\n");
    return true;
}

} // namespace

int main() {
    HeapAllocator heap;
    const bool ok = TestFieldCapacityAndTransactions(heap.Context()) &&
                    TestIsolatedCandidateAndFrozenSchema(heap.Context());
    const bool clean = heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                       heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u;
    printf("r2d_host_checks=%u active=%llu bytes=%llu clean=%d\n", g_checks,
           static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(heap.ActiveBytes()), clean ? 1 : 0);
    return (ok && clean) ? 0 : 1;
}

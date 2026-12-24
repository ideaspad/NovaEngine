#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wire07_schema_def.hpp"

namespace {

using namespace nova;
using namespace nova::wire07;

int EmitSchema(const Wire07SchemaOptions& options) noexcept {
    HeapAllocator heap{};
    const AllocatorContext alloc = MakeAllocatorContext(heap);
    {
        ClassDB db(alloc);
        const Result<TypeID> reg = RegisterWire07Schema(db, alloc, {}, options);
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

int GateCompatDropRequired() noexcept {
    HeapAllocator heap{};
    const AllocatorContext alloc = MakeAllocatorContext(heap);
    int exitCode = 1;
    {
        ClassDB baseline(alloc);
        ClassDB candidate(alloc);
        if (RegisterWire07Schema(baseline, alloc).IsErr()) {
            fprintf(stderr, "failed to register baseline ClassDB\n");
            return 1;
        }
        Wire07SchemaOptions dropped{};
        dropped.dropRequiredHp = true;
        if (RegisterWire07Schema(candidate, alloc, {}, dropped).IsErr()) {
            fprintf(stderr, "failed to register dropped candidate ClassDB\n");
            return 1;
        }
        const Result<void> compat = candidate.CheckCompatibilityWith(baseline);
        if (compat.IsErr()) {
            fprintf(stderr, "GATE_REJECTED code=%u source=%.*s message=%.*s\n",
                    static_cast<unsigned>(compat.Code()),
                    static_cast<int>(compat.GetError().sourceTag.Size()),
                    compat.GetError().sourceTag.Data() ? compat.GetError().sourceTag.Data() : "",
                    static_cast<int>(compat.GetError().message.Size()),
                    compat.GetError().message.Data() ? compat.GetError().message.Data() : "");
            exitCode = 2; // Build gate intentionally returns non-zero on removed required field.
        } else {
            fprintf(stderr, "GATE_ERROR: CheckCompatibilityWith unexpectedly allowed deleted required field\n");
            exitCode = 0;
        }
    }
    if (heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u) {
        fprintf(stderr, "gate leak: active=%llu bytes=%llu\n",
                static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()));
        return 3;
    }
    return exitCode;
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
            fprintf(stderr, "FAIL schema_tool self-test: %s\n", label);
        }
    };

    {
        ClassDB baseline(alloc);
        check(RegisterWire07Schema(baseline, alloc).IsOk(), "register baseline");

        // Identical candidate must pass compatibility check.
        ClassDB sameCandidate(alloc);
        check(RegisterWire07Schema(sameCandidate, alloc).IsOk(), "register identical candidate");
        check(sameCandidate.CheckCompatibilityWith(baseline).IsOk(), "identical candidate compatible");

        // Negative 1: delete required persisted field hp (1002).
        ClassDB dropHp(alloc);
        Wire07SchemaOptions optDropHp{};
        optDropHp.dropRequiredHp = true;
        check(RegisterWire07Schema(dropHp, alloc, {}, optDropHp).IsOk(), "register dropHp");
        const Result<void> rDropHp = dropHp.CheckCompatibilityWith(baseline);
        check(rDropHp.IsErr() && rDropHp.Code() == ErrorCode::IncompatibleContent, "reject deleted hp");

        // Negative 2: delete required persisted field score (1001).
        ClassDB dropScore(alloc);
        Wire07SchemaOptions optDropScore{};
        optDropScore.dropRequiredScore = true;
        check(RegisterWire07Schema(dropScore, alloc, {}, optDropScore).IsOk(), "register dropScore");
        const Result<void> rDropScore = dropScore.CheckCompatibilityWith(baseline);
        check(rDropScore.IsErr() && rDropScore.Code() == ErrorCode::IncompatibleContent, "reject deleted score");

        // Negative 3: strip Save flag from persisted field hp (1002).
        ClassDB dropSave(alloc);
        Wire07SchemaOptions optDropSave{};
        optDropSave.dropSaveFlagOnHp = true;
        check(RegisterWire07Schema(dropSave, alloc, {}, optDropSave).IsOk(), "register dropSave");
        const Result<void> rDropSave = dropSave.CheckCompatibilityWith(baseline);
        check(rDropSave.IsErr() && rDropSave.Code() == ErrorCode::IncompatibleContent, "reject lost Save flag");

        // Negative 4: retype hp (1002) from Int64 to Bool.
        ClassDB retypeHp(alloc);
        Wire07SchemaOptions optRetype{};
        optRetype.retypeHpToBool = true;
        check(RegisterWire07Schema(retypeHp, alloc, {}, optRetype).IsOk(), "register retypeHp");
        const Result<void> rRetype = retypeHp.CheckCompatibilityWith(baseline);
        check(rRetype.IsErr() && rRetype.Code() == ErrorCode::IncompatibleContent, "reject retyped hp");

        // Negative 5: same VariantType & byte width (i32 -> u32 via exactTypeGuid) on score (1001).
        ClassDB retypeI32U32(alloc);
        Wire07SchemaOptions optI32U32{};
        optI32U32.retypeScoreI32ToU32 = true;
        check(RegisterWire07Schema(retypeI32U32, alloc, {}, optI32U32).IsOk(), "register retypeScoreI32ToU32");
        CompatibilityIssue issueI32U32{};
        const Result<void> rI32U32 = retypeI32U32.CheckCompatibilityDetailed(baseline, issueI32U32);
        check(rI32U32.IsErr() && rI32U32.Code() == ErrorCode::IncompatibleContent &&
                  issueI32U32.kind == CompatibilityIssue::Kind::PropertyTypeChanged &&
                  issueI32U32.stableFieldId == kFieldIdScore,
              "reject same-width i32->u32 exactTypeGuid retype");

        // Negative 6: reuse tombstoned field ID (1099) across versions and within same type.
        {
            ClassDB inTypeReuse(alloc);
            Wire07SchemaOptions optInTypeReuse{};
            optInTypeReuse.reuseTombstoneId = true;
            const Result<TypeID> rInType = RegisterWire07Schema(inTypeReuse, alloc, {}, optInTypeReuse);
            check(rInType.IsErr() && rInType.Code() == ErrorCode::AlreadyExists,
                  "reject in-type tombstone reuse at registration");
        }
        {
            ClassDB crossVerReuse(alloc);
            Wire07SchemaOptions optCrossReuse{};
            optCrossReuse.dropTombstone = true;
            optCrossReuse.reuseTombstoneId = true;
            check(RegisterWire07Schema(crossVerReuse, alloc, {}, optCrossReuse).IsOk(), "register crossVerReuse");
            CompatibilityIssue issueReuse{};
            const Result<void> rCrossReuse = crossVerReuse.CheckCompatibilityDetailed(baseline, issueReuse);
            check(rCrossReuse.IsErr() && rCrossReuse.Code() == ErrorCode::IncompatibleContent &&
                      issueReuse.kind == CompatibilityIssue::Kind::TombstoneReused &&
                      issueReuse.stableFieldId == kFieldIdLegacyTombstone,
                  "reject baseline tombstone reuse");
        }
        {
            ClassDB dropTomb(alloc);
            Wire07SchemaOptions optDropTomb{};
            optDropTomb.dropTombstone = true;
            check(RegisterWire07Schema(dropTomb, alloc, {}, optDropTomb).IsOk(), "register dropTomb");
            CompatibilityIssue issueDropTomb{};
            const Result<void> rDropTomb = dropTomb.CheckCompatibilityDetailed(baseline, issueDropTomb);
            check(rDropTomb.IsErr() && rDropTomb.Code() == ErrorCode::IncompatibleContent &&
                      issueDropTomb.kind == CompatibilityIssue::Kind::TombstoneDropped &&
                      issueDropTomb.stableFieldId == kFieldIdLegacyTombstone,
                  "reject baseline tombstone drop");
        }

        // Negative 7: method signature break (ApplyAction delta Int64 -> Float64).
        {
            ClassDB brokenMethod(alloc);
            Wire07SchemaOptions optMethod{};
            optMethod.breakApplyActionSignature = true;
            check(RegisterWire07Schema(brokenMethod, alloc, {}, optMethod).IsOk(), "register brokenMethod");
            CompatibilityIssue issueMethod{};
            const Result<void> rMethod = brokenMethod.CheckCompatibilityDetailed(baseline, issueMethod);
            check(rMethod.IsErr() && rMethod.Code() == ErrorCode::IncompatibleContent &&
                      issueMethod.kind == CompatibilityIssue::Kind::MethodIncompatible &&
                      issueMethod.memberName == StringView("ApplyAction"),
                  "reject broken ApplyAction signature");
        }

        // Negative 8: registration-time guards (duplicate name, zero ID, Transient+Save conflict).
        {
            ClassDB dupNameDb(alloc);
            Wire07SchemaOptions optDup{};
            optDup.duplicatePropertyName = true;
            check(RegisterWire07Schema(dupNameDb, alloc, {}, optDup).Code() == ErrorCode::AlreadyExists,
                  "reject duplicate property name");

            ClassDB zeroIdDb(alloc);
            Wire07SchemaOptions optZero{};
            optZero.zeroFieldId = true;
            check(RegisterWire07Schema(zeroIdDb, alloc, {}, optZero).Code() == ErrorCode::InvalidArgument,
                  "reject zero stableFieldId");

            ClassDB tsConflictDb(alloc);
            Wire07SchemaOptions optTs{};
            optTs.transientSaveConflict = true;
            check(RegisterWire07Schema(tsConflictDb, alloc, {}, optTs).Code() == ErrorCode::InvalidArgument,
                  "reject Transient+Save conflict");
        }

        // Registration-order invariance: normal vs reversed registration MUST yield byte-identical schema & hash.
        ClassDB reordered(alloc);
        Wire07SchemaOptions optReordered{};
        optReordered.reverseRegistrationOrder = true;
        check(RegisterWire07Schema(reordered, alloc, {}, optReordered).IsOk(), "register reordered");
        const Result<String> jBase = baseline.ExportApiSchemaJson();
        const Result<String> jReordered = reordered.ExportApiSchemaJson();
        check(jBase.IsOk() && jReordered.IsOk() && jBase.Value().View() == jReordered.Value().View(),
              "reordered registration produces byte-identical ExportApiSchemaJson");
        const Result<uint64_t> h1 = baseline.ComputeSchemaHash();
        const Result<uint64_t> h2 = sameCandidate.ComputeSchemaHash();
        const Result<uint64_t> h3 = reordered.ComputeSchemaHash();
        check(h1.IsOk() && h2.IsOk() && h3.IsOk() && h1.Value() == h2.Value() && h1.Value() == h3.Value() &&
                  h1.Value() != 0u,
              "schema hash deterministic and registration-order invariant");
    }

    check(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u, "zero leaks");
    printf("WIRE07_SCHEMA_TOOL_SELFTEST checks=%u failures=%u leaks=%llu\n", checks, failures,
           static_cast<unsigned long long>(heap.ActiveCount()));
    return failures == 0u ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && strcmp(argv[1], "--emit-schema") == 0) {
        return EmitSchema({});
    }
    if (argc >= 2 && strcmp(argv[1], "--emit-schema-reordered") == 0) {
        Wire07SchemaOptions reordered{};
        reordered.reverseRegistrationOrder = true;
        return EmitSchema(reordered);
    }
    if (argc >= 2 && strcmp(argv[1], "--emit-dropped-schema") == 0) {
        Wire07SchemaOptions dropped{};
        dropped.dropRequiredHp = true;
        return EmitSchema(dropped);
    }
    if (argc >= 2 && strcmp(argv[1], "--emit-retyped-i32-u32-schema") == 0) {
        Wire07SchemaOptions retyped{};
        retyped.retypeScoreI32ToU32 = true;
        return EmitSchema(retyped);
    }
    if (argc >= 2 && strcmp(argv[1], "--emit-tombstone-reuse-schema") == 0) {
        Wire07SchemaOptions reused{};
        reused.dropTombstone = true;
        reused.reuseTombstoneId = true;
        return EmitSchema(reused);
    }
    if (argc >= 2 && strcmp(argv[1], "--emit-broken-method-schema") == 0) {
        Wire07SchemaOptions broken{};
        broken.breakApplyActionSignature = true;
        return EmitSchema(broken);
    }
    if (argc >= 2 && strcmp(argv[1], "--emit-wrong-layout-schema") == 0) {
        Wire07SchemaOptions badLayout{};
        badLayout.corruptTypeLayout = true;
        return EmitSchema(badLayout);
    }
    if (argc >= 2 && strcmp(argv[1], "--gate-compat-drop-required") == 0) {
        return GateCompatDropRequired();
    }
    if (argc >= 2 && strcmp(argv[1], "--self-test") == 0) {
        return RunSelfTest();
    }
    fprintf(stderr,
            "Usage: nova_wire07_schema_tool [--emit-schema | --emit-schema-reordered | "
            "--emit-dropped-schema | --emit-retyped-i32-u32-schema | "
            "--emit-tombstone-reuse-schema | --emit-broken-method-schema | "
            "--gate-compat-drop-required | --self-test]\n");
    return 1;
}

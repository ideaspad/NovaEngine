// C20-01 Static Nano AOT 16-field contract verification consumer (zero daScript, zero STL, zero exceptions).

#include "nano_contract_bridge.hpp"
#include "script_world_api.hpp"

#include <stdio.h>
#include <string.h>

namespace {

using namespace nova;
using namespace nova::runtime2d;
using namespace nova::c20_nano;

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

bool Run(AllocatorContext alloc) noexcept {
    NanoContractHost2D host;
    ScriptFieldKV exported[kMaxScriptFields]{};
    uint32_t count = 99u;
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).Code() == ErrorCode::InvalidState);
    CHECK(count == 0u);
    CHECK(host.Reset().Code() == ErrorCode::InvalidState);

    CHECK(host.Initialize(alloc).IsOk());
    CHECK(host.CurrentVersion() == 1u);

    // 1. Fill 16 items via static Nano AOT on_step.
    ScriptTickInput in{};
    ScriptTickOutput out{};
    in.simTick = 1u;
    CHECK(host.Step(in, out).IsOk());
    CHECK(out.scoreDelta == 16 && !out.requestLevelAdvance);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    int64_t val = 0;
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 101 &&
          FindField(exported, count, 16u, val) && val == 116);

    // 2. Full 16/16: overwrite existing 16th and 1st items succeeds.
    in.simTick = 2u;
    CHECK(host.Step(in, out).IsOk());
    CHECK(out.scoreDelta == 2);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 901 &&
          FindField(exported, count, 16u, val) && val == 916);

    // 3. Same step: mutate old key + add_score + request_next_level + 17th NEW key -> sentinel 17 intercepted!
    in.simTick = 3u;
    out.scoreDelta = 777;
    out.requestLevelAdvance = true;
    CHECK(host.Step(in, out).Code() == ErrorCode::OutOfCapacity);
    CHECK(out.scoreDelta == 0 && out.progressDelta == 0 && !out.requestLevelAdvance && !out.statusUpdated);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 901 &&
          FindField(exported, count, 16u, val) && val == 916);

    // 4. Recovery step advances cleanly once.
    in.simTick = 4u;
    CHECK(host.Step(in, out).IsOk());
    CHECK(out.scoreDelta == 5);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 902);

    // 5. ExportState last-item failure (15 slots for 16 fields) -> OutOfCapacity, outCount=0.
    ScriptFieldKV smallBuf[15]{};
    uint32_t smallCount = 99u;
    CHECK(host.ExportState(Span<ScriptFieldKV>(smallBuf, 15u), smallCount).Code() == ErrorCode::OutOfCapacity);
    CHECK(smallCount == 0u);

    // 6. ImportState 17 items & duplicate keys -> rejected, zero truncation, old 16 items untouched.
    ScriptFieldKV seventeen[17]{};
    for (uint32_t i = 0u; i < 17u; ++i) {
        seventeen[i] = ScriptFieldKV{200u + i, static_cast<int64_t>(i)};
    }
    CHECK(host.ImportState(Span<const ScriptFieldKV>(seventeen, 17u)).Code() == ErrorCode::OutOfCapacity);
    const ScriptFieldKV dupes[3] = {{1u, 11}, {2u, 22}, {1u, 33}};
    CHECK(host.ImportState(Span<const ScriptFieldKV>(dupes, 3u)).Code() == ErrorCode::AlreadyExists);
    CHECK(strstr(host.LastDiagnostic().Data(), "duplicate script fieldId") != nullptr);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 902);

    // 7. Reset overflow (levelId=900) & REC-02 reset panic (levelId=901) preserve old 16 items!
    CHECK(host.ResetWithLevel(900u).Code() == ErrorCode::OutOfCapacity);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 902);

    CHECK(host.ResetWithLevel(901u).Code() == ErrorCode::InvalidState);
    CHECK(strstr(host.LastDiagnostic().Data(), "nano_rec02_reset_boom") != nullptr);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 902);
    CHECK(host.ImportState(Span<const ScriptFieldKV>(exported, count)).IsOk());
    CHECK(strstr(host.LastDiagnostic().Data(), "nano_rec02_reset_boom") != nullptr);

    // 8. Dynamic reload rejected with UnsupportedPlatform; static program continues cleanly on next step!
    CHECK(host.TryReload(StringView("other.das"), StringView("options gen2")).Code() == ErrorCode::UnsupportedPlatform);
    CHECK(host.BindingFailureCount() == 1u && host.CurrentVersion() == 1u);

    in.simTick = 5u;
    CHECK(host.Step(in, out).IsOk());
    CHECK(out.scoreDelta == 3);
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 16u && FindField(exported, count, 1u, val) && val == 912);
    CHECK(strcmp(host.LastDiagnostic().Data(), "ok") == 0);

    // 9. Valid Reset succeeds.
    CHECK(host.Reset().IsOk());
    CHECK(host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsOk());
    CHECK(count == 1u && FindField(exported, count, 1u, val) && val == 42);

    host.Shutdown();

    // 10. CORE-08 wire codec round-trip & stage-time >UINT32_MAX rejection check (zero heap).
    {
        ScriptPresentationCmd comp{};
        comp.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
        comp.uuidHigh = 1u;
        comp.uuidLow = 42u;
        comp.flags = 2u;
        comp.keyB = UINT64_C(11) | (UINT64_C(22) << 32u);
        CHECK(!ValidatePresentationCommand(comp, 1u, 0u).HasError());
        uint8_t wire[kScriptPresentationCmdWireBytes]{};
        CHECK(EncodePresentationCmdLe(comp, wire, sizeof(wire), 0u));
        ScriptPresentationCmd decoded{};
        CHECK(DecodePresentationCmdLe(wire, sizeof(wire), 0u, decoded));
        CHECK(decoded.opcode == comp.opcode && decoded.flags == 2u &&
              decoded.uuidHigh == 1u && decoded.uuidLow == 42u && decoded.keyB == comp.keyB);

        ScriptPresentationCmd oob{};
        oob.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
        oob.targetLocalRef = 1u;
        oob.keyB = UINT64_C(0x100000001);
        CHECK(ValidatePresentationCommand(oob, 1u, 1u).HasError());

        // 11. CORE-27 lossless IEEE-754 f64 fixedDt contract check.
        static_assert(sizeof(ScriptStepInfo::fixedDt) == 8u, "ScriptStepInfo::fixedDt must remain 64-bit double");
        ScriptStepInfo dtInfo{};
        dtInfo.fixedDt = 1.0 / 60.0;
        CHECK(dtInfo.fixedDt == (1.0 / 60.0));
        CHECK(dtInfo.fixedDt != static_cast<double>(static_cast<float>(1.0 / 60.0)));
    }

    printf("PASS NANO-CONTRACT fill16=1 overwrite16=1 sentinel17_intercepted=1 import17_dup_rejected=1 export15_fail=1 reset_ov_rec02=1 reload_unsupported_continue=1\n");
    return true;
}

} // namespace

int main() {
    HeapAllocator heap;
    const bool ok = Run(heap.Context());
    const bool clean = heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                       heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u;
    printf("nano_contract_checks=%u active=%llu bytes=%llu clean=%d\n", g_checks,
           static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(heap.ActiveBytes()), clean ? 1 : 0);
    return (ok && clean) ? 0 : 1;
}

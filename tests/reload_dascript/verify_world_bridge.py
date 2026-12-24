"""Standalone G14 / WP-12 verifier: header closure, API parity, DasRuntimeLease & NanoAotScriptHost2D WorldCtx (Release + ASan/UBSan)."""
import argparse
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TEMPLATES = ROOT / "templates/web"
RUNTIME2D = ROOT / "engine/runtime_2d"
DAS_MODULE = ROOT / "engine/modules/dascript"
SCRIPTING = ROOT / "engine/scripting"
FIXTURES = ROOT / "tests/fixtures/p0_hud"


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(str(msg))


def discover_emscripten() -> tuple[Path, Path | None, Path | None]:
    # 1. Explicit env / .nova_toolchains
    nova_tc = Path.home() / ".nova_toolchains"
    candidates = []
    if os.environ.get("NOVA_TOOLCHAIN_ROOT"):
        tc = Path(os.environ["NOVA_TOOLCHAIN_ROOT"])
        candidates += [tc / "emsdk/install/emscripten", tc / "tools/emscripten"]
    candidates.append(nova_tc / "emsdk/install/emscripten")
    dotnet_base = Path(r"C:\Program Files\dotnet\packs")
    if dotnet_base.is_dir():
        for sdk in sorted(dotnet_base.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64/*/tools/emscripten"), reverse=True):
            candidates.append(sdk)
    for em_dir in candidates:
        cxx = em_dir / "em++.bat"
        if cxx.is_file():
            em_cfg = em_dir.parents[1] / ".emscripten"
            if not em_cfg.is_file():
                env_cfg = os.environ.get("EM_CONFIG", "").strip()
                em_cfg = Path(env_cfg) if env_cfg and Path(env_cfg).is_file() else None
            # Never pair an explicitly selected compiler with a different user SDK's sysroot.
            cache_seed = None
            explicit_seed = os.environ.get("NOVA_EM_CACHE_SEED")
            if explicit_seed:
                cache_seed = Path(explicit_seed).resolve()
                require((cache_seed / "sysroot_install.stamp").is_file() and (cache_seed / "sysroot").is_dir(),
                        f"Invalid NOVA_EM_CACHE_SEED: {cache_seed}")
            else:
                seeds = [em_dir / "cache"]
                if em_dir.parent.name == "install":
                    seeds.append(em_dir.parents[1] / "cache")
                cache_seed = next((seed for seed in seeds if (seed / "sysroot_install.stamp").is_file()), None)
            if cache_seed is None and "dotnet" in str(em_dir).lower():
                for c in sorted(dotnet_base.glob("Microsoft.NET.Runtime.Emscripten.*.Cache.win-x64/*/tools/emscripten/cache"), reverse=True):
                    if (c / "sysroot_install.stamp").is_file():
                        cache_seed = c
                        break
            return cxx, em_cfg if (em_cfg and em_cfg.is_file()) else None, cache_seed
    which_cxx = shutil.which("em++")
    require(bool(which_cxx), "em++ not found (check PATH, NOVA_TOOLCHAIN_ROOT, or ~/.nova_toolchains)")
    return Path(which_cxx), None, None


def run_cmd(label: str, cmd: list[str], env: dict[str, str], log_dir: Path, cwd: Path | None = None, timeout: int = 300) -> str:
    argv = [str(x) for x in cmd]
    if argv[0].lower().endswith((".bat", ".cmd")):
        argv = ["cmd.exe", "/c", *argv]
    print(f"[world-bridge] {label}", flush=True)
    proc = subprocess.run(argv, cwd=cwd or log_dir, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    (log_dir / f"{label}.log").write_bytes(proc.stdout)
    text = proc.stdout.decode("utf-8", errors="replace").replace("\r", "").strip()
    if proc.returncode != 0:
        raise RuntimeError(f"{label} failed (rc={proc.returncode}):\n{text[-4000:]}")
    return text


def check_dual_mode_api_parity() -> dict:
    bridge_txt = (RUNTIME2D / "script_bridge_das.cpp").read_text(encoding="utf-8")
    nano_txt = (TEMPLATES / "runtime2d_nano_aot_module.das").read_text(encoding="utf-8")
    fixture_txt = (FIXTURES / "p0_hud_world_rules.das").read_text(encoding="utf-8")

    # Extract all nova_runtime2d extern names registered in Interpreter bridge.
    interp_fns = set(re.findall(r'das::addExtern<[^>]+>\(\*this,\s*lib,\s*"([a-z0-9_]+)"', bridge_txt))
    nano_fns = set(re.findall(r"^\s*def\s+public\s+([a-z0-9_]+)\s*\(", nano_txt, re.M))
    missing_in_nano = sorted(interp_fns - nano_fns)
    missing_in_interp = sorted(nano_fns - interp_fns)
    require(not missing_in_nano, f"Functions in Interpreter missing from NanoAOT module: {missing_in_nano}")
    require(not missing_in_interp, f"Functions in NanoAOT module missing from Interpreter: {missing_in_interp}")

    # Verify all enum constants match 1:1.
    interp_consts = dict(re.findall(r'das::addConstant<int32_t>\(\*this,\s*"(SCRIPT_[A-Z0-9_]+)",\s*(\d+)\)', bridge_txt))
    nano_consts = dict(re.findall(r"^\s*let\s+public\s+(SCRIPT_[A-Z0-9_]+)\s*=\s*(\d+)\s*$", nano_txt, re.M))
    require(interp_consts == nano_consts and len(interp_consts) >= 16,
            f"Enum constant mismatch: interp={interp_consts} nano={nano_consts}")

    # Verify fixture script uses unified Runtime2DWorldCtx and real 5-group calls.
    for token in ("require nova_runtime2d", "Runtime2DWorldCtx", "queue_spawn_entity",
                  "stage_sprite_visual_by_uuid", "stage_camera_request", "stage_vfx_event",
                  "write_field_i64", "stage_ui_bind_i32", "stage_ui_push_window",
                  "stage_locale_switch", "request_level_switch"):
        require(token in fixture_txt, f"p0_hud_world_rules.das missing {token}")

    # Verify Wave 11 spatial query & camera feel bindings exist in BOTH Interpreter and NanoAOT.
    for w11_fn in ("world_query_count_in_rect", "world_query_count_in_radius", "world_find_nearest_entity",
                   "camera_add_trauma", "camera_set_world_bounds", "camera_set_pixel_snap", "camera_reset_shake"):
        require(w11_fn in interp_fns and w11_fn in nano_fns, f"Wave 11 gameplay API missing: {w11_fn}")

    # Verify Wave 12 hitstop, time-scale, haptics & input buffer/combo bindings exist in BOTH Interpreter and NanoAOT.
    for w12_fn in ("gameplay_trigger_hitstop", "gameplay_set_time_scale", "haptics_pulse",
                   "input_consume_buffered", "input_has_combo_match"):
        require(w12_fn in interp_fns and w12_fn in nano_fns, f"Wave 12 feel/input API missing: {w12_fn}")

    # Both backends can agree on a value while writing to the wrong RML field.
    hud = (FIXTURES / "default_hud.rml").read_text(encoding="utf-8")
    fields = set(re.findall(r"{{\s*(\w+)\s*}}", hud))
    reset, step = fixture_txt.split("def on_step(", 1)
    bindings = r'stage_ui_bind_(?:i32|text)\(world,\s*"hud",\s*"(\w+)"'
    require('data-model="hud"' in hud and fields and set(re.findall(bindings, reset)) == fields,
            "on_reset must initialize the fields of the P0 HUD")
    require(set(re.findall(bindings, step)) <= fields and
            'stage_ui_bind_i32(world, "hud", "score_text", int(score))' in step,
            "on_step must publish the score to the P0 HUD field")
    return {"functionCount": len(interp_fns), "constantCount": len(interp_consts)}


def render_nano_host_templates(gen_dir: Path, world_mode: bool) -> tuple[Path, Path]:
    hpp_tmpl = (TEMPLATES / "runtime2d_nano_aot_host.hpp.tmpl").read_text(encoding="utf-8")
    cpp_tmpl = (TEMPLATES / "runtime2d_nano_aot_host.cpp.tmpl").read_text(encoding="utf-8")
    subs = {
        "{{AOT_PROGRAM_ID}}": "world_bridge_test_v1" if world_mode else "legacy_bridge_test_v1",
        "{{API_SCHEMA_SHA256}}": "1" * 64,
        "{{AOT_PROGRAM_HASH}}": "2" * 64,
        "{{FROZEN_LOCALE_KEYS_INIT}}": '"title.hero","missing",' if world_mode else "",
        "{{FROZEN_LOCALE_BUFFER_BYTES}}": "27" if world_mode else "1",
    }
    for k, v in subs.items():
        hpp_tmpl = hpp_tmpl.replace(k, v)
        cpp_tmpl = cpp_tmpl.replace(k, v)
    hpp_out = gen_dir / "runtime2d_nano_aot_host.hpp"
    cpp_out = gen_dir / "runtime2d_nano_aot_host.cpp"
    hpp_out.write_text(hpp_tmpl, encoding="utf-8")
    cpp_out.write_text(cpp_tmpl, encoding="utf-8")
    return hpp_out, cpp_out


SYNTHETIC_INVOCATION_STATE = r"""
// Model a rootless Nano context. Every invocation dirties both heaps and the
// scratch state, including the path that exits via longjmp. A missed cleanup
// must fail before another invocation can hide it, or on final destruction.
struct InvocationState {
    struct Scratch {
        uint32_t bytes = 0;
        uint32_t bytesAllocated() const noexcept { return bytes; }
        bool empty() const noexcept { return bytes == 0u; }
        void reset() noexcept { bytes = 0; }
    };
    Scratch stack, regular, strings;
    Scratch* heap = &regular;
    Scratch* stringHeap = &strings;
    void* stringDisposeQue = nullptr;
    bool tempStringBusy = false;
    bool tempStringWanted = false;
    bool persistent = false;
    uint32_t insideContext = 0;
    uint32_t getTotalVariables() const noexcept { return 0; }
    uint32_t getGlobalSize() const noexcept { return 0; }
    uint32_t getSharedSize() const noexcept { return 0; }
    bool pendingRestart = false;
    void restart() noexcept { pendingRestart = false; }

    void CheckClean() const noexcept {
        if (pendingRestart || !stack.empty() || !regular.empty() || !strings.empty() ||
            stringDisposeQue || tempStringBusy || tempStringWanted) {
            abort();
        }
    }
    void BeginCall() noexcept {
        CheckClean();
        pendingRestart = true;
        stack.bytes = regular.bytes = strings.bytes = 1u;
        stringDisposeQue = this;
        tempStringBusy = tempStringWanted = true;
    }
    ~InvocationState() noexcept { CheckClean(); }
};
"""


SYNTHETIC_WORLD_AOT_HEADER = r"""#pragma once
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

namespace das {
using DasNanoPrintFn = void (*)(const char*);
inline void das_nano_set_print(DasNanoPrintFn) noexcept {}

namespace nova_runtime2d {

struct WorldActionState {
    uint64_t actionId = 0;
    float x = 0.0f;
    float y = 0.0f;
    int32_t held = 0;
    int32_t justPressed = 0;
    int32_t justReleased = 0;
    int32_t buffered = 0;
};

struct WorldPointerState {
    uint64_t pointerId = 0;
    float logicalX = 0.0f;
    float logicalY = 0.0f;
    float worldX = 0.0f;
    float worldY = 0.0f;
    float wheelDeltaX = 0.0f;
    float wheelDeltaY = 0.0f;
    int32_t primaryDown = 0;
    int32_t primaryJustPressed = 0;
    int32_t secondaryDown = 0;
    int32_t secondaryJustPressed = 0;
    int32_t middleDown = 0;
    int32_t hovered = 0;
    int32_t isTouch = 0;
    int32_t active = 0;
};

struct WorldUiActionEvent {
    uint64_t sequence = 0;
    uint32_t actionId = 0;
    const char* windowId = "";
    const char* actionName = "";
    const char* sourceId = "";
    const char* argUtf8 = "";
};

struct WorldEntitySnapshot {
    uint64_t uuidHigh = 0;
    uint64_t uuidLow = 0;
    uint64_t parentUuidHigh = 0;
    uint64_t parentUuidLow = 0;
    uint32_t kind = 0;
    uint32_t flags = 0;
    float localX = 0.0f;
    float localY = 0.0f;
    float localRotation = 0.0f;
    float localScaleX = 1.0f;
    float localScaleY = 1.0f;
    float worldX = 0.0f;
    float worldY = 0.0f;
    float worldRotation = 0.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    int32_t hp = 0;
    int32_t alive = 0;
    int64_t custom0 = 0;
    int64_t custom1 = 0;
    int64_t custom2 = 0;
    int64_t custom3 = 0;
    float aabbHalfX = 0.0f;
    float aabbHalfY = 0.0f;
};

struct WorldSpawnCmd {
    uint64_t uuidHigh = 0, uuidLow = 0, parentHigh = 0, parentLow = 0;
    uint32_t kind = 0, flags = 0;
    float x = 0, y = 0, rotation = 0, scaleX = 1, scaleY = 1, width = 0, height = 0;
    int32_t hp = 0;
};
struct WorldDestroyCmd { uint64_t uuidHigh = 0, uuidLow = 0; };
struct WorldParentCmd { uint64_t childHigh = 0, childLow = 0, parentHigh = 0, parentLow = 0; };
struct WorldTransformCmd { uint64_t uuidHigh = 0, uuidLow = 0; float x = 0, y = 0, rotation = 0, scaleX = 1, scaleY = 1; };
struct WorldPropsCmd {
    uint64_t uuidHigh = 0, uuidLow = 0;
    uint32_t kind = 0, flags = 0;
    float vx = 0, vy = 0, width = 0, height = 0;
    int32_t hp = 0;
    int64_t custom0 = 0, custom1 = 0, custom2 = 0, custom3 = 0;
};
struct WorldSpriteCmd {
    uint64_t uuidHigh = 0, uuidLow = 0, textureAssetId = 0;
    uint32_t atlasTileIndex = 0;
    float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
    int32_t useExplicitUv = 0;
    uint32_t colorRgba = 0;
    int32_t shape = 0, blend = 0, sampler = 0;
    float cornerRadius = 0;
    uint32_t materialSlotId = 0;
    float zOrder = 0;
    int32_t sortLayer = 0, visible = 1;
};
struct WorldCameraCmd {
    float x = 0, y = 0, zoom = 1, rotation = 0;
    int32_t setPosition = 0, setZoom = 0, setRotation = 0, snapImmediate = 0;
    int32_t feelKind = 0;
    uint32_t feelU32A = 0, feelU32B = 0;
};
struct WorldVfxCmd {
    uint64_t effectAssetId = 0, attachHigh = 0, attachLow = 0;
    float x = 0, y = 0, dirX = 0, dirY = 0;
    uint32_t burstCount = 0, tintRgba = 0;
    float scale = 1;
};
struct WorldFieldWriteCmd {
    uint64_t typeGuid = 0, fieldId = 0;
    uint32_t kind = 0;
    int64_t i64Val = 0;
    double f64Val = 0;
    int32_t boolVal = 0;
};
struct WorldUiBindCmd {
    uint32_t kind = 0;
    const char* modelName = "";
    const char* fieldName = "";
    int32_t i32Val = 0;
    float f32Val = 0;
    int32_t boolVal = 0;
    const char* textVal = "";
};
struct WorldUiWindowCmd {
    int32_t kind = 0, layerMode = 0;
    const char* windowId = "";
    const char* rmlAsset = "";
    const char* styleAsset = "";
    const char* defaultFocusId = "";
    const char* backdropId = "";
    int32_t handleBack = 1, closeOnBackdrop = 0;
};
struct WorldLifecycleCmd {
    int32_t kind = 0;
    uint32_t targetLevelId = 0;
    const char* targetSceneName = "";
    int32_t pauseState = 0;
};

struct Runtime2DWorldCtx {
    uint64_t worldKey = 0, simTick = 0;
    double fixedDt = 0;
    uint32_t levelId = 0, scriptVersion = 0;
    int32_t isResetPhase = 0, paused = 0;
    uint32_t viewportWidth = 0, viewportHeight = 0;
    float dpr = 1.0f;

    uint64_t rngState = 0, rngInc = 1;
    uint32_t rngStepsConsumed = 0;

    uint64_t keyBits[8]{};
    WorldActionState actions[64]{};
    uint32_t actionCount = 0;
    WorldPointerState pointers[16]{};
    uint32_t pointerCount = 0;
    WorldUiActionEvent uiEvents[32]{};
    uint32_t uiEventCount = 0;

    WorldEntitySnapshot entities[512]{};
    uint32_t entityCount = 0, entityCapacity = 0;

    uint64_t scriptTypeGuid = 0;
    uint64_t fieldIds[16]{};
    uint32_t fieldKinds[16]{};
    int64_t fieldI64[16]{};
    double fieldF64[16]{};
    int32_t fieldBool[16]{};
    uint32_t fieldCount = 0;

    const char* activeLocaleTag = "";
    const char* locKeys[256]{};
    const char* locValues[256]{};
    uint32_t locCount = 0;

    uint32_t opKinds[2048]{};
    uint32_t opIndices[2048]{};
    uint32_t opCount = 0;
    int32_t cmdOverflow = 0;
    int32_t hasPendingLifecycle = 0;
    int32_t errorLatched = 0;
    uint32_t faultCode = 0;
    const char* faultMessage = "";

    WorldSpawnCmd spawns[512]{};
    uint32_t spawnCount = 0;
    WorldDestroyCmd destroys[512]{};
    uint32_t destroyCount = 0;
    WorldParentCmd parents[256]{};
    uint32_t parentCount = 0;
    WorldTransformCmd transforms[512]{};
    uint32_t transformCount = 0;
    WorldPropsCmd props[512]{};
    uint32_t propCount = 0;
    WorldSpriteCmd sprites[512]{};
    uint32_t spriteCount = 0;
    WorldCameraCmd cameras[16]{};
    uint32_t cameraCount = 0;
    WorldVfxCmd vfxEvents[64]{};
    uint32_t vfxCount = 0;
    WorldFieldWriteCmd fieldWrites[64]{};
    uint32_t fieldWriteCount = 0;
    WorldUiBindCmd uiBinds[64]{};
    uint32_t uiBindCount = 0;
    WorldUiWindowCmd uiWindows[16]{};
    uint32_t uiWindowCount = 0;
    const char* localeSwitches[8]{};
    uint32_t localeSwitchCount = 0;
    WorldLifecycleCmd lifecycleCmds[8]{};
    uint32_t lifecycleCmdCount = 0;

    uint32_t bufferedActionIds[64]{};
    uint32_t bufferedActionCount = 0;
    uint32_t consumedBufferedIds[64]{};
    uint32_t consumedBufferedCount = 0;
    uint32_t comboMatchIds[16]{};
    uint32_t comboMatchCount = 0;
};

} // namespace nova_runtime2d

""" + SYNTHETIC_INVOCATION_STATE + r"""
struct StandaloneContext : InvocationState {
    jmp_buf* throwBuf = nullptr;
    const char* exception = nullptr;
    char textScratch[128]{};

    static void RecordOp(nova_runtime2d::Runtime2DWorldCtx& w, uint32_t kind, uint32_t idx) noexcept {
        w.opKinds[w.opCount] = kind;
        w.opIndices[w.opCount] = idx;
        ++w.opCount;
    }

    static uint32_t StepPcg32(nova_runtime2d::Runtime2DWorldCtx& w) noexcept {
        const uint64_t oldState = w.rngState;
        w.rngState = w.rngState * UINT64_C(6364136223846793005) + w.rngInc;
        ++w.rngStepsConsumed;
        const uint32_t xorshifted = static_cast<uint32_t>(((oldState >> 18u) ^ oldState) >> 27u);
        const uint32_t rot = static_cast<uint32_t>(oldState >> 59u);
        return (xorshifted >> rot) | (xorshifted << ((32u - rot) & 31u));
    }

    static void WriteFieldMirror(nova_runtime2d::Runtime2DWorldCtx& w, uint64_t fid, uint32_t kind,
                                 int64_t iv, double fv, int32_t bv) noexcept {
        int32_t slot = -1;
        for (uint32_t i = 0u; i < w.fieldCount && i < 16u; ++i) {
            if (w.fieldIds[i] == fid) {
                slot = static_cast<int32_t>(i);
                break;
            }
        }
        if (slot < 0 && w.fieldCount < 16u) {
            slot = static_cast<int32_t>(w.fieldCount++);
            w.fieldIds[slot] = fid;
        }
        if (slot >= 0) {
            w.fieldKinds[slot] = kind;
            w.fieldI64[slot] = iv;
            w.fieldF64[slot] = fv;
            w.fieldBool[slot] = bv;
        }
        const uint32_t idx = w.fieldWriteCount++;
        w.fieldWrites[idx] = {w.scriptTypeGuid, fid, kind, iv, fv, bv};
        RecordOp(w, 9u, idx);
    }

    void on_reset(nova_runtime2d::Runtime2DWorldCtx& w) noexcept {
        BeginCall();
        if (w.locCount != 2u || !w.locKeys[0] || strcmp(w.locKeys[0], "title.hero") != 0 ||
            !w.locValues[0] || strcmp(w.locValues[0], "Launch") != 0) {
            w.errorLatched = 1;
            w.faultCode = 4u;
            w.faultMessage = "locale reset snapshot mismatch";
            return;
        }
        WriteFieldMirror(w, 10u, 0u, 100, 0.0, 0);
        WriteFieldMirror(w, 11u, 1u, 0, 1.5, 0);
        WriteFieldMirror(w, 12u, 2u, 0, 0.0, 1);
    }

    void on_step(nova_runtime2d::Runtime2DWorldCtx& w) noexcept {
        BeginCall();
        if (w.simTick == 1u) {
            // Mode 1: Exercise all 5 core primitive groups + 256 entities + W3C keys + PCG32 lockstep.
            const bool keyP = (w.keyBits[80u >> 6u] & (UINT64_C(1) << (80u & 63u))) != 0u;
            const bool keyShift = (w.keyBits[160u >> 6u] & (UINT64_C(1) << (160u & 63u))) != 0u;
            const bool mouseL = (w.keyBits[256u >> 6u] & (UINT64_C(1) << (256u & 63u))) != 0u;
            const bool touchP = (w.keyBits[272u >> 6u] & (UINT64_C(1) << (272u & 63u))) != 0u;
            if (!keyP || !keyShift || !mouseL || !touchP || w.actionCount < 2u || w.pointerCount != 1u || w.entityCount != 256u) {
                w.errorLatched = 1;
                w.faultCode = 4u;
                w.faultMessage = "group 1/2 snapshot mismatch";
                return;
            }
            const uint32_t r0 = StepPcg32(w);
            const uint32_t r1 = StepPcg32(w);

            // Spawn, destroy, parent, radians transform, props.
            w.spawns[0] = {1u, 9001u, 1u, 1u, 3u, 0u, 10.0f, 20.0f, 0.25f, 1.0f, 1.0f, 16.0f, 16.0f, 50};
            w.spawnCount = 1u;
            RecordOp(w, 1u, 0u);
            w.destroys[0] = {1u, 256u};
            w.destroyCount = 1u;
            RecordOp(w, 2u, 0u);
            w.parents[0] = {1u, 2u, 1u, 1u};
            w.parentCount = 1u;
            RecordOp(w, 3u, 0u);
            w.transforms[0] = {1u, 1u, 5.0f, 6.0f, 1.5707963f, 1.0f, 1.0f};
            w.transformCount = 1u;
            RecordOp(w, 4u, 0u);
            w.props[0] = {1u, 1u, 1u, 7u, 1.0f, 2.0f, 32.0f, 32.0f, 99, 1, 2, 3, 4};
            w.propCount = 1u;
            RecordOp(w, 5u, 0u);

            // Group 3: SDF rect + Additive + Nearest + Camera + VFX.
            w.sprites[0] = {1u, 1u, 77u, 0u, 0, 0, 1, 1, 0, 0xFF8844FFu, 1, 2, 1, 6.0f, 2u, 0.5f, 3, 1};
            w.spriteCount = 1u;
            RecordOp(w, 6u, 0u);
            w.cameras[0] = {12.0f, -8.0f, 1.25f, 0.1f, 1, 1, 1, 0};
            w.cameraCount = 1u;
            RecordOp(w, 7u, 0u);
            w.vfxEvents[0] = {88u, 1u, 1u, 10.0f, 20.0f, 1.0f, 0.0f, 12u, 0xFFFFFFFFu, 1.0f};
            w.vfxCount = 1u;
            RecordOp(w, 8u, 0u);

            // Group 4: Typed persistent fields + UI binds + WindowStack + Locale.
            const int64_t nextScore = w.fieldI64[0] + static_cast<int64_t>(w.entityCount);
            const double nextF64 = w.fieldF64[1] + 0.75;
            WriteFieldMirror(w, 10u, 0u, nextScore, 0.0, 0);
            WriteFieldMirror(w, 11u, 1u, 0, nextF64, 0);
            WriteFieldMirror(w, 12u, 2u, 0, 0.0, 0);
            WriteFieldMirror(w, 13u, 0u, static_cast<int64_t>(r0 ^ r1), 0.0, 0);

            w.uiBinds[0] = {0u, "hud", "score", static_cast<int32_t>(nextScore), 0.0f, 0, ""};
            w.uiBinds[1] = {1u, "hud", "ratio", 0, static_cast<float>(nextF64), 0, ""};
            w.uiBinds[2] = {2u, "hud", "active", 0, 0.0f, 0, ""};
            textScratch[0] = '\0';
            if (w.uiEventCount > 0u) {
                const char* win = w.uiEvents[0].windowId ? w.uiEvents[0].windowId : "";
                const char* act = w.uiEvents[0].actionName ? w.uiEvents[0].actionName : "";
                const char* arg = w.uiEvents[0].argUtf8 ? w.uiEvents[0].argUtf8 : "";
                size_t p = 0u;
                auto append = [&](const char* s) {
                    while (*s && p + 1u < sizeof(textScratch)) { textScratch[p++] = *s++; }
                };
                append(win); append(":"); append(act); append(":"); append(arg);
                textScratch[p] = '\0';
            }
            w.uiBinds[3] = {3u, "hud", "event_text", 0, 0.0f, 0, textScratch};
            w.uiBindCount = 4u;
            RecordOp(w, 10u, 0u);
            RecordOp(w, 10u, 1u);
            RecordOp(w, 10u, 2u);
            RecordOp(w, 10u, 3u);

            w.uiWindows[0] = {0, 1, "pause_menu", "ui/pause.rml", "ui/pause.rcss", "resume_btn", "pause_backdrop", 1, 0};
            w.uiWindowCount = 1u;
            RecordOp(w, 11u, 0u);

            w.localeSwitches[0] = "zh-Hans";
            w.localeSwitchCount = 1u;
            RecordOp(w, 12u, 0u);

            // Group 5: Lifecycle level switch.
            w.lifecycleCmds[0] = {1, 2u, "sector_02", 0};
            w.lifecycleCmdCount = 1u;
            w.hasPendingLifecycle = 1;
            RecordOp(w, 13u, 0u);
        } else if (w.simTick == 2u) {
            // Mode 2: Mutate field + spawn + request_level_switch, then PANIC via longjmp!
            StepPcg32(w);
            WriteFieldMirror(w, 10u, 0u, 99999, 0.0, 0);
            w.spawns[0] = {1u, 9999u, 0u, 0u, 1u, 0u, 0, 0, 0, 1, 1, 10, 10, 1};
            w.spawnCount = 1u;
            RecordOp(w, 1u, 0u);
            w.lifecycleCmds[0] = {1, 99u, "corrupt", 0};
            w.lifecycleCmdCount = 1u;
            RecordOp(w, 13u, 0u);
            exception = "synthetic_nano_panic_after_mutation";
            if (throwBuf != nullptr) {
                longjmp(*throwBuf, 1);
            }
        } else if (w.simTick == 3u) {
            // Mode 3: Simulate NanoAOT read fault latch (undeclared actionId -> NotFound).
            w.spawns[0] = {1u, 8888u, 0u, 0u, 1u, 0u, 0, 0, 0, 1, 1, 10, 10, 1};
            w.spawnCount = 1u;
            RecordOp(w, 1u, 0u);
            w.errorLatched = 1;
            w.faultCode = 3u;
            w.faultMessage = "undeclared actionId";
        } else if (w.simTick == 4u) {
            // Mode 4: Recovery tick verifying persisted fields survived panic/faults.
            WriteFieldMirror(w, 10u, 0u, w.fieldI64[0] + 1, 0.0, 0);
        } else if (w.simTick == 5u) {
            WriteFieldMirror(w, 10u, 0u, w.fieldI64[0] + 1, 0.0, 0);
            WriteFieldMirror(w, 11u, 1u, 0, w.fieldF64[1] + 0.75, 0);
        } else if (w.simTick == 6u) {
            if (w.locCount != 2u || !w.locKeys[1] || strcmp(w.locKeys[1], "missing") != 0 ||
                !w.locValues[1] || w.locValues[1][0] != '\0' ||
                !w.activeLocaleTag || strcmp(w.activeLocaleTag, "zh-Hans") != 0) {
                w.errorLatched = 1;
                w.faultCode = 4u;
                w.faultMessage = "locale step snapshot mismatch";
                return;
            }
            w.uiBinds[0] = {3u, "hud", "title", 0, 0.0f, 0, w.locValues[0]};
            w.uiBindCount = 1u;
            RecordOp(w, 10u, 0u);
        } else if (w.simTick == 7u) {
            for (uint32_t i = 0; i < w.uiEventCount; ++i) {
                const auto& ev = w.uiEvents[i];
                char source[32], argument[32];
                snprintf(source, sizeof(source), "btn_%u", i);
                snprintf(argument, sizeof(argument), "\xe4\xba\x8b\xe4\xbb\xb6%u", i);
                if (ev.sequence != 77u + i || ev.actionId != 123u + i ||
                    !ev.windowId || strcmp(ev.windowId, "hud") ||
                    !ev.actionName || strcmp(ev.actionName, "ui_action") ||
                    !ev.sourceId || strcmp(ev.sourceId, source) ||
                    !ev.argUtf8 || strcmp(ev.argUtf8, argument)) {
                    w.errorLatched = 1;
                    w.faultCode = 4u;
                    w.faultMessage = "UI event order or payload changed";
                    return;
                }
            }
            w.uiBinds[0] = {0u, "hud", "count", static_cast<int32_t>(w.uiEventCount), 0.0f, 0, ""};
            w.uiBindCount = 1u;
            RecordOp(w, 10u, 0u);
        } else if (w.simTick == 8u) {
            // Mode 8: Wave 11 Camera2D feel replay + entity aabbHalf population verification.
            if (w.entityCount == 0u || w.entities[0].aabbHalfX < 11.9f || w.entities[0].aabbHalfY < 11.9f) {
                w.errorLatched = 1;
                w.faultCode = 4u;
                w.faultMessage = "entity aabbHalf not populated";
                return;
            }
            w.cameras[0] = {0.4f, 0.0f, 1.0f, 0.0f, 0, 0, 0, 0, 1};
            w.cameras[1] = {-50.0f, -25.0f, 250.0f, 175.0f, 0, 0, 0, 0, 2};
            w.cameras[2] = {32.0f, 0.0f, 1.0f, 0.0f, 0, 0, 0, 0, 3};
            w.cameras[3] = {0.0f, 0.0f, 1.0f, 0.0f, 0, 0, 0, 0, 4};
            w.cameraCount = 4u;
            RecordOp(w, 7u, 0u);
            RecordOp(w, 7u, 1u);
            RecordOp(w, 7u, 2u);
            RecordOp(w, 7u, 3u);
        } else if (w.simTick == 9u) {
            // Mode 9: Forged negative trauma must fail closed during host replay.
            w.cameras[0] = {-0.5f, 0.0f, 1.0f, 0.0f, 0, 0, 0, 0, 1};
            w.cameraCount = 1u;
            RecordOp(w, 7u, 0u);
        } else if (w.simTick == 10u) {
            // Mode 10: Forged inverted world bounds must fail closed during host replay.
            w.cameras[0] = {100.0f, 0.0f, 50.0f, 100.0f, 0, 0, 0, 0, 2};
            w.cameraCount = 1u;
            RecordOp(w, 7u, 0u);
        } else if (w.simTick == 11u) {
            // Mode 11: Wave 12 positive hitstop, time-scale, haptics, buffered consume & combo match verification.
            if (w.comboMatchCount != 1u || w.comboMatchIds[0] != 77u ||
                w.bufferedActionCount != 1u || w.bufferedActionIds[0] != 10u) {
                w.errorLatched = 1;
                w.faultCode = 4u;
                w.faultMessage = "w12 input snapshot mismatch";
                return;
            }
            w.bufferedActionIds[0] = 0u;
            w.consumedBufferedIds[0] = 10u;
            w.consumedBufferedCount = 1u;
            w.cameras[0] = {0.125f, 0.0f, 1.0f, 0.0f, 0, 0, 0, 0, 5, 0u, 0u};
            w.cameras[1] = {0.5f, 0.0f, 1.0f, 0.0f, 0, 0, 0, 0, 6, 0u, 0u};
            w.cameras[2] = {0.8f, 0.4f, 1.0f, 0.0f, 0, 0, 0, 0, 7, 1u, 150u};
            w.cameraCount = 3u;
            RecordOp(w, 7u, 0u);
            RecordOp(w, 7u, 1u);
            RecordOp(w, 7u, 2u);
        } else if (w.simTick == 12u) {
            // Mode 12: Forged out-of-range hitstop (> 4.0f) must fail closed.
            w.cameras[0] = {5.0f, 0.0f, 1.0f, 0.0f, 0, 0, 0, 0, 5, 0u, 0u};
            w.cameraCount = 1u;
            RecordOp(w, 7u, 0u);
        } else if (w.simTick == 13u) {
            // Mode 13: Forged out-of-range time scale (> 4.0f) must fail closed.
            w.cameras[0] = {4.5f, 0.0f, 1.0f, 0.0f, 0, 0, 0, 0, 6, 0u, 0u};
            w.cameraCount = 1u;
            RecordOp(w, 7u, 0u);
        } else if (w.simTick == 14u) {
            // Mode 14: Forged haptics padIndex >= 4 must fail closed.
            w.cameras[0] = {0.5f, 0.5f, 1.0f, 0.0f, 0, 0, 0, 0, 7, 4u, 100u};
            w.cameraCount = 1u;
            RecordOp(w, 7u, 0u);
        } else if (w.simTick == 15u) {
            // Mode 15: Forged negative haptics motor must fail closed.
            w.cameras[0] = {-0.25f, 0.5f, 1.0f, 0.0f, 0, 0, 0, 0, 7, 0u, 100u};
            w.cameraCount = 1u;
            RecordOp(w, 7u, 0u);
        } else if (w.simTick == 16u) {
            // Mode 16: Forged consumedBufferedCount overflow must fail closed.
            w.consumedBufferedCount = 65u;
        }
    }
};

} // namespace das
"""

SYNTHETIC_LEGACY_AOT_HEADER = r"""#pragma once
#include <setjmp.h>
#include <stdlib.h>
#include <stdint.h>

namespace das {
using DasNanoPrintFn = void (*)(const char*);
inline void das_nano_set_print(DasNanoPrintFn) noexcept {}

namespace nova_runtime2d {
struct Runtime2DStepCtx {
    uint64_t simTick = 0;
    float moveX = 0, moveY = 0;
    int32_t jumpPressed = 0, primaryPressed = 0, secondaryPressed = 0, uiActionClicked = 0;
    uint32_t levelId = 0;
    int32_t scoreDelta = 0;
    float progressDelta = 0, speedMultiplier = 1.0f;
    int32_t requestLevelAdvance = 0, statusUpdated = 0;
    const char* statusText = "";
    uint64_t fieldIds[16]{};
    int64_t fieldValues[16]{};
    uint32_t fieldCount = 0;
    uint64_t defaultIds[16]{};
    int64_t defaultValues[16]{};
    uint32_t defaultCount = 0;
};
} // namespace nova_runtime2d

""" + SYNTHETIC_INVOCATION_STATE + r"""
struct StandaloneContext : InvocationState {
    jmp_buf* throwBuf = nullptr;
    const char* exception = nullptr;
    void on_reset(nova_runtime2d::Runtime2DStepCtx& ctx) noexcept { ctx.fieldCount = 0u; }
    void on_step(nova_runtime2d::Runtime2DStepCtx& ctx) noexcept { ctx.scoreDelta = 1; }
};
} // namespace das
"""


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=Path(tempfile.gettempdir()) / "nova-g14-world-bridge")
    args = parser.parse_args()
    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), f"output must be out-of-tree: {out}")
    out.mkdir(parents=True, exist_ok=True)

    # 1. Dual-mode API parity audit (Interpreter bridge vs NanoAOT .das module + P0 HUD fixture).
    parity = check_dual_mode_api_parity()
    print(f"PASS API-PARITY functions={parity['functionCount']} constants={parity['constantCount']}", flush=True)

    # 2. ADR-0012 / STL static scan on all G14 modified C++ files & templates.
    scan = runpy.run_path(str(ROOT / "scripts/check_docs.py"))["cpp_violations"]
    own_files = [
        DAS_MODULE / "dascript_diagnostics.hpp",
        DAS_MODULE / "dascript_runtime_lease.hpp",
        DAS_MODULE / "dascript_language.hpp",
        DAS_MODULE / "reload/dascript_reload.hpp",
        RUNTIME2D / "script_host_2d.hpp",
        SCRIPTING / "reload/reload_session.cpp",
        HERE / "test_world_bridge_contract.cpp",
        HERE / "mock_script_world.hpp",
    ]
    for p in own_files:
        rel = p.relative_to(ROOT).as_posix()
        issues = list(scan(rel, p.read_text(encoding="utf-8")))
        require(not issues, f"ADR-0012 violation in {rel}: {issues}")
    print(f"PASS ADR-0012-SCAN files={len(own_files)}", flush=True)

    # 3. Discover Emscripten + Node.
    cxx, em_cfg, cache_seed = discover_emscripten()
    node = shutil.which("node")
    require(bool(node), "node not found on PATH")

    rel_cache = out / "em_cache_rel"
    san_cache = out / "em_cache_san"
    for cdir in (rel_cache, san_cache):
        cdir.mkdir(parents=True, exist_ok=True)
        if cache_seed is not None and not (cdir / "sysroot_install.stamp").is_file():
            shutil.copytree(cache_seed / "sysroot", cdir / "sysroot", dirs_exist_ok=True)
            shutil.copyfile(cache_seed / "sysroot_install.stamp", cdir / "sysroot_install.stamp")

    base_env = os.environ.copy()
    base_env["PYTHONDONTWRITEBYTECODE"] = "1"
    base_env["TMP"] = str(out)
    base_env["TEMP"] = str(out)
    base_env["TMPDIR"] = str(out)
    base_env.pop("EM_FROZEN_CACHE", None)
    if em_cfg is not None:
        base_env["EM_CONFIG"] = str(em_cfg)
    # Locate python for dotnet Emscripten SDK if sibling python pack exists.
    if "dotnet" in str(cxx).lower() and not base_env.get("EMSDK_PYTHON"):
        py = shutil.which("python")
        if py:
            base_env["EMSDK_PYTHON"] = py

    rel_env = dict(base_env, EM_CACHE=str(rel_cache))
    san_env = dict(base_env, EM_CACHE=str(san_cache))

    # 4. Standalone -H -fsyntax-only header closure checks across all G14 public headers.
    world_gen = out / "gen_world"
    legacy_gen = out / "gen_legacy"
    world_gen.mkdir(parents=True, exist_ok=True)
    legacy_gen.mkdir(parents=True, exist_ok=True)
    for gen, source in ((world_gen, SYNTHETIC_WORLD_AOT_HEADER), (legacy_gen, SYNTHETIC_LEGACY_AOT_HEADER)):
        (gen / "daScript").mkdir(exist_ok=True)
        (gen / "daScript/nano_print.h").write_text("#define DAS_ENABLE_EXCEPTIONS 0\n", encoding="utf-8")
        (gen / "nova_project_rules.das.h").write_text(
            source + "\nnamespace das::ctx_nova_project_rules { using Standalone = das::StandaloneContext; }\n",
            encoding="utf-8")
    render_nano_host_templates(world_gen, world_mode=True)
    render_nano_host_templates(legacy_gen, world_mode=False)

    header_checks = [
        ("dascript_diagnostics.hpp", DAS_MODULE / "dascript_diagnostics.hpp", [DAS_MODULE, ROOT / "engine/foundation"]),
        ("dascript_runtime_lease.hpp", DAS_MODULE / "dascript_runtime_lease.hpp", [DAS_MODULE, ROOT / "engine/foundation"]),
        ("dascript_language.hpp", DAS_MODULE / "dascript_language.hpp",
         [DAS_MODULE, SCRIPTING, ROOT / "engine/foundation", ROOT / "engine/scene", ROOT / "engine/kernel/core",
          ROOT / "engine/kernel/jobs", ROOT / "engine/platform/core"]),
        ("dascript_reload.hpp", DAS_MODULE / "reload/dascript_reload.hpp",
         [DAS_MODULE / "reload", SCRIPTING / "reload", ROOT / "engine/foundation", ROOT / "engine/reflection"]),
        ("script_host_2d.hpp", RUNTIME2D / "script_host_2d.hpp", [RUNTIME2D, ROOT / "engine/foundation"]),
        ("script_world_api.hpp", RUNTIME2D / "script_world_api.hpp", [RUNTIME2D, ROOT / "engine/foundation"]),
        ("runtime2d_nano_aot_host.hpp", world_gen / "runtime2d_nano_aot_host.hpp",
         [world_gen, RUNTIME2D, ROOT / "engine/foundation"]),
        ("aot_bridge.hpp", ROOT / "tests/dascript_aot/aot_bridge.hpp", [ROOT / "tests/dascript_aot"]),
        ("e2e_script_host.hpp", ROOT / "tests/e2e_script_ui/e2e_script_host.hpp",
         [ROOT / "tests/e2e_script_ui", ROOT / "engine/foundation"]),
        ("nano_contract_bridge.hpp", HERE / "nano_contract_bridge.hpp", [HERE, RUNTIME2D, ROOT / "engine/foundation"]),
        ("mock_script_world.hpp", HERE / "mock_script_world.hpp", [HERE, RUNTIME2D, ROOT / "engine/foundation"]),
    ]
    runtime_deps = [ROOT / "engine/input", ROOT / "engine/camera/2d", ROOT / "engine/rendering/rhi"]
    for label, hdr, incs in header_checks:
        probe = out / f"hdr_{hdr.stem}.cpp"
        probe.write_text(f'#include "{hdr.as_posix()}"\n', encoding="utf-8")
        inc_flags = [f"-I{p.as_posix()}" for p in incs + (runtime_deps if RUNTIME2D in incs else [])]
        trace = run_cmd(
            f"hdr_{hdr.stem}",
            [str(cxx), "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
             *inc_flags, "-H", "-fsyntax-only", str(probe)],
            rel_env,
            out,
        )
        # Clang also prints the probe's own engine/modules/dascript/*.hpp header.
        # Only Nova's public headers may use that directory name without triggering a leak.
        entries = re.findall(r"^\.+ (.+)$", trace, re.M)
        require(entries, f"{label} did not produce a header trace")
        for entry in entries:
            path = Path(os.path.normpath(entry))
            low = path.as_posix().lower()
            if path not in (DAS_MODULE / "dascript_diagnostics.hpp", DAS_MODULE / "dascript_runtime_lease.hpp",
                            DAS_MODULE / "dascript_language.hpp", DAS_MODULE / "reload/dascript_reload.hpp"):
                require("/dascript/" not in low and "dascript-886801f9" not in low,
                        f"{label} leaked daScript header {path}")
            require(path.name.lower() not in ("intrin.h", "windows.h"), f"{label} leaked platform header {path}")
    print(f"PASS HEADERS count={len(header_checks)}", flush=True)

    # 5. Compile-verify Legacy-only NanoAOT host template (proves C++20 IsCompleteType pruning works when Runtime2DWorldCtx is absent!).
    common_inc = [
        *(f"-I{p.as_posix()}" for p in runtime_deps),
        f"-I{(ROOT / 'engine/foundation').as_posix()}",
        f"-I{RUNTIME2D.as_posix()}",
        f"-I{DAS_MODULE.as_posix()}",
    ]
    run_cmd(
        "compile_legacy_nano_host",
        [str(cxx), "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
         f"-I{legacy_gen.as_posix()}", *common_inc, "-c", str(legacy_gen / "runtime2d_nano_aot_host.cpp"),
         "-o", str(out / "legacy_nano_host.o")],
        rel_env,
        out,
    )
    print("PASS LEGACY-NANO-PRUNING compiled=1", flush=True)

    # 6. Build & run test_world_bridge_contract.cpp + rendered WorldCtx NanoAotScriptHost2D in Release & ASan/UBSan!
    sources = [
        str(ROOT / "engine/foundation/nova_foundation.cpp"),
        str(world_gen / "runtime2d_nano_aot_host.cpp"),
        str(HERE / "test_world_bridge_contract.cpp"),
    ]
    results = {}
    for mode, env, extra in (
        ("release", rel_env, ["-O2"]),
        ("asan_ubsan", san_env, ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]),
    ):
        exe = out / f"world_bridge_{mode}.js"
        run_cmd(
            f"build_{mode}",
            [str(cxx), "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
             *extra, f"-I{world_gen.as_posix()}", *common_inc, *sources,
             "-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0", "-sEXIT_RUNTIME=1",
             "-sALLOW_MEMORY_GROWTH=1", "-sSTACK_SIZE=262144", "-sSUPPORT_LONGJMP=wasm", "-o", str(exe)],
            env,
            out,
        )
        run1 = run_cmd(f"run_{mode}_1", [node, str(exe)], env, out)
        run2 = run_cmd(f"run_{mode}_2", [node, str(exe)], env, out)
        require(run1 == run2, f"{mode}: non-deterministic repeat output")
        for marker in (
            "PASS DAS-LEASE refcount_0_1_3_0=1 mod_dedup=1 reinit_epoch=1",
            "PASS WORLD-BRIDGE-NANO entities=256 groups=5 pcg32_lockstep=1 panic_rollback=1 fault_parity=1 reload_rejected_continue=1 identity_gate=1",
            "active=0 bytes=0 clean=1",
        ):
            require(marker in run1, f"{mode}: missing marker {marker}\n{run1}")
        print(f"PASS {mode.upper()}:\n{run1}", flush=True)
        results[mode] = run1.splitlines()

    # 7. Also build & run engine/scripting/tests/test_capacity.cpp (Release) to verify scripting core untouched/clean.
    emcc = cxx.with_name("emcc.bat" if cxx.suffix.lower() == ".bat" else "emcc")
    ext_dir = ROOT / "engine/extension"
    ext_objs = []
    for c_name in ("nova_extension.c", "mock_c99_lang.c"):
        obj = out / f"{Path(c_name).stem}.o"
        run_cmd(
            f"build_{Path(c_name).stem}",
            [str(emcc), "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic",
             f"-I{ext_dir.as_posix()}", "-c", str(ext_dir / c_name), "-o", str(obj)],
            rel_env,
            out,
        )
        ext_objs.append(str(obj))
    script_exe = out / "scripting_capacity.js"
    run_cmd(
        "build_scripting_capacity",
        [str(cxx), "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
         f"-I{(ROOT / 'engine/foundation').as_posix()}",
         f"-I{(ROOT / 'engine/scene').as_posix()}",
         f"-I{(ROOT / 'engine/kernel/core').as_posix()}",
         f"-I{(ROOT / 'engine/kernel/jobs').as_posix()}",
         f"-I{(ROOT / 'engine/platform/core').as_posix()}",
         f"-I{ext_dir.as_posix()}",
         f"-I{SCRIPTING.as_posix()}",
         str(ROOT / "engine/foundation/nova_foundation.cpp"),
         str(ROOT / "engine/scene/world/entity.cpp"),
         str(ROOT / "engine/scene/world/world.cpp"),
         str(ROOT / "engine/scene/world/world_sync.cpp"),
         str(ROOT / "engine/scene/hierarchy/hierarchy.cpp"),
         str(SCRIPTING / "scripting.cpp"),
         str(SCRIPTING / "mock_language.cpp"),
         str(SCRIPTING / "tests/test_capacity.cpp"),
         *ext_objs,
         "-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0", "-sEXIT_RUNTIME=1",
         "-sALLOW_MEMORY_GROWTH=1", "-o", str(script_exe)],
        rel_env,
        out,
    )
    cap_out = run_cmd("run_scripting_capacity", [node, str(script_exe)], rel_env, out)
    require("FAIL" not in cap_out, f"scripting capacity failed:\n{cap_out}")
    print(f"PASS SCRIPTING-CAPACITY:\n{cap_out}", flush=True)

    summary = {
        "result": "PASS",
        "apiParity": parity,
        "headersChecked": len(header_checks),
        "legacyNanoPruningCompiled": True,
        "runs": results,
        "scriptingCapacity": cap_out.splitlines(),
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

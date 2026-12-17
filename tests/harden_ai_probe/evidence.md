# AI Probe 6-Primitive Isolation, Determinism & Leak Scan Hardening Evidence

> 2026-12-15 离线二维范围调整。NaN 变换故障使用 Scene 作为错误来源。下文为调整前记录，当前改动尚未重新构建。

- **Scope**: `tests/harden_ai_probe/` only (zero edits outside this directory; `engine/ai_probe/` untouched).
- **Deliverables**:
  - `tests/harden_ai_probe/CMakeLists.txt` — standalone dual-target CMake project (`native_x64`, `wasm32`, `wasm32_ubsan`).
  - `tests/harden_ai_probe/test_harden_ai_probe.cpp` — 10-group zero-STL C++20 property/isolation/recovery runner (`1540` C++ assertions).
  - `tests/harden_ai_probe/harden_schema.cpp` — `ClassDB` extended schema exporter with 1 public (`score`) + 4 private non-exported canary fields (`private_canary`, `internal_token`, `secret_seed`, `debug_backdoor`).
  - `tests/harden_ai_probe/shipping_probe.cpp` — `NOVA_SHIPPING=1` runtime & link-isolation verifier.
  - `tests/harden_ai_probe/verify.py` — reproducible end-to-end verifier supporting `--output <dir>` out-of-tree isolation.
- **Temporary Output Root**: `C:/AA/.temp/NovaEngine/unit-harden-20/`

## 1. Build, Toolchain & ADR-0012 Purity Gate

- **Environment**: Windows x64 (`g++` 15.1.0, MinGW w64devkit), Emscripten `em++` 3.1.41 (`wasm32`), `node` v26.8.1, `Python` 3.11.0, `CMake` + `Ninja`.
- **Compile Options (verified via `compile_commands.json` on all 6 own TUs)**:
  - `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off` (`-O2` on Release; `-fsanitize=undefined -fno-sanitize-recover=all` on `wasm32_ubsan`).
- **ADR-0012 STL Purity**:
  - Static regex scan across all 8 C++ files (`tests/harden_ai_probe/` + `engine/ai_probe/`): **0 violations**.
  - `nm -C libnova_ai_probe.a` (native x64): **0 STL symbols**.
  - `python scripts/check_docs.py`: **exit 0** (0 STL or doc violations).
- **Shipping & Link-Map Isolation**:
  - Negative compile check (`-DNOVA_SHIPPING=1 -fsyntax-only` referencing `nova::probe::LocalProbe`): rejected on both `native` and `wasm`.
  - `harden_ai_probe_shipping` links zero `libnova_ai_probe.a` symbols (`harden_ai_probe_shipping.map` audited) and passes `SHIPPING_GATE ok checks=3 leaks=0` on all 3 targets.
  - Link maps for all targets contain zero forbidden graphics/window/UI libs (`vulkan`, `opengl32`, `glfw`, `SDL2`, `libnova_rhi`, `libnova_ui`, etc.).
  - Native Release PE imports: strictly `kernel32.dll`, `msvcrt.dll`.
  - WASM Release imports: strictly within `{abort, exit, __handle_stack_overflow, emscripten_memcpy_big, emscripten_resize_heap, fd_write, fd_close, fd_seek}`.

## 2. Dual-Target & UBSan Execution Matrix

Reproducible command:

```text
python -B tests/harden_ai_probe/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-20
```

| Target | Checks | Failures | Foundation Leaks (`ActiveCount`/`ActiveBytes`) | `overall_hash` | `schema_sha256` (prefix) | Runtime |
| --- | ---: | ---: | --- | --- | --- | ---: |
| `native_x64` (Release) | 1540 | 0 | `0 / 0` (`ACTIVE count=0 bytes=0`) | `b05949ea303ed0e7` | `bdc70d7b5f1924af` | 0.094s |
| `wasm32` (Release) | 1540 | 0 | `0 / 0` (`ACTIVE count=0 bytes=0`) | `b05949ea303ed0e7` | `bdc70d7b5f1924af` | 3.578s |
| `wasm32_ubsan` (`-fsanitize=undefined`) | 1540 | 0 | `0 / 0` (`ACTIVE count=0 bytes=0`) | `b05949ea303ed0e7` | `bdc70d7b5f1924af` | 1.625s |

Total checks reported by `verify.py`: **1578** (`1540` C++ + `38` Python), **0 failures**, **0 leaks**.

### Per-Group Deterministic Fingerprints (Bit-Identical Across All 3 Targets)

| Group | Hash | Coverage Focus |
| --- | --- | --- |
| `session_isolation` | `cdd161cf611d31dd` | Unopened probe rejection (10 methods), `Negotiate`/`Open` gates, double `Open`, request ID monotonicity across resets, stale session/epoch non-mutation of `m_last`, all 8 capability bits (`0`, stripped `Dom`/`Capture` with live providers, high-bit masking) |
| `reentrancy_isolation` | `8936d48ef5ed437b` | Hostile `Presentation::Query`, `Readback::Submit`/`Poll`/`Cancel`, and `IScriptLanguage::Prepare`/`Invoke` re-entering all 11 probe entrypoints under `Guard(m_busy)` — 100% rejected, `m_last` unpoisoned, `m_busy` cleanly released |
| `compile_check_fuzz` | `ed700040c6ef5200` | Zero side-effect guarantee, batch bounds (`0`, `4`, `5`), duplicate paths, file size (`0`, `4096`, `4097`), embedded NUL in all 4 file types, 16 path-traversal/overlong-path rejections, closed-grammar bounds for `.das`/`.rml`/`.rcss`/`.json`, custom `ScriptDiagnostic` line/column/detail propagation |
| `determinism_stepping` | `e4b0f8db4815249c` | Tick bounds (`0`, `600`, `601`), `expectedFixedDt` guard (`0`, negative, `1/30`, `1/120`, `+1e-9`, `NaN`, `±Inf`), chunk-invariance (`60x1 == 6x10 == 1x60`), 6 edge seeds (`0..UINT64_MAX`) replay & divergence, hash sensitivity |
| `input_isolation` | `543abbf2ec855bcc` | Empty batch, 65-event atomic reject, mixed valid+invalid batch all-or-nothing atomicity, exact 64-slot fill + 65th reject + slot reclamation (>104 lifetime events), unsorted/same-tick scheduling, DOM hit-test exact inclusive/exclusive/visibility/clickable edges, `ResetWithSeed` queue cancellation |
| `inspect_json_dom` | `48a5747ceadf71c2` | Null honesty (`uiDom`, `drawCalls`, `cpuFrameMs`, etc.), destroyed player, JSON escaping (`"`, `\`, `\n`, `\r`, `\t`, `0x01`, `0x1f`), `overflowElements` edge cases including `INT32_MAX - 1 + 10` int64 wrap safety; Python `json.loads()` roundtrip verified |
| `capture_timeout_recovery` | `eb58a06770a19791` | Headless `UnsupportedPlatform`, width bounds (`0`, `4097`), overlapping capture, `Submit` failure recovery, exact 120-poll boundary + poll #121 timeout (`Cancel` + `Canceled` + recovery), `DeviceLost` epoch bump recovery, 9 identity/corrupt-pixel rejections + recovery, `ResetWithSeed` and `~LocalProbe()` auto-`Cancel`, multi-block zlib PNG (`256x65`, `66625B` raw > `65535B`) CRC32+zlib+pixel-exact oracle match (`sha256=a8131973d2fe1a27...`) |
| `hotreload_recovery` | `3ec906d312b95e10` | Paused tick-0 commit non-advancement, overlapping pending patch, invalid `CommitBoundary` tickets preserving staged patch, wrong baseline, non-script 3-file patch (`migrated=0`), 4-file atomic patch preserving score, player destroyed before commit, commit-time `ScriptGroup::Load` failure rollback & recovery, `ResetWithSeed` baseline restoration |
| `error_classification_and_recovery` | `22aa81263a4e3f5b` | Real built-in `RuleLanguage` `INT32_MAX` overflow (`factor=999, delta=100`, 21,497th hit -> `capacityOverflows=1`, `ErrorCode::Overflow`), custom language fault injection across all 4 `StepReport` error counters (`nanDetections`, `capacityOverflows`, `scriptExceptions`, `assertionFailures`), partial-step hash preservation, failed-timeline lockout (`Step/Inspect/Inject/Capture/HotReload/CommitBoundary` rejected, `CompileCheck` allowed), full `ResetWithSeed` recovery |
| `oom_fault_injection` | `8def74273cfcb7df` | `FaultInjectingAllocator` sweeping allocation failure points across `Open`, `InspectSceneJson`, `CompleteFrame` (PNG), and `ResetWithSeed` — every OOM cleanly recovers and leaves `0` active allocations/bytes |

## 3. `DAS_GAME_API` Determinism, Leak Scan & Process Timeout Recovery

- **Schema & API Determinism**:
  - `harden_ai_probe_schema` emitted byte-identical `api_schema.json` across `native_x64`, `wasm32`, and `wasm32_ubsan` (`sha256=bdc70d7b5f1924af048b0683e31329f4d6fdb9096fd785478aacfab48deafe42`).
  - `tests/blind/generate_api.generate()` is byte-deterministic (`sha256=30a2bf180deddb06...`), verified against C++ extern prototypes in `engine/modules/dascript/dascript_language.cpp`, exposes `score (field 7, int)`, and excludes all 4 private fields (`private_canary`, `internal_token`, `secret_seed`, `debug_backdoor`).
  - `tools/binding_generator/generate.py` (`generate_all()`) is byte-deterministic (`sha256=bddd4fff261bc54f...`) with zero STL types or host paths in generated `DAS_GAME_API.md`.
- **Adversarial Leak Scan (`leak_scan_report.json`)**:
  - Clean public packet (`brief.md` + `DAS_GAME_API.md`): **0 flags**.
  - Deliberate negative corpus: **11/11 caught** (`private_canary`, `internal_token`, oracle canary, sealed state hash, `sealed/` relative path, host absolute path, verbatim reference script, comment/whitespace-obfuscated reference script, forbidden `unsafe`/`require fio` primitive, unexpected extra file, Bearer token marker).
- **Subprocess Timeout & Crash Recovery**:
  - Hanging candidate process cleanly terminated on 0.5s wall-clock timeout (`0.718s` elapsed, `TimeoutExpired` caught).
  - Crashing candidate process (`exit=139`, truncated `SNAP {broken` stdout) cleanly rejected as malformed infrastructure error.
  - Immediate follow-up `harden_ai_probe_runner` run recovered with identical `overall_hash=b05949ea303ed0e7` and `leaks=0`.

## 4. Behavioral Observations & Known Boundaries

- **Observation on `LocalProbe::Destroy` under `FailedTick()`**: In `engine/ai_probe/ai_probe.cpp`, `LocalProbe::Destroy()` gates on `Check(r, Reset)` (line 416), and `Check()` explicitly allows `cap == Reset || cap == Compile` when `world->time.FailedTick()` is set (line 399). Consequently, `Destroy` can execute on a failed timeline (though double-destroy still fails with `InvalidHandle` and all simulation/inspection primitives remain locked until `ResetWithSeed`). Recorded without modifying protected engine source.
- **Native Sanitizer Gap**: MinGW `w64devkit` ships without `libubsan`/`libasan`; undefined behavior sanitization is actively verified via Emscripten `wasm32_ubsan` (`-fsanitize=undefined -fno-sanitize-recover=all`).

# TASK-005-11 Verification Evidence (End-to-End Authoring & Headless QA CLI)

## 2026-12-15 · 审计后复测

QA CLI 回归 13/13。软件表面标记为 `software_offscreen`，无图形输出时标记为 `none`。显式请求 GPU 而没有提供真实后端时返回不可用，不能作为实际截帧。[PROBE-08](../../specs/005-m4/work.md) 仍需正式玩家的真实帧与状态互证。本轮验证 CLI 和 C++ 语法，未复跑完整双端 QA 驱动。

独立运行 `python -B tools/project_builder/nova_build.py export --project tests/authoring/fixture_project --target windows --profile release-2d-minigame-static --compile-native --out <仓外目录>`。原作者夹具固定乘数 10 被烘焙成 `scoreStep=10`，启动检查 8 步得 20 分。该交付物采用终端静态玩法，不证明通用 VM 已接入。日志见[本轮复测](../../reports/2d-repair.md)。

> Historical run before the 2D scope change. Counts, digests and link maps require a fresh run before accepting the current build.


- **Task**: `TASK-005-11` (`FR-005-11` / `TEST-005-11`)
- **Work Items**: `QA-01`, `QA-02`, `QA-03`
- **Date**: `2026-12-15`
- **Authoritative Spec**: [docs/ai-probe.md](../../docs/ai-probe.md), [specs/005-m4/spec.md](../../specs/005-m4/spec.md), [specs/005-m4/plan.md](../../specs/005-m4/plan.md), [specs/005-m4/work.md](../../specs/005-m4/work.md)
- **Out-of-Repo Artifacts**: `C:/AA/.temp/NovaEngine/TASK-005-11/qa-20261215/`

## 1. Environment & Tool Versions

- **Host OS**: Windows x64 (`pwsh`)
- **Native Compiler**: `g++.EXE (GCC) 15.1.0` (`F:/w64devkit/bin`)
- **WASM Compiler**: `emcc (Emscripten gcc/clang-like replacement + linker emulating GNU ld) 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` (`F:/emsdk/upstream/emscripten`)
- **Node Runtime**: `v26.8.1`
- **Build System**: `cmake version 3.27.0-rc4`, `ninja 1.13.1`
- **Python**: `Python 3.11.0`

## 2. Commands Executed

```sh
python -B tests/authoring/verify.py --output C:/AA/.temp/NovaEngine/TASK-005-11/qa-20261215
python -B -m unittest tools/qa_cli/test_qa_cli.py -v
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

## 3. Delivered Scope

- **`tools/qa_cli/`** (local parameterized CLI; zero `shell=True`):
  - `nova_qa.py`: CLI subcommands `build`, `compile-check`, `run`, `replay`, `session-qa02`, `export-failure`, `capture-frame`, `inspect-scene`
  - `qa_core/runner.py`: parameterized `subprocess.run(..., shell=False)`, linker `.map` auditor, native PE DLL import auditor, WASM import auditor, structural RGBA8 PNG validator (signature, chunk CRCs, `IHDR`, zlib `IDAT` scanline check, `IEND`)
  - `qa_core/pipeline.py`: `QA-01` staged build & atomic publication (`tools/asset_baker/baker.py` + `tools/project_builder/nova_build.py` + dual-target `nova_qa_runner` build & link/import audit)
  - `qa_core/session.py`: `QA-01` repeatable dual-target replay, `QA-02` locale switch + transactional hot-reload + restart + archival, `QA-03` structured failure injection, deterministic `failure-report.json` export & `--report` replay
  - `test_qa_cli.py`: 8 Python unit tests (AST zero-`shell=True` audit, link-map rejection of graphics/RHI/window/UI libs, PNG validation, negative build publication guards, headless pixel non-fabrication guards)
- **`tests/authoring/`** (strict zero-STL C++20 dual-target headless QA runner & fixed 2D fixture):
  - `CMakeLists.txt`, `qa_runner.cpp`, `qa_reload_bridge.hpp`, `qa_reload_bridge.cpp`, `qa_purity_probe.cpp`
  - Integrates real headless NovaEngine libraries ONLY: `nova_ai_probe`, `nova_script_reload`, `nova_localization`, `nova_animation`, `nova_save`, `nova_vfx` (CPU-only) (zero graphics/Vulkan/OpenGL/WebGL/RHI/Renderer2D/UI/window libraries)
  - `fixture_project/`: fixed 2D authoring project (`nova.project.json`, `assets/level1.json`, `assets_src/*` + `.meta` sidecars, `scripts/game.das`, `scripts/game_upgrade.das`, `scripts/game_broken.das`, `ui/hud.rml`, `ui/hud.rcss`, `locales/en-US.csv`, `locales/zh-CN.csv`, `locales/zh-CN_broken.csv`, `inputs/replay.json`)
  - `verify.py`, `evidence.md`

## 4. Verification Results (`41/41 PASS`, `0` Failures, `leaks=0`)

### 4.1 Zero-STL, Link Map & Binary Import Purity

- **Static STL Audit**: `tests/authoring/*.{hpp,cpp}` (`4` files, `0` violations); `nm -C libnova_qa_reload_bridge.a` confirmed zero STL container symbols.
- **Compile Flags**: verified `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off` across all 3 authoring translation units (`qa_runner.cpp`, `qa_reload_bridge.cpp`, `qa_purity_probe.cpp`).
- **Link Maps (Native & WASM)**: both linked ONLY headless Nova libraries (`libnova_ai_probe.a`, `libnova_animation.a`, `libnova_camera_2d.a`, `libnova_input.a`, `libnova_jobs.a`, `libnova_localization.a`, `libnova_qa_reload_bridge.a`, `libnova_reflection.a`, `libnova_save.a`, `libnova_scene.a`, `libnova_script_reload.a`, `libnova_scripting.a`, `libnova_vfx.a`) with **ZERO** `libnova_rhi.a`, `libnova_renderer_2d.a`, `libnova_render_core.a`, `libnova_ui.a`, `libnova_platform_core.a`, Vulkan, OpenGL, Win32 GUI, or window libraries.
- **Native PE Imports (`objdump -p`)**: strictly `["kernel32.dll", "msvcrt.dll"]` ONLY.
- **WASM Module Imports**: strictly `env` + `wasi_snapshot_preview1` (`__handle_stack_overflow`, `abort`, `emscripten_memcpy_big`, `emscripten_resize_heap`, `fd_close`, `fd_seek`, `fd_write`).
- **Purity Probe**: `NOVA_QA_PURITY ok leaks=0` on both Native Windows x64 and Emscripten wasm32/Node.

### 4.2 Acceptance Matrix (`QA-01..03`)

| Work Item | Verification Performed | Outcome |
| --- | --- | --- |
| `QA-01` | Clean local `nova_qa.py build` (`baker.py cook` + `nova_build.py export` + `validate` + dual-target `nova_qa_runner`), `compile-check` positive & negative (`line=4`), 3x native deterministic replay + Native/WASM parity (`stateHash=0xfcdcf3ae3212a6e9`, `probeStateHash=0x6c0090528a641ce0`, `animDigest=0xb492025438370bac` / `5` confirmed markers, `vfxDigest=0x3d878ba24d114c41` / `18` particles, `saveDigest=0xbf3f7f32e0318740`, `localeDigest=0x44dcc3acfc6faf30`, `score=50`, `leaks=0`), and negative failing cook (`--fail-cook`) / failing export (`--fail-export-stage 05_plan_generate`) exiting non-zero and stopping publication cleanly. | PASS |
| `QA-02` | Full dual-target gameplay session: `en-US` (`"Score: 10"`) -> `zh-CN` (`"得分: 10"`) locale switch with synchronized generation/layout revision (`1 -> 2`) and rejected stale pointer capture; good transactional hot-reload (`+10 -> +20`, preserved `score=10`, added `combo=1`, next hit -> `30`); bad hot-reload injection (broken script `line=4` + failing HUD `Bind()`) rolled back cleanly with live session still playable (`30 -> 50`); save + clean restart roundtrip restoring `score=50`, `combo=1`, `zh-CN`, and zero stale VFX particles; archived `input_transcript.json`, `state_snapshots.json`, and 2 structurally validated distinct RGBA8 `64x32` PNG frames in explicit `--capture-provider offscreen` mode (identical SHA-256 across Native & WASM: `68ff67f9e75c319f...`, `3eb5592b67f02284...`) vs honest `captureStatus="unsupported_headless"`, `pixels=null`, zero `.png` files in pure headless mode (`leaks=0`). | PASS |
| `QA-03` | Structured failure injection and `failure-report.json` export across 4 scenarios (`broken_script` at `res://patch/game.das:4`, `broken_locale` at `locales/zh-CN_broken.csv:3`, `replay_divergence` at `inputs/replay.json` tick `24`, `headless_capture` returning `UnsupportedPlatform`), each recording failing module, resource path/line, tick, `buildIdentity`, deterministic `seed=42`, `inputLogPath`, `captureStatus="unsupported_headless"`, `pixels=null`, `fabricatedPixels=false`, zero `.png` files created, and 100% identical reproduction via `nova_qa.py replay --report ...` on BOTH Native and WASM (`leaks=0`). | PASS |

## 5. Honest Environment & Hardware Gaps (Not Extrapolated)

1. **Real Vulkan GPU Swapchain Capture**: Headless CLI builds deliberately link zero graphics/GPU/window libraries (`KERNEL32.dll` + `msvcrt.dll` only). Therefore, a real Vulkan GPU swapchain readback screenshot is not executed in headless CLI mode. Frame PNG archiving is verified with an explicit offscreen software RGBA8 `Readback` provider (`--capture-provider offscreen`), while pure headless mode (`--capture-provider headless`) explicitly returns `ErrorCode::UnsupportedPlatform` (`captureStatus: "unsupported_headless"`, `pixels: null`) and never fabricates pixel artifacts.
2. **Physical WeChat / Mobile Device Execution**: Physical WeChat MiniGame, Douyin MiniGame, iOS, Android, and HarmonyOS NEXT device smoke tests are outside headless CLI scope and remain explicitly marked uncertified in `tools/project_builder` manifests.
3. **Live daScript VM Compilation**: `nova_qa_runner` exercises `nova_ai_probe`'s deterministic built-in `gen2` score-rule frontend and `nova_script_reload`'s native-backed `IReloadProgram` transaction engine; full external daScript JIT/interpreter binary linkage is kept out of the two-DLL headless target (covered separately by `tests/blind/`).

# TASK-005-10 Verification Evidence (Packaging, Export & Release Compliance)

- **Task**: `TASK-005-10` (`FR-005-10` / `TEST-005-10`)
- **Work Items**: `PKG-01..04`, `EXPORT-01..08`, `REL-01..04`
- **Date**: `2026-12-15`
- **Authoritative Spec**: [docs/packaging.md](../../docs/packaging.md), [specs/005-m4/spec.md](../../specs/005-m4/spec.md), [specs/005-m4/work.md](../../specs/005-m4/work.md)
- **Out-of-Repo Artifacts**: `C:/AA/.temp/NovaEngine/TASK-005-10/export-20261215/`

## 2026-12-16 · Generic Runtime2D packaging fixture

The sample generator now writes its own RML, RCSS and palette. No game, external HUD or script is required for the static Web template. The source profile rejects this fixture at asset cooking because it has no script. Both retired delivery modes are rejected before staging. All three refusals preserve the previous output.

- `python -B -m unittest discover -s tests/export -p "test_delivery_modes.py" -v` passed 5/5.
- Isolated Emscripten build of `engine/packaging` with `--parallel 2` in `C:/AA/.temp/NovaEngine/cleanup-export-tests-20261216/export-wasm`. Node ran `nova_packaging_tests.js` (79 checks, 0 failures) and `nova_packaging_purity_probe.js` (ok), both with no leaks.
- Web CLI export of the generated `PackageProbe` fixture used `release-2d-web-static`. The manifest reported `runtime-2d`, `template`, `compiled=false` and `gameplay=null`. Strict license validation and the Node host agreement and dynamic-loading refusal checks passed. This was a template check only.
- Eight update-manifest signatures were regenerated for the test identity `com.novaengine.packaging` with the existing public RFC 8032 test vectors. The previous signed input for each case was reproduced first. The runtime still checks the original acceptance and rejection conditions.

## Historical evidence · 2026-12-15

The following figures and commands predate the migration. They describe the corresponding older builds only.

## 1. Environment & Tool Versions

- **Host OS**: Windows x64 (`pwsh`)
- **Native Compiler**: `g++.EXE (GCC) 15.1.0` (`F:/w64devkit/bin`)
- **WASM Compiler**: `emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` (`F:/emsdk/upstream/emscripten`)
- **Node Runtime**: `v26.8.1`
- **Build System**: `cmake 3.27.0-rc4`, `ninja 1.13.1`
- **Python**: `Python 3.11.0`

## 2. Commands

```sh
python -B tests/export/verify.py --output C:/AA/.temp/NovaEngine/TASK-005-10/export-20261215
python -B -m unittest tools/project_builder/test_project_builder.py -v
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

## 3. Delivered Scope

- **`engine/packaging/`** (`nova_packaging` C++20 static library, strict zero STL, linking ONLY `nova_foundation`, dual-target Native MinGW x64 + Emscripten wasm32):
  - `CMakeLists.txt`, `packaging.hpp`
  - `crypto_verify.hpp/.cpp`: FIPS 180-4 SHA-256/SHA-512, RFC 8032 Ed25519 asymmetric verification, `ReleaseKeyRing` (key rotation & content/key revocation)
  - `update_policy.hpp/.cpp` (`REL-01`): `DataContent` vs `ExecutableLogic` separation, `FeatureProfile` x `PlatformPolicy` representation enforcement, spoofed extension & magic byte detection (PE/ELF/Mach-O/WASM/shebang/bytecode/daScript), `MinSecurityVersion` anti-downgrade, `gameId/channel/platform/ABI/schema/feature` binding
  - `paired_commit.hpp/.cpp` (`REL-02`): dual-slot atomic commit voucher (`PairedRecord`), `TrialSandboxGuard`, `FaultInjectablePairedStore`, `PairedUpdateCoordinator` transactional recovery (pre-/post-voucher power loss, concurrent formal save re-migration, post-commit Save 43 preservation into `RepairRequired`, revoked fallback rejection, quota/signature/timeout recovery)
  - `platform_extension.hpp/.cpp` (`REL-03`): `nova::ext::IPlatformExtension` & `PlatformExtensionHost` (versioned ABI check, release Mock rejection, visible `isMock` reporting, session generation guard, single-completion & idempotent transaction ledger, cancel/timeout)
  - `release_checklist.hpp/.cpp` (`REL-04`): `EvaluateReleaseGate` separating technical evidence from channel review status
- **`templates/`** (versioned, overlay-preserving templates, zero STL in all C/C++/ObjC++ templates):
  - `windows/`, `web/`, `minigame_wx/`, `macos/`, `ios/`, `android/`, `ohos/`, `minigame_tt/`, `headless/`
- **`tools/project_builder/`**:
  - `nova_build.py` CLI (`export`, `validate`, `diff-build`, `checklist`)
  - `nova_builder/` (`crypto.py`, `profiles.py`, `prewarm.py`, `templates_engine.py`, `manifest.py`, `pipeline.py`)
  - `test_project_builder.py` (8 Python unit tests)
- **`tests/export/`**:
  - `CMakeLists.txt`, `test_packaging_runtime.cpp`, `purity_probe.cpp`, `verify.py`, `evidence.md`

> Historical results below apply only to the archived batch. Use the current verification scripts for the active target matrix.

## 4. Verification Results

### 4.1 C++ Zero-STL, Header Closure & Dual-Target Runtime (`REL-01..04`)

- **Static STL Audit**: PASS across `engine/packaging/*.{hpp,cpp}`, `tests/export/*.cpp`, and all C/C++/ObjC++ templates under `templates/` (plus `scripts/check_docs.py` zero-STL check).
- **Standalone Header Compilation (`-H`)**: 6/6 public headers (`crypto_verify.hpp`, `packaging.hpp`, `paired_commit.hpp`, `platform_extension.hpp`, `release_checklist.hpp`, `update_policy.hpp`) compiled standalone on both `g++ 15.1.0` and `em++ 3.1.41` with `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off` and zero forbidden transitive includes.
- **Link Boundary**: `links.txt == "nova_foundation"` on both Native and WASM; link maps clean of graphics/UI/Scene/Kernel/OS libraries; `nm -C` / `llvm-nm -C` confirmed zero STL symbols in `libnova_packaging.a`.
- **Binary Imports**:
  - Native PE (`objdump -p`): `{"kernel32.dll", "msvcrt.dll"}` ONLY for both `nova_packaging_tests.exe` and `nova_packaging_purity_probe.exe`.
  - WASM imports: strictly within minimal WASI/Emscripten allowlist.
- **Dual-Target Normalized Output Match (100% Identical)**:
  - `[native] NOVA_PACKAGING_TESTS tag=nova_packaging/0.4-rel groups=5 checks=67 failures=0 leaks=0`
  - `[wasm]   NOVA_PACKAGING_TESTS tag=nova_packaging/0.4-rel groups=5 checks=67 failures=0 leaks=0`
  - `[native] NOVA_PACKAGING_PURITY tag=nova_packaging/0.4-rel sha8=c2385250 ios_verdict=uncertified leaks=0 ok`
  - `[wasm]   NOVA_PACKAGING_PURITY tag=nova_packaging/0.4-rel sha8=c2385250 ios_verdict=uncertified leaks=0 ok`

### 4.2 Offline Packaging & Multi-Target Export Gates (`PKG-01..04`, `EXPORT-01..08`, `REL-04`)

| Work Item | Verification Performed | Outcome |
| --- | --- | --- |
| `PKG-01` | `resolve_feature_profile` accepted eight client targets and the offline headless target. It rejected headless + RHI and `DebugDrawGizmo` without strip policy. | Resolver only, 11/11. See `C:/AA/.temp/NovaEngine/fix1215/authoring/matrix-withyovv/matrix.json`. |
| `PKG-02` | 9-stage `nova_build.py export` saved per-stage `input.json` + redacted `stage.log` (verified private signing seed absent from all logs & manifests); injected failure at `05_plan_generate` left output unpublished and previous release untouched; all subprocess calls parameterized (`shell=False`). | PASS |
| `PKG-03` | `build-manifest.json` verified root traceability, third-party/font licenses, separate `shellDigest`/`logicContentDigest`/`derivedDigest`, and Ed25519 signature; negative test injecting `nova::debug_draw::DrawLine2D` / `nova::ai_probe::ExecuteStep` into release profile failed `validate` with `DEV_TOOL_LEAK`. | PASS |
| `PKG-04` | Two clean exports in isolated temp directories produced identical normalized `diff-build` SHA-256 (`b05dd1abcb7ffd0d6c1e022cfc2daefd950c60ea23b1c8c8289e8062bc17da49`, 0 differences); overlay preservation verified; missing external toolchains explicitly recorded with recovery conditions. | PASS |
| `EXPORT-01` | Historical host retired. Required-dependency failures remain covered by the Web fixture. | Historical |
| `EXPORT-02` | Checked Web manifest agreement and static profile refusal of dynamic script loading in Node. | Historical |
| `EXPORT-03` | Exported WeChat MiniGame (`game.json`, `game.js`, `project.config.json`, `subpackages/level_01`); Node check verified `bootstrap` self-contained cold-start closure and corrupted subpackage rejection without overwriting active bundle. Physical WeChat device explicitly recorded as blocked/not-run. | PASS (host/static; physical device blocked) |
| `EXPORT-04` | Check Metal and static AOT capability policy for `macos` and `ios` with `release-2d-mobile`. | Pending current run. Apple host/device blocked |
| `EXPORT-05` | Exported `android` (`arm64-v8a`, `armeabi-v7a`); verified per-ABI ELF `e_machine` audit passes clean build and `validate` rejects ARM32/x86_64 `.so` injected into `arm64-v8a` (`ANDROID_ABI_ERROR`). | PASS (host/ABI audit; NDK/device blocked) |
| `EXPORT-06` | Exported `ohos` (ArkTS `XComponent` `Index.ets`, `module.json5`, NDK `nova_ohos_napi.cpp`, `libs/arm64-v8a/libnova_ohos.so`); physical OHOS device explicitly recorded as not executed. | PASS (template/manifest; OHOS device blocked) |
| `EXPORT-07` | Exported `minigame_tt` (`game.json`, `game.js`, `project.config.json`); Node check verified independent Douyin host baseline (`hostBaseLibVersion=3.12.0`, `independentFromWeChat=true`, `reusesWeChatConclusions=false`). | PASS (template/manifest; Douyin device blocked) |
| `EXPORT-08` | Verified `pso_prewarm.json` filters compiled variants per backend (`Vulkan` / `WebGL2` / `Metal`), binds disk cache header `{gpuVendorId, deviceId, driverVersion, backendType, engineCacheVersion, buildId}`, and blocks packaging when required variant `uncompiled_fx` is uncompiled/missing. | PASS |
| `REL-01..03` | Verified in dual-target C++20 runtime (`67/67` checks, `0` failures, `0` leaks) with real Python-signed Ed25519 manifests. | PASS |
| `REL-04` | Check the release checklist against the current export matrix and the missing-license negative case. No channel approval inferred. | Pending current run |

## 5. Honest Hardware, SDK & Channel Gaps (Not Extrapolated)

The following items cannot be executed on the current Windows x64 workstation and remain explicitly marked `uncertified` / `blocked_missing_external_device` in manifests and `release-checklist.json`:

1. **macOS & iOS**: No macOS host, Xcode 15+, Apple Developer ID codesigning/notarization, iOS Provisioning Profile, or physical iOS device; App Store Review Guidelines §2.5.2 / §4.7 manual review not performed.
2. **Android**: No Android NDK/Gradle APK/AAB signing run or physical `arm64-v8a` / `armeabi-v7a` device smoke test.
3. **HarmonyOS NEXT (`ohos`)**: No DevEco Studio, OHOS SDK/`hvigorw`, or physical HarmonyOS NEXT device execution.
4. **WeChat MiniGame (`minigame_wx`)**: No WeChat DevTools upload or physical mobile WeChat client execution (`E07`/`E09` physical device).
5. **Douyin MiniGame (`minigame_tt`)**: No Douyin MiniGame IDE upload or physical mobile Douyin client execution (never extrapolated from WeChat).
6. **Web Browser GPU**: Node verified capability/loader semantics; browser HTTPS + COOP/COEP WebGL2 visual smoke requires browser run.
7. **Channel / App Store Submissions**: All targets remain `channelReview.status = pending_manual_review` and `approved = false`.

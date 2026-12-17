# TASK-003-03 Wave 1 Evidence: 2D Camera & Screen Adaptation (`CAM-01`..`CAM-05`)

Date: 2026-12-15
Scope: M2 `TASK-003-03` Wave 1 (`CAM-01`..`CAM-05`), implemented strictly under `engine/camera/2d/` per `docs/camera.md` and `specs/003-m2/work.md` lines 81-85.

Isolation boundary: ONLY `engine/camera/2d/` was written. Root `CMakeLists.txt`, `engine/foundation/`, `engine/rendering/`, `specs/`, `docs/`, `probes/`, and `tests/` were not modified.

## 1. Deliverables (`engine/camera/2d/`)

- `camera2d.hpp`: umbrella header including `screen_adapter.hpp`, `camera2d_controller.hpp`, and `camera2d_system.hpp`.
- `screen_adapter.hpp` / `screen_adapter.cpp`:
  - `ScaleMode` (`FitWidth`, `FitHeight`, `Expand`, `Letterbox`, `Cover`), `SafeAreaPolicy` (`WorldFullBleed_UIInset`, `InsetAll`, `Ignore`), `OcclusionKind` (`HostControl`, `IME`, `Hinge`), `SafeAreaInsets`, `OcclusionRect`, `NormalizedViewport`, `ScreenAdapterConfig`, `SurfaceMetrics`, `ScreenLayout`, and `ScreenAdapter`.
  - Exact DPR cap `effectiveDpr = min(rawDpr, maxDpr)` with physical/logical ratio conversion (never double-multiplying DPR), `renderScale` isolated strictly to `internalRenderTargetSize`, unified boundary rounding for seam-free split-screen viewports, `0x0` zero-size minimized guard and clean restore, anti-double-deduction HUD design padding, temporary occlusion separation from permanent safe area, atomic `metricsRevision` transaction commit, and negative-area safe inset rejection (`ErrorCode::InvalidArgument`) preserving previously committed layout.
- `camera2d_controller.hpp` / `camera2d_controller.cpp`:
  - `Follow2DConfig`, `Shake2DConfig`, `Shake2DSample`, and `Camera2DController`.
  - Framerate-independent exponential follow (`alpha = 1 - exp(-dt / tau)` with `tau <= 0` immediate snap), soft deadzone, clamped velocity lookahead, `Teleport` history reset, `dt == 0` pause guard (zero accumulated jump on resume), deterministic `Pcg32`-seeded trauma-squared screen shake isolated strictly to visual output, and `reducedMotion` accessibility toggle.
- `camera2d_system.hpp` / `camera2d_system.cpp`:
  - `CameraSample` (`FixedTick`, `InterpolatedVisual`), `Camera2DState`, `ViewProj2D`, `ProjectedPoint2D`, `SnapshotToken`, `Camera2DSnapshot`, stateless `ValidateCamera2DState` / `ClampCameraPositionToBounds` / `BuildViewProj2D` / `TransformScreenToWorld` / `TransformWorldToScreen`, and multi-viewport `Camera2DSystem`.
  - Visual-only `pixelSnap` (never mutates authoritative position), `clampToBounds` auto-centering when `worldBounds` is smaller than visible view (zero jitter), explicit rejection of non-positive/NaN/Inf zoom (`ErrorCode::InvalidArgument`) and singular/degenerate matrices (`ErrorCode::SingularMatrix`), double-buffered immutable per-viewport snapshots with monotonic `(metricsRevision, cameraGeneration)`, and generation/revision-guarded picking (`ErrorCode::VersionMismatch` on stale `metricsRevision`, `ErrorCode::StaleLease` on stale `cameraGeneration`, `ErrorCode::InvalidState` when minimized/inactive).
- `CMakeLists.txt`: `nova_camera_2d` static library linking ONLY `nova_foundation`, plus `nova_camera_2d_tests` and `nova_camera_2d_purity_probe` executables compiled with `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`.
- `tests/test_camera2d.cpp`, `tests/purity_probe.cpp`, `verify.py`: comprehensive dual-target test suite, purity probe, and reproducible verification harness.

## 2. Environment and Exact Verification Command

- Host OS: Windows x64
- Native toolchain: MinGW GCC `g++ 15.1.0`, CMake `3.27.0-rc4`, Ninja `1.13.1`
- WebAssembly toolchain: Emscripten `3.1.41` (`emcmake`, `em++`), Node `v26.8.1`
- Python: `3.11.0`
- Out-of-repo build & log root: `C:\AA\.temp\NovaEngine\TASK-003-03\camera2d-20261215`

Exact command executed from `C:\AA\tools\GameEngine`:

```powershell
python engine/camera/2d/verify.py --output C:/AA/.temp/NovaEngine/TASK-003-03/camera2d-20261215
```

## 3. Dual-Target Results and Parity

| Check | Native x64 (`g++ 15.1.0`) | Emscripten wasm32 (`em++ 3.1.41` / Node `26.8.1`) | Result |
| :--- | :--- | :--- | :--- |
| `nova_camera_2d_tests` | 11 cases, 1828 checks, 0 failures | 11 cases, 1828 checks, 0 failures | PASS (byte-for-byte identical normalized stdout) |
| `nova_camera_2d_purity_probe` | exit 0 | exit 0 | PASS |
| Standalone header compile (4 headers) | `g++ -fsyntax-only` 4/4 exit 0 | `em++ -fsyntax-only` 4/4 exit 0 | PASS |
| Native DLL import purity | `KERNEL32.dll`, `msvcrt.dll` ONLY (both binaries) | N/A | PASS |
| Link map / JS forbidden-lib scan | 6 pure archive refs, 0 forbidden libs | 0 forbidden libs | PASS |
| Source include closure | 0 GPU/window/UI/scene/PAL/kernel includes | 0 GPU/window/UI/scene/PAL/kernel includes | PASS |
| `python scripts/check_docs.py` | exit 0 (142 docs, 0 ADR-0012 STL violations) | N/A | PASS |
| `python -B -m unittest discover -s scripts -p "test_*.py"` | 43/43 tests OK | N/A | PASS |

## 4. Numerical & Behavioral Verification Matrix (`CAM-01`..`CAM-05`)

- **`CAM-01` (`docs/camera.md` §1.3 example & DPR cap)**:
  - Host logical `400x800`, design `720x1280`, `Letterbox`: `scale = 0.555556` (`400/720`), `offset = (0.0000, 44.4444)`, center `(200, 400) -> (360.0000, 640.0000)`, top bar `(200, 20) -> OutsideViewport`, bottom bar `(200, 780) -> OutsideViewport`.
  - `rawDpr = 3.0`, `maxDpr = 2.0` -> `effectiveDpr = 2.0`, `framebufferSize = 800x1600` (zero double-DPR multiplication), logical hit coordinates identical across DPR `1.0 / 1.5 / 2.0 / 3.0`.
  - All 5 `ScaleMode`s (`FitWidth`, `FitHeight`, `Expand`, `Letterbox`, `Cover`) verified; `renderScale = 0.5` scales ONLY `internalRenderTargetSize`; odd-pixel split-screen (`801x601`) shares exact seam with zero gap/overlap; `0x0` / `0x800` / `400x0` minimized state avoids division by zero and recovers cleanly on restore.
- **`CAM-02` (Safe Area & anti-double-deduction)**:
  - On `400x800` / `720x1280` `Letterbox`, `WorldFullBleed_UIInset` with top safe inset `60` yields `uiDesignPadding.top = 28.0000` (NOT `108`); with top safe inset `30` yields `0.0000`.
  - `InsetAll` and `Ignore` yield zero extra HUD design padding.
  - Permanent safe area stays isolated from temporary `IME`, `HostControl` (WeChat capsule), and `Hinge` occlusions; rotation bumps `metricsRevision`; negative-area safe insets (`left + right >= width`, `top + bottom >= height`, negative values) are rejected with `ErrorCode::InvalidArgument` and stale revisions with `ErrorCode::VersionMismatch`, leaving previous committed layout intact.
- **`CAM-03` (Forward/Inverse Transforms & Singular/PixelSnap/Bounds Guards)**:
  - All 4 corners + center round-trip (`Screen -> World -> Screen` and `World -> Screen -> World`) across all 5 `ScaleMode`s, 3 rotations, and 3 zooms with max observed error `0.000126` logical px (well below 0.5 framebuffer px budget); Letterbox black bars rejected with `ErrorCode::InvalidArgument`.
  - Non-positive/NaN/Inf zoom rejected (`ErrorCode::InvalidArgument`); singular/zero/rank-1/invalid `ViewProj2D` matrices rejected (`ErrorCode::SingularMatrix`, zero false hits).
  - `pixelSnap = true` snaps visual matrix `(10.33, 20.67) -> (10.0, 21.0)` while leaving authoritative `fixedState.position = (10.33, 20.67)` untouched; `clampToBounds` auto-centers on maps smaller than visible view with zero jitter.
- **`CAM-04` (Multi-Viewport Double-Buffered Snapshots & Stale Generation Guard)**:
  - Multiple independent viewports maintain isolated double-buffered immutable `Camera2DSnapshot`s with explicit `CameraSample::FixedTick` vs `CameraSample::InterpolatedVisual`.
  - Stale picking tokens after resize/rotation fail with `ErrorCode::VersionMismatch`; stale tokens after `SwitchCamera`/`StepFixedTick` fail with `ErrorCode::StaleLease`; minimized viewport picks fail with `ErrorCode::InvalidState`.
- **`CAM-05` (Framerate-Independent Follow & Trauma-Squared Shake)**:
  - Exponential follow matches analytical `target * (1 - exp(-T / tau))` across 1x, 30x, and 60x step subdivisions; `tau <= 0` snaps immediately; soft deadzone, clamped lookahead, `Teleport` history reset, and 100x `dt = 0` pause frames produce zero accumulated jump on resume.
  - Deterministic `Pcg32` trajectory (seed `42`):
    - Step 5: `fixed = (70.9568, 27.7337)`, `shake = (2.3597, -4.1151, 0.00919)`
    - Step 10: `fixed = (99.2350, 36.8489)`, `shake = (-0.2948, -0.3493, -0.00204)`
    - Verified identical on both Native x64 and Emscripten wasm32.
  - Authoritative `FixedTick` camera position & picking are 100% isolated from shake; `reducedMotion = true` immediately zeroes visual shake offset and rotation even with active trauma.

## 5. Known Boundaries & Next Steps

- Scope covers 2D camera & screen adaptation (`CAM-01`..`CAM-05`) only; 3D camera (`Camera3DComponent`, perspective/ortho rays, spring-arm physics occlusion) and root `CMakeLists.txt` integration belong to later integration/M3 waves.
- `nova_camera_2d` intentionally carries zero dependency on RHI, PAL, Scene, or UI; downstream 2D renderer (`DRAW-01..06`, `CAN-01..04`) and UI layers consume immutable `Camera2DSnapshot` and `ScreenLayout` values directly.

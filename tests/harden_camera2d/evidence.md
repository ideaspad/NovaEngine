# Camera2D & Safe-Area Hardening Evidence (`tests/harden_camera2d/`)

## 1. Scope & Deliverables

- **Target subsystem**: `engine/camera/2d/` (`ScreenAdapter`, `Camera2DController`, `Camera2DSystem`, `BuildViewProj2D`, `TransformScreenToWorld`, `TransformWorldToScreen`, `ClampCameraPositionToBounds`)
- **Write scope**: Exclusively `tests/harden_camera2d/` (zero edits to `engine/camera/2d/` or any other directory):
  - `tests/harden_camera2d/CMakeLists.txt`
  - `tests/harden_camera2d/sanitizer_probe.cpp`
  - `tests/harden_camera2d/test_harden_camera2d.cpp`
  - `tests/harden_camera2d/verify.py`
  - `tests/harden_camera2d/evidence.md`
- **Out-of-tree artifacts**: `C:/AA/.temp/NovaEngine/unit-harden-9/` (configurable via `--output`)

## 2. Environment & Tooling

| Tool | Observed Version |
| --- | --- |
| `g++` (MinGW x64) | `g++.EXE (GCC) 15.1.0` |
| `em++` (Emscripten wasm32) | `emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` |
| `cmake` | `cmake version 3.27.0-rc4` |
| `ninja` | `1.13.1` |
| `node` | `v26.8.1` |
| `python` | `Python 3.11.0` |

## 3. Reproducible Commands

```powershell
# Dual-target build, sanitizer self-check, purity gates, and parity run:
python -B tests/harden_camera2d/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-9

# Repository documentation / ADR-0012 STL / scripts unit tests:
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

## 4. Coverage & Property Matrix (24,102 Checks)

| Suite | Checks | Failures | Deterministic Hash | Key Properties & Edge Cases Verified |
| --- | ---: | ---: | --- | --- |
| `SUITE_SAFEAREA` | 2,127 | 0 | `a139a2d90368e872` | 6 profiles (`4:3` land/port, `16:9`, `21:9` ultrawide, `9:19.5` notch port & `19.5:9` rotated land) × 5 `ScaleMode` × 3 `SafeAreaPolicy` (90 configs); vertical (`9:19.5` notch) & horizontal (`21:9` pillarbox) Letterbox anti-double-deduction; `InsetAll`/`Ignore` zero extra HUD padding; DPR cap `1.0..4.0` without double-DPR multiplication; `renderScale` `0.25..2.0` RT-only isolation; temporary `IME`/`HostControl`/`Hinge` occlusion isolation & `kMaxOcclusions=8` (9th rejected); odd-pixel 3-way & 4-quadrant seam-free split-screen rounding; `ComputeClipPixelRect`; 90° rotation + `0×0` minimize/restore revision chain |
| `SUITE_ROUNDTRIP` | 13,136 | 0 | `78411502cfe4bb4e` | 300 deterministic `Pcg32` property trials across all 6 profiles, 5 `ScaleMode`s, 3 `SafeAreaPolicy`s, split-screen normalized viewports, `pos ∈ [-5000, 5000]`, `rot ∈ [-4π, 4π]`, `zoom ∈ [0.1, 16.0]`; `M * M^-1 == I` (linear 2×2 `≤ 1e-4`, homogeneous row `≤ 1e-6`, conditioned translation residual); camera center → `effectiveRect.Center()` & NDC `(0,0)`; 7-point `Screen→World→Screen` & `World→Screen→World` roundtrip (`< 0.05` logical px) and isotropic distance preservation; 6 canonical cross-target checkpoints; Letterbox black-bar & `edgeTolerance` boundary; axis-aligned & rotated `pixelSnap` visual-only isolation; rotated `ClampCameraPositionToBounds` & small-map auto-center; shortest-arc `±π` wrap interpolation; `kMaxViewports=8` capacity/reuse & `VersionMismatch`/`StaleLease` stale-click guards |
| `SUITE_PAUSE_DAMPING` | 8,736 | 0 | `541f8d65dca73002` | Pause damping (`dt == 0`) with active offset, velocity, lookahead, and deadzone: 25× interleaved pause bursts per step × 60 steps + 1,000-frame pause matching unpaused reference bit-for-bit; `tau <= 0` immediate-snap config still freezes on `dt == 0`; fresh controller initial-step pause semantics; framerate independence across `1/10/30/60/120/240` steps and irregular variable `dt` vs analytical `1 - exp(-T/tau)`; extreme `dt` (`1e-6`, `1000.0`); diagonal Euclidean `maxLookaheadDistance` clamp & `Teleport` history clear; soft deadzone zero-interior, strict monotonicity, odd symmetry & zero-overshoot; trauma-squared shake pause invariance, saturation (`1.0`), amplitude envelope, decay-to-zero, zero-decay persistence, dynamic `reducedMotion` toggle, and authoritative `FixedTick` isolation |
| `SUITE_ADVERSARIAL` | 93 | 0 | `ef83b98cfff6f5f6` | `NaN`/`±Inf`/huge/negative/zero inputs across `ScreenAdapterConfig`, `NormalizedViewport` (including sub-pixel collapsed viewport), `SurfaceMetrics` (`rawDpr`, negative/overflow safe area, sub-viewport zero safe intersection, Letterbox zero HUD area, `occlusionCount > kMaxOcclusions`, malformed occlusion rect, stale explicit `revision`), `Camera2DController`, `Camera2DSystem`, and `ViewProj2D` (singular/rank-1/near-zero det `1e-13`, tiny zoom `1e-8`, overflow zoom `1e35`, invalid `alpha`); verifies exact `ErrorCode` and 100% atomic rollback of previously committed state |
| `MEMORY` (Foundation) | 10 | 0 | — | `HeapAllocator` + `MemoryAccounting` ledger (`HardenCamera2D` domain): `total_allocs=7`, `total_frees=7`, `active_count=0`, `active_bytes=0`, `peak_bytes=49152`, `invalid_deallocs=0`, `cross_deallocs=0`, `failures=0` |
| **Total** | **24,102** | **0** | **`7804d5c9a99db9b2`** | **0 failures, 0 leaks, bit-identical across all 4 targets** |

## 5. Multi-Target Build, Sanitizer & Purity Results

- **ADR-0012 Zero-STL & Compile Flags**: Verified `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off` via `compile_commands.json` on all 4 builds; `nm -C` confirmed 0 STL symbols in `libnova_camera_2d.a` and `harden_camera2d_runner.obj`; `scripts/check_docs.py` reports 0 violations.
- **Link-Map & Binary Import Purity**:
  - Native Release DLL imports: strictly `kernel32.dll` + `msvcrt.dll` only.
  - WASM Release imports: strictly basic memory/stack/WASI fd primitives (`exit`, `__handle_stack_overflow`, `emscripten_memcpy_big`, `emscripten_resize_heap`, `fd_write`, `fd_close`, `fd_seek`).
  - All 4 link maps free of GPU/window/UI/scene/PAL/kernel dependencies.
- **Sanitizer Live Self-Check**:
  - `emscripten_wasm32` UBSan: **LIVE** (`defect_exit=1`, `clean_exit=0`, caught `signed integer overflow`).
  - `emscripten_wasm32` ASan: **LIVE** (`defect_exit=1`, `clean_exit=0`, caught `heap-buffer-overflow`).
  - `mingw_x64` UBSan / ASan: **UNAVAILABLE** (`w64devkit` ships without `libubsan`/`libasan`; recorded honestly in `summary.json`).
- **Execution Parity**:

| Target | Elapsed | Checks | Failures | Leaks | Allocs / Frees | Overall Hash |
| --- | ---: | ---: | ---: | ---: | --- | --- |
| `native` (MinGW x64 Release) | 1.19s | 24,102 | 0 | 0 | 7 / 7 | `7804d5c9a99db9b2` |
| `wasm` (Emscripten wasm32 Release) | 2.56s | 24,102 | 0 | 0 | 7 / 7 | `7804d5c9a99db9b2` |
| `wasm_undefined` (Emscripten UBSan) | 1.11s | 24,102 | 0 | 0 | 7 / 7 | `7804d5c9a99db9b2` |
| `wasm_address` (Emscripten ASan) | 2.47s | 24,102 | 0 | 0 | 7 / 7 | `7804d5c9a99db9b2` |

## 6. Gaps & Limitations

- MinGW `w64devkit` in this environment does not ship `libubsan` or `libasan`; UB and memory-safety sanitization is verified live on Emscripten wasm32 (`wasm_undefined` + `wasm_address`), while Native x64 runs full Release verification + Foundation `HeapAllocator` leak/accounting auditing.

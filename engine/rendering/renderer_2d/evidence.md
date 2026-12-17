# TASK-003-03 Wave 2 Evidence: 2D Renderer (`DRAW-01`..`06`, `CAN-01`..`04`, `BATCH-01`..`09`)

Date: 2026-12-15
Scope: M2 `TASK-003-03` Wave 2 (`DRAW-01`..`DRAW-06`, `CAN-01`..`CAN-04`, `BATCH-01`..`BATCH-09`), implemented strictly under `engine/rendering/renderer_2d/` per `docs/renderer-2d.md` and `specs/003-m2/work.md` lines 86-104.

Isolation boundary: ONLY `engine/rendering/renderer_2d/` was written. Root `CMakeLists.txt`, `engine/foundation/`, `engine/scene/`, `engine/camera/2d/`, `engine/rendering/rhi/`, `engine/rendering/core/`, `specs/`, `docs/`, `probes/`, and `tests/` were not modified.

## 1. Deliverables (`engine/rendering/renderer_2d/`)

- `renderer2d.hpp`: umbrella header including `draw_types.hpp`, `graphics2d.hpp`, `canvas_composer.hpp`, `batcher2d.hpp`, and `debug_draw2d.hpp`.
- `draw_types.hpp`:
  - 48-byte `alignas(16) Instance2D` (`static_assert(sizeof(Instance2D) == 48)`) with explicit locations 0..4 (`Float32x4`, `Float32x2`, `Uint8x4`, strict integer `Uint32` `packedFlags`, `Float32x4`), non-bitfield bit-packing helpers (`PackInstanceFlags`, `WithInstanceTexSlot`), and explicit `ValidateInstance2DLayout` rejection of mismatched stride/offset/format/step mode.
  - 20-byte `Vertex2D` (`static_assert(sizeof(Vertex2D) == 20)`), `Mesh2DData` + `ValidateMesh2DData` (rejecting out-of-range uint16/uint32 vertex indices), `NinePatchData`, `AtlasRegion` + `ComputeAtlasUV` (trim/offset, 90° CW rotated corner UVs, empty tile skip), `DecomposeAffine2D` shear detector, `BatchKey`, `DrawItem2D`, `BatchBreakReason`, `OptionalMetric<T>` (`Available`/`Unavailable`), `BatchStats`, and `TailFrameSample`.
- `graphics2d.hpp` / `graphics2d.cpp`:
  - `FrozenScene2DSnapshot::ExtractFromScene` baking immutable value snapshots from `SceneWorld` (stable `EntityUUID` + world transform + world AABB, zero pointers/handles into `SceneWorld`).
  - `ComputeCameraViewBounds2D` and `IsBoundsVisible2D` (AABB + oriented frustum SAT retaining edge-intersecting sprites and emitting zero items/batches for fully outside sprites).
  - `Graphics2D` dual-channel producer (`DrawImage`, `DrawAtlasSprite`, `DrawRect`, `DrawInstances`, `DrawMesh`, `DrawNinePatch`, `EmitFrozenSnapshot`), automatic sheared-transform fallback to 4 transformed `Vertex2D` corners, unified state stack (`PushTransform`/`PopTransform`, `PushOpacity`/`PopOpacity`, `PushClipRect`/`PopClipRect`) with underflow guard preserving previous valid state, and exact 64-bit integer clip-rect intersection deduplicated via `FlatHashMap` (`> 65,536` distinct clip states with zero 16-bit truncation).
- `canvas_composer.hpp` / `canvas_composer.cpp`:
  - `CanvasComposer` managing `WorldCanvas` (order 0, bound to `Camera2D`) and `ScreenCanvas` (order 100, fixed screen ortho) with explicit duplicate canvas ID rejection (`ErrorCode::AlreadyExists`).
  - `ProjectEntityHealthBar` + `EmitHealthBarIfVisible` projecting 2D entity anchors via `Camera2DSystem::WorldToScreen2D` onto `ScreenCanvas` and marking destroyed/hidden targets invisible (omitting draws).
  - Offscreen `RenderTarget` lifecycle (`CreateOffscreenTarget`, `BeginRebuildOffscreenTarget`, `CompleteRebuildOffscreenTarget`, `BuildOffscreenCompositePlan`, `EmitOffscreenComposite`) supporting multi-resolution DPR compositing (`640x360`, `1280x720`, `1920x1080`) and rejecting reads during rebuild (`ErrorCode::InvalidState`) or via stale handles (`ErrorCode::StaleLease`).
- `batcher2d.hpp` / `batcher2d.cpp`:
  - `SelectTextureSlotVariant` (`K in {1, 2, 4, 8}`) with per-variant failure reasons.
  - `Batcher2D` iterative bottom-up index-only stable merge sort on `(canvasOrder, canvasCreateOrder, canvasId, sortingLayer, zIndex, groupOrder, groupRule)` (never sorting by `sourceTexture`), adjacent instanced batching, multi-texture slot table packing (writing `texSlot` only into upload copies), indexed mesh merging with base-vertex relocation and capacity splitting, clip-boundary isolation, per-break reason histogram + full `stateDiffMask`, `Unavailable` backend metrics, and bounded `rhi::UploadRing` + `rhi::CommandEncoder` chunked submission with in-flight segment protection.
- `debug_draw2d.hpp` / `debug_draw2d.cpp`:
  - `DebugDraw2D` wireframe overlay (`DrawLine`, `DrawBox`, `DrawCircle`) rendered in dedicated overlay canvas (`canvasOrder = 10000`) without modifying gameplay draw order; `SetEnabled(false)` immediately purges all buffered geometry leaving zero residual vertices/batches.
- `CMakeLists.txt`, `tests/test_renderer2d.cpp`, `tests/purity_probe.cpp`, `verify.py`: zero-STL C++20 build targets linking ONLY `nova_foundation`, `nova_scene`, `nova_camera_2d`, `nova_rhi`, and `nova_render_core`.

## 2. Environment and Exact Verification Command

- Host OS: Windows x64
- Native toolchain: MinGW GCC `g++ 15.1.0`, CMake `3.27.0-rc4`, Ninja `1.13.1`
- WebAssembly toolchain: Emscripten `3.1.41` (`emcmake`, `em++`), Node `v26.8.1`
- Python: `3.11.0`
- Out-of-repo build & log root: `C:\AA\.temp\NovaEngine\TASK-003-03\renderer2d-20261215`

Exact command executed from `C:\AA\tools\GameEngine`:

```powershell
python engine/rendering/renderer_2d/verify.py --output C:/AA/.temp/NovaEngine/TASK-003-03/renderer2d-20261215
```

## 3. Dual-Target Results and Purity

| Check | Native x64 (`g++ 15.1.0`) | Emscripten wasm32 (`em++ 3.1.41` / Node `26.8.1`) | Result |
| :--- | :--- | :--- | :--- |
| `nova_renderer_2d_tests` | 19 cases, 394,826 checks, 0 failures | 19 cases, 394,826 checks, 0 failures | PASS (byte-identical normalized functional stdout) |
| `nova_renderer_2d_purity_probe` | exit 0 | exit 0 | PASS |
| Standalone header compile (6 headers) | `g++ -fsyntax-only` 6/6 exit 0 | `em++ -fsyntax-only` 6/6 exit 0 | PASS |
| Native DLL import purity | `KERNEL32.dll`, `msvcrt.dll` ONLY (both binaries) | N/A | PASS |
| Link map / JS forbidden-lib scan | 12/13 pure archive refs, 0 forbidden libs | 0 forbidden libs | PASS |
| Source include closure | 0 Vulkan/GL/Win32/UI/script includes | 0 Vulkan/GL/Win32/UI/script includes | PASS |
| `python scripts/check_docs.py` | exit 0 (142 docs, 0 ADR-0012 STL violations) | N/A | PASS |
| `python -B -m unittest discover -s scripts -p "test_*.py"` | 43/43 tests OK | N/A | PASS |

## 4. Four-Tier (`BATCH-09`) Benchmark & Overload Tail-Frame Metrics

Bounded `UploadRing` capacity: `2 MiB` (`2,097,152 B`) through `rhi::NullDevice` + `rhi::CommandEncoder` (3 steady-state frames per tier; `gpuTimeNs` and `vramBytes` explicitly reported as `Unavailable`).

| Tier | Batches | Upload Chunks | Upload Bytes | Total CPU Copy Bytes | Native Extract / Sort / Batch / Encode (`us`) | Native Tail Frame (`us`) | WASM Extract / Sort / Batch / Encode (`us`) | WASM Tail Frame (`us`) | Overloaded |
| :--- | ---: | ---: | ---: | ---: | :--- | ---: | :--- | ---: | :---: |
| **1K** (`1,000`) | 1 | 1 | 48,000 B | 188,000 B | `21.8 / 43.0 / 10.0 / 4.1` | 138.0 | `45.1 / 80.7 / 31.6 / 7.4` | 213.6 | No |
| **10K** (`10,000`) | 1 | 1 | 480,000 B | 2,040,000 B | `224.1 / 551.7 / 113.5 / 37.3` | 1,251.0 | `223.0 / 743.3 / 254.0 / 24.1` | 1,996.0 | No |
| **20K** (`20,000`) | 1 | 1 | 960,000 B | 4,240,000 B | `452.9 / 1204.0 / 240.5 / 83.0` | 2,291.2 | `451.4 / 1175.3 / 338.5 / 76.6` | 3,269.0 | No |
| **50K** (`50,000`) | 2 | 2 | 2,400,000 B | 10,600,000 B | `1228.8 / 5579.3 / 970.8 / 259.4` | 8,339.3 | `1193.7 / 4830.9 / 964.1 / 224.8` | 7,547.5 | Yes (`2.4 MB > 2 MiB` ring) |
| **20K `K+1` Stress** (9 tex, `K=8`) | 2,500 | 1 | 960,000 B | N/A | `2,499` `TextureSlotsFull` breaks | 9,630.6 | `2,499` `TextureSlotsFull` breaks | 14,404.8 | Yes (slot thrash) |

## 5. Verification Coverage Matrix (`DRAW-01..06`, `CAN-01..04`, `BATCH-01..09`)

- `DRAW-01`: Extracts parent/child `SceneWorld` hierarchy into `FrozenScene2DSnapshot`, destroys all entities and stops `SceneWorld`, then emits frozen snapshot cleanly (24 checks).
- `DRAW-02`: `sizeof(Instance2D) == 48`, `alignof == 16`, locations 0..4 verified, mismatched stride/step/format/offset rejected, `packedFlags` bit ops preserve high 28 bits, and sheared non-uniform scale + rotation automatically falls back to 4 transformed `Vertex2D` corners (27 checks).
- `DRAW-03`: `sizeof(Vertex2D) == 20`, layout validation, `DrawMesh` + `DrawNinePatch`, and explicit `ErrorCode::InvalidArgument` rejection of out-of-range uint16 and uint32 vertex indices (13 checks).
- `DRAW-04`: Trimmed atlas UVs, 90° CW rotated corner UVs, and zero-size empty tile skip with zero pollution of subsequent draws (30 checks).
- `DRAW-05`: Transform, opacity, and clip state stack composition, invalid opacity rejection, and stack underflow returning `ErrorCode::InvalidState` while preserving previous valid state (30 checks).
- `DRAW-06`: `Camera2DSnapshot` view bounds culling retains interior and edge-intersecting sprites while fully outside sprites emit 0 draw items and 0 batches (15 checks).
- `CAN-01`: `WorldCanvas` (order 0) + `ScreenCanvas` (order 100); moving `Camera2D` moves only `WorldCanvas` projections while `ScreenCanvas` stays fixed; duplicate canvas ID rejected with `ErrorCode::AlreadyExists` (15 checks).
- `CAN-02`: `ProjectEntityHealthBar` projects entity anchor via `Camera2DSystem::WorldToScreen2D` onto `ScreenCanvas`, tracks movement, and hides/omits draws when entity is hidden or destroyed (23 checks).
- `CAN-03`: Offscreen `RenderTarget` compositing across `640x360`, `1280x720`, and `1920x1080` with DPR scaling; rejects reads during rebuild (`InvalidState`) and stale handles post-rebuild (`StaleLease`) (23 checks).
- `CAN-04`: Nested `PushClipRect` computes exact integer intersection, disjoint intersection culls cleanly, `PopClipRect` restores exact parent clip, and 65,540 distinct clip states deduplicate without 16-bit truncation (131,100 checks).
- `BATCH-01`: All 6 permutations (`3!`) of mixed transparent/opaque counterexample produce identical draw order and `LastOrderHash`; transparent items never interleave for texture grouping; depth group validation verified (69 checks).
- `BATCH-02`: Adjacent compatible `Instance2D` sprites merge into 1 batch; material, blend, pipeline, and clip changes break batches with exact reasons (20 checks).
- `BATCH-03`: Adjacent compatible `Vertex2D` meshes merge with accurate base-vertex index relocation matching unbatched vertices; configured capacity limit splits cleanly with `IndexCapacity` (32 checks).
- `BATCH-04`: `SelectTextureSlotVariant` picks `K=4` for 6 available slots (`{4,8}`) and rejects `{8}`-only; `K=2` `A/B/A/C` produces `[A,B,A]` + `[C]` with `texSlot` written only into upload copies while leaving source instances untouched (22 checks).
- `BATCH-05`: Interleaved `InstancedQuad48B` and `IndexedMesh20B` preserve exact draw order and never merge across `clipStateId` boundaries (20 checks).
- `BATCH-06`: 200 instances across a 4096 B `UploadRing` split into 3 ordered chunks (`85 + 85 + 30`); `allowStallReclaim=false` returns `OutOfCapacity` without overwriting in-flight chunk 0 bytes (220 checks).
- `BATCH-07`: Break histogram and full `stateDiffMask` recorded per break; missing clock and `NullDevice` GPU/VRAM metrics reported as `MetricStatus::Unavailable` (never faked as `0`) (16 checks).
- `BATCH-08`: `DebugDraw2D` lines/boxes/circles render in dedicated overlay pass (`canvasOrder = 10000`) without altering gameplay draw order; `SetEnabled(false)` leaves 0 vertices, 0 indices, and 0 debug batches (28 checks).
- `BATCH-09`: 1K/10K/20K/50K tiers + 20K `K+1` stress test verified through `NullDevice` + bounded 2 MiB `UploadRing` with tail-frame sample retention (263,099 checks).

## 6. Known Boundaries & Next Steps

- Scope covers 2D Renderer CPU extraction, state stack, canvas composition, sorting, batching, debug draw, and RHI `NullDevice` + `UploadRing` submission (`DRAW-01..06`, `CAN-01..04`, `BATCH-01..09`) only.
- GPU pixel-level conformance against real Vulkan/WebGL2 backends (`CONF-03`..`CONF-05`) and root `CMakeLists.txt` integration belong to the subsequent backend integration wave.
- `gpuTimeNs` and `vramBytes` are intentionally reported as `MetricStatus::Unavailable` on `NullDevice` rather than fabricated as zero.

## 2026-12-15 · BATCH-04 逐批绑定增量复验

Windows x64、MinGW GCC 15.1、Release、NullDevice。首次直接链接旧构建目录时缺少新版 `WorldManager::Create(unsigned int)`，随后在 `C:/AA/.temp/NovaEngine/fix1215/sprites/native` 使用 `cmake --build . --target nova_renderer_2d --parallel 3` 刷新依赖，按生成的包含路径用 `g++ -std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off -DNDEBUG` 编译 `tests/test_renderer2d.cpp` 并链接该目录的静态库。运行结果见 `C:/AA/.temp/NovaEngine/fix1215/sprites/renderer/test.log`。

19 个用例、394847 项检查、0 失败。BATCH-04 共 43 项，覆盖省略和截短绑定表、纹理错序、错误采样器、次批错误时零提交、修正后提交两批、销毁后拒绝旧句柄。BATCH-09 的 50K 尾帧样本 18.4892 ms，排序 9.5144 ms，记录 `overloaded=1`。并发编译期间的短样本不能判定产品预算。此次未复跑 WASM、真实 GPU 着色器采样及跨后端像素对照。

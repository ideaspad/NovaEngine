# TASK-003-01 Wave 1 Evidence: WebGPU-Style RHI Core, Sync, Null Backend and Render Core

Date: 2026-12-15
Scope: FR-003-01 / TEST-003-01 / E03 covering `DEV-01..06`, `GPU-01..08`,
`BIND-01..05`, `CMD-01..05`, `SYNC-01..05`, `NULL-01..03`, `PASS-01..05`, plus
`SURFACE-01` (surface/swapchain lifecycle) and `CORE-01` (Material,
RenderWorld, core PipelineCache).

Only `engine/rendering/rhi/` and `engine/rendering/core/` were written. Root
`CMakeLists.txt`, `engine/foundation/`, `engine/kernel/`, `engine/scene/`,
`engine/scripting/`, `engine/rendering/rhi/backends/vulkan/`,
`engine/rendering/rhi/backends/webgl2/`, `specs/`, `docs/` and `probes/` were
not edited.

## 1. Deliverables

### RHI (`engine/rendering/rhi/`)

- `device/rhi_types.hpp` / `rhi_types.cpp`: `BackendType`, `DeviceTier` 0–3,
  `Feature` bits, `Limits`, `CapabilityStatus` (`Supported`/`Unsupported`/
  `Unavailable`), `FormatCapabilities`, `AdapterDescriptor`,
  `DeviceRequirements`/`RequirementMismatch`, buffer/texture/usage/stages,
  extents/viewport/rect/color and descriptors.
- `device/handles.hpp`: packed 64-bit generational handles
  (`BufferHandle`, `TextureHandle`, `TextureViewHandle`, `SamplerHandle`,
  `ShaderModuleHandle`, `BindGroupLayoutHandle`, `BindGroupHandle`,
  `PipelineLayoutHandle`, `RenderPipelineHandle`, `FenceHandle`,
  `SwapchainHandle`) embedding 24-bit device epoch + 16-bit slot generation +
  24-bit slot index; `SubmissionToken`; `ResourceKind`.
- `device/resource_table.hpp`, `device/device.hpp`,
  `device/device_base.hpp` / `device_base.cpp`: `IDevice`, `DeviceCaps`,
  `DeviceDesc`, `RenderPipelineInfo`, generic `ResourceTable<Tag, Record>`
  with epoch/generation/stale/cross-device rejection, requirement checking and
  formatted capability mismatch diagnostics, resource tables, sampler cache,
  bind group/pipeline validation, upload ring integration, deferred deletion,
  submission tokens and swapchain/resource destruct order.
- `device/surface.hpp`, `device/release_owner.hpp` / `release_owner.cpp`,
  `device/rhi_types.cpp`: `ISurface`/`SurfaceState`, `SwapchainDesc`,
  `SwapchainImage`, `DeviceReleaseOwner` CPU reference ownership binding with
  owner-thread return and wrong-thread handoff queue.
- `resources/format.hpp` / `format.cpp`: `FormatInfo` and capability table
  (block size/bytes/compressed/depth/stencil/srgb/read/write/sample/blend/
  storage/msaa mask, unknown format `Unavailable`, Tier0 compression
  `Unavailable`).
- `resources/descriptors.hpp` / `descriptors.cpp`: buffer normalization,
  texture normalization + max mip/mip extent/byte size computation, texture
  view normalization/hash, sampler validation/hash, shader module
  normalization.
- `resources/upload_ring.hpp` / `upload_ring.cpp`: bounded alignment-aware
  ring, wrap-around, in-flight segment protection, token reclaim, retire,
  failure without cursor advance.
- `resources/deferred_deletion.hpp` / `deferred_deletion.cpp`: fence-gated
  FIFO deletion queue, duplicate pending ID rejection, cumulative destroyed
  count, bounded capacity with destroyed-record compaction.
- `binding/binding.hpp` / `binding.cpp`: bind group layout validation/sorting/
  hash (four default frequency groups), `BackendBindingRemap` build and
  validation (slot conflicts, binding type mismatch, immutable layout hash,
  per-stage texture limits), immutable bind group entry normalization.
- `binding/pipeline.hpp` / `pipeline.cpp`: vertex format/stride compilation,
  canonical vertex layout hash, blend/depth/color-target/primitive validation,
  `PipelineKey128`.
- `binding/pipeline_cache.hpp` / `pipeline_cache.cpp`: RHI pipeline cache keyed
  by canonical descriptor, same-description reuse, device epoch invalidation.
- `commands/command_stream.hpp` / `command_stream.cpp`: 64-byte aligned linear
  command arena, append without advancement on insufficient capacity, typed
  payloads, ordered decoder (`CommandStreamReader`), command op names.
- `commands/command_encoder.hpp` / `command_encoder.cpp`: `CommandEncoder`,
  frozen `CommandBuffer` (sealed bytes, barriers, usage summary, references,
  hash/ID), Begin/EndRenderPass, SetPipeline/SetBindGroup/SetVertexBuffer/
  SetIndexBuffer/SetViewport/SetScissor, Draw/DrawIndexed, CopyBufferToBuffer/
  CopyBufferToTexture, usage tracking and validation.
- `sync/resource_state.hpp`, `sync/barrier_compiler.hpp` / `barrier_compiler.cpp`,
  `sync/tracker.hpp` / `tracker.cpp`: `(PipelineStage, AccessFlags,
  ResourceLayout)` 3-axis tracker with independent texture mip/layer/aspect
  and buffer byte-range tracking, contents validity, minimal barrier
  derivation, illegal overlap detection, candidate/committed state,
  commit/abort, and compatible barrier merging.
- `backends/null/null_device.hpp` / `null_device.cpp`: `NullDevice` full
  `IDevice` implementation, `NullSurface`, deterministic audit log/stats,
  failure injection, manual completion control, semantic `FormatTrace`
  comparison, first-error capture, zero OS/GPU dependency.
- `rhi.hpp`: umbrella header; `CMakeLists.txt`, `verify.py`, `tests/`
  (`test_harness.hpp`, `test_main.cpp`, `test_device.cpp`,
  `test_resources.cpp`, `test_binding.cpp`, `test_commands.cpp`,
  `test_sync.cpp`, `test_null.cpp`, `purity_probe.cpp`).

### Render core (`engine/rendering/core/`)

- `viewport.hpp` / `viewport.cpp`: logical/reference viewport with independent
  target resolution (`ResolveForTarget`), scaling, scissor clamping, zero-area
  handling.
- `canvas.hpp` / `canvas.cpp`: 2D logical canvas, target scaling, viewport
  rect, logical clip rect intersection, pixel containment.
- `render_target.hpp` / `render_target.cpp`: `RenderTarget` color/depth
  texture/view ownership with partial failure rollback,
  `WindowRenderTargets` resize/rebuild with old resource retirement until
  submission completion.
- `pipeline_cache.hpp` / `pipeline_cache.cpp`: core domain-aware
  `PipelineCache` + `ShaderDomain` (current domains: `Canvas2D`, `PostProcess`,
  `ParticleSimulation`), descriptor keys, device epoch invalidation.
- `render_pipeline.hpp` / `render_pipeline.cpp`: `PassSlot` ordered slots
  (current slots: `PreWorld2D`, `World2DOpaque`, `World2DTransparent`/
  `World2D`, `PostProcess`, `ScreenCanvasUI`/`ScreenUI`, `Overlay`,
  `PresentBlit`), `PassUsage`/`PassUsageList` attachment load/store helpers,
  `Material`, `RenderWorld`, `IRenderPass`, `RenderContext`, `RenderPipeline`
  with stable slot ordering, duplicate rejection, declared-use coverage
  validation against recorded encoder usage, automatic barrier wiring and
  rollback on failure.
- `core.hpp`, `CMakeLists.txt`, `tests/` (`test_harness.hpp`,
  `test_core_main.cpp`, `purity_probe.cpp`).

## 2. Environment and commands

- Windows x64, MinGW GCC/g++ 15.1.0, CMake 3.27.0-rc4, Ninja 1.13.1.
- Emscripten 3.1.41, Node v26.8.1, Python 3.11.0.
- Build root and all artifacts:
  `C:\AA\.temp\NovaEngine\TASK-003-01\rhi-core-20261215\`

Run from `C:\AA\tools\GameEngine`:

```powershell
python -B engine/rendering/rhi/verify.py
```

Exit code 0 (`verification_summary.json`: `"result": "PASS"`). Representative
commands executed by the driver (full logs in
`rhi-core-20261215\logs\`):

```powershell
# Native MinGW x64
cmake -S <root>/cmake_wrapper -B <root>/native -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++
cmake --build <root>/native --target nova_rhi_tests nova_render_core_tests `
  nova_rhi_purity_probe nova_render_core_purity_probe
<root>/native/bin/nova_rhi_tests.exe
<root>/native/bin/nova_render_core_tests.exe
<root>/native/bin/nova_rhi_purity_probe.exe
<root>/native/bin/nova_render_core_purity_probe.exe

# Emscripten wasm32 + Node
emcmake cmake -S <root>/cmake_wrapper -B <root>/wasm -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build <root>/wasm --target nova_rhi_tests nova_render_core_tests `
  nova_rhi_purity_probe nova_render_core_purity_probe
node <root>/wasm/bin/nova_rhi_tests.js
node <root>/wasm/bin/nova_render_core_tests.js
node <root>/wasm/bin/nova_rhi_purity_probe.js
node <root>/wasm/bin/nova_render_core_purity_probe.js

# Standalone headers, dependency closure and negative private SDK injection
g++ -std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti `
  -I engine/foundation -I engine/rendering/rhi -I engine/rendering -fsyntax-only <header probe>
em++ ... -fsyntax-only <combined rhi.hpp + core headers>
g++ ... -I engine/foundation -I engine/rendering/rhi -fsyntax-only <rhi-only probe>
g++ ... -I engine/foundation -I engine/rendering/rhi -I engine/rendering -fsyntax-only <core-only probe>
g++ ... <injected rhi_types.hpp with #include "vulkan/vulkan.h">   # expected nonzero

# Repository checks
python -B scripts/check_docs.py
```

The CMake wrapper under `rhi-core-20261215\cmake_wrapper` includes the
repository's `cmake/NovaFoundation.cmake` and adds the repository's
`engine/rendering/rhi/CMakeLists.txt` and
`engine/rendering/core/CMakeLists.txt`; it does not modify root
`CMakeLists.txt`.

## 3. Results

### Dual-target test counts and parity

| Suite | Native MinGW x64 | Emscripten wasm32 / Node | Parity |
| --- | --- | --- | --- |
| `nova_rhi_tests` (DEV/GPU/BIND/CMD/SYNC/NULL) | 33 cases, 1136 checks, 0 failures, exit 0 | 33 cases, 1136 checks, 0 failures, exit 0 | normalized output identical |
| `nova_render_core_tests` (PASS-01..05, CORE-01) | 6 cases, 278 checks, 0 failures, exit 0 | 6 cases, 278 checks, 0 failures, exit 0 | normalized output identical |
| `nova_rhi_purity_probe` | exit 0 | exit 0 | no forbidden libs/imports |
| `nova_render_core_purity_probe` | exit 0 | exit 0 | no forbidden libs/imports |
| Standalone public headers | 21 RHI + 6 core headers compile with `g++ -Werror` | combined RHI+core probe compiles with `em++ -Werror` | pass |
| Dependency closure | RHI-only probe (foundation + rhi includes) exit 0; core-only probe (foundation + rhi + rendering includes) exit 0 | n/a | pass |
| Negative private SDK injection | injected `#include "vulkan/vulkan.h"` into public `rhi_types.hpp` rejected (exit 1, diagnostic names vulkan) | n/a | pass |
| Link/import purity | native probes import only `KERNEL32.dll`, `msvcrt.dll`; link-map archive refs only `libnova_rhi.a` / `libnova_render_core.a`, `libgcc.a`, `libkernel32.a`, `libmingw32.a`, `libmingwex.a`, `libmsvcrt.a`, `libpthread.a`/`libstdc++.a` | wasm map + JS scans: 0 forbidden matches | zero window/Vulkan/GL/UI libs |
| `scripts/check_docs.py` | exit 0: `OK 142 documents, 7 PRDs, 14 ADRs, 8 specs, 58 requirements, 58 scenarios, 58 tasks, 13 experiments, 446 execution units` | n/a | zero ADR-0012 STL violations |

C++20 was compiled with `-O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti`
via `nova_apply_own_target_options` on both toolchains.

### Per-case checks (identical counts on both targets)

| Case | Checks |
| --- | ---: |
| DEV-01 public RHI surface and type helpers | 15 |
| DEV-02 adapter capability negotiation and mismatch diff | 27 |
| DEV-03 format metadata and capability table | 16 |
| DEV-04 device creation, empty frame and partial failure reclaim | 35 |
| DEV-05 generational handles, stale/cross-device rejection and rebuild | 28 |
| DEV-06 release owner binding and wrong-thread handoff | 27 |
| SURFACE-01 swapchain lifecycle, resize, SurfaceLost and DeviceLost | 47 |
| GPU-01 buffer descriptor normalization and usage capacity | 24 |
| GPU-02 upload range boundaries and rejection without ring advance | 28 |
| GPU-03 texture normalization, mip recomputation and unsupported combos | 37 |
| GPU-04 texture view subresource ranges and independence | 27 |
| GPU-05 sampler validation and normalized content cache | 27 |
| GPU-06 upload ring alignment, wrap, in-flight protection and failure | 42 |
| GPU-07 submission tokens and fence handles | 27 |
| GPU-08 fence-gated deferred deletion three-frame delay and FIFO reclamation | 45 |
| BIND-01 bind group layout validation and BackendBindingRemap | 40 |
| BIND-02 immutable bind groups, type mismatch and reference retention | 40 |
| BIND-03 vertex input compilation and stride bounds | 26 |
| BIND-04 blend and depth state validation | 26 |
| BIND-05 pipeline cache reuse and device rebuild invalidation | 30 |
| CMD-01 linear 64B-aligned command stream append/decode and capacity | 21 |
| CMD-02 render pass boundaries, nesting state and attachment validation | 38 |
| CMD-03 clear and copy command encoding with usage tracking | 59 |
| CMD-04 draw/index range replay and command-localized errors | 67 |
| CMD-05 frozen submission sequence and rejection paths | 37 |
| SYNC-01 subresource/range tracking and illegal overlap rejection | 62 |
| SYNC-02 minimal transition derivation (RAR no-op, RAW/WAR/WAW barriers) | 31 |
| SYNC-03 stage/access masks, visibility and undeclared diagnostics | 16 |
| SYNC-04 compatible barrier merging and conflict preservation | 32 |
| SYNC-05 candidate state commit/abort and retry equivalence | 32 |
| NULL-01 command interpretation, missing pipeline/bind group and trace | 57 |
| NULL-02 injected submit failure, retry equivalence and unreadable data | 33 |
| NULL-03 destroy order, zero live counts and duplicate reclaim diagnostics | 37 |
| PASS-01 ordered PassSlot registration and duplicate rejection | 59 |
| PASS-02 attachment read/write declarations and disabled first clear | 50 |
| PASS-03 offscreen target, next-pass read and feedback loop rejection | 33 |
| PASS-04 viewport scaling, independent targets, zero-area skip and recovery | 62 |
| PASS-05 window render target rebuild and resolved size change | 34 |
| CORE-01 Material, RenderWorld and PipelineCache | 40 |

## 4. Per-item status

| Item | Status | Evidence and counterexample observed |
| --- | --- | --- |
| DEV-01 | Pass | All 21 RHI + 6 core public headers compile standalone; RHI-only include probe proves RHI depends only on Foundation; injected private SDK include into public RHI header fails with diagnostic. |
| DEV-02 | Pass | `CheckDeviceRequirements` verifies backend/features/limits; missing required `RayTracing`, optional `MeshShader`, backend Vulkan and oversized limits produce exact field names/requested/actual and `FormatRequirementMismatch` diagnostic; `NullDevice::Create` rejects with `UnsupportedPlatform` and diagnostic. |
| DEV-03 | Pass | Format table reports block/bytes/compressed/depth/stencil/srgb and sampled/linear/render/blend/storage/read/write/msaa; unknown format and `Format::Undefined` return `Unavailable` with zero caps; BC/ETC2/ASTC unavailable at Tier0. |
| DEV-04 | Pass | Device creation succeeds with default queue semantics; empty sealed command buffer submits token 1 and `WaitIdle` completes it; all-or-nothing and per-allocation failure injection loops reclaim every partial object (`ActiveBlocks()==0`). |
| DEV-05 | Pass | 64-bit handles expose epoch/slot/generation; destroyed handle stale; slot reuse increments generation; forged generation invalid; second device has new epoch and rejects old handles with `CrossContext` both directions. |
| DEV-06 | Pass | `DeviceReleaseOwner` tracks CPU refs; last owner-thread ref destroys via device (`ReturnedToDevice`); wrong-thread last ref queues (`DeferredToOwnerThread`) and only owner flush destroys; wrong-thread flush returns 0; double/unknown release invalid. |
| SURFACE-01 | Pass | Swapchain acquire/present cycles, acquired-image guards, `SurfaceLost` on lost surface, recovery and reconfigure extent with old handles stale, `DeviceLost` blocks mutations but metadata handles remain queryable and new device rejects old handles. |
| GPU-01 | Pass | `NormalizeBufferDesc` distinguishes Vertex/Index usage, resolves Auto memory, rejects empty/unknown usage, zero/oversized/overflow sizes, conflicting map flags and GPUOnly mapping; `CreateBuffer` enforces limits and unsupported StorageBuffer feature. |
| GPU-02 | Pass | `WriteBuffer` accepts last byte exactly at capacity, rejects out-of-bounds/overflow/unwritable buffer, leaves upload ring cursor/usage/upload stats unchanged on rejection and handles ring saturation cleanly. |
| GPU-03 | Pass | 8×8 RGBA8 4-mip array chain gives 8/4/2/1 extents and 680 bytes; BC1 chain 40 bytes; 3D volume bytes recomputed; rejects unknown format, zero/oversize extent, invalid 3D array, excess mips, wrong attachment format, multisampled sampled, non-storage format and unaligned compressed extent. |
| GPU-04 | Pass | Default, mip-slice, array and cube views normalize correctly and preserve texture handle; rejects out-of-range mips/layers, cube view without 6 layers, D3 on 2D, wrong aspect/stale texture; texture with live view refuses destroy until view destroyed. |
| GPU-05 | Pass | Equivalent sampler descriptors return identical handle and backend create count stays 1; different filter creates new sampler; invalid filter/address/compare enums, anisotropy 0/3/32, anisotropy with nearest, compare sampler with linear and out-of-range LOD bias rejected; destruction allows fresh handle. |
| GPU-06 | Pass | Upload ring aligns across 64/32 boundaries, wraps on exhausted tail, rejects overwrite of in-flight segments without cursor/byte corruption, enforces segment capacity, wrong epoch token, size/alignment, retire token attach/double-retire/unknown offset, and reclaims only completed tokens in epoch. |
| GPU-07 | Pass | Submission tokens advance only on success (1,2,3,4); completion is explicit; fence create/get/destroy; injected failure records failure without advancing token; unsealed command buffer rejected without token advance. |
| GPU-08 | Pass | Deferred queue destroys only at completed token, FIFO order, cumulative destroyed count, duplicate pending rejection, capacity/compaction; NullDevice 3-frame delay keeps backend resource alive while handle immediately stale, reclaims once at token3 completion, duplicate reclaim/CollectGarbage causes no double free; FIFO retirement order for two resources verified. |
| BIND-01 | Pass | Layout validation sorts entries, hashes equivalent labels/order identically and changes on visibility; rejects duplicate slot, group≥4, binding≥16, empty visibility, zero count, unknown/storage unsupported types and >16 entries; remap generates flattened/texture/uniform slots, validates conflicting slot, type mismatch, immutable layout hash and per-stage texture limit. |
| BIND-02 | Pass | Bind group creation validates resource kinds against layout (buffer/texture view/sampler type mismatches rejected), duplicate/missing/unknown bindings, buffer range/alignment/limit, stale layout/view and non-sampleable texture usage; stored binding retains buffer/view/sampler against premature destroy until bind group destroyed. |
| BIND-03 | Pass | Vertex layout compiles canonical sorted buffers/attributes, component/byte sizes and stable hash independent of input order; rejects offset+size beyond stride (with attribute position), duplicate locations, duplicate buffer slots, undeclared slot, unknown format, location≥16 and zero stride; pipeline creation uses compiled layout hash. |
| BIND-04 | Pass | Blend/depth validation accepts separate color mask 0 + depth writes; enables validblend on RGBA8Unorm; rejects blend on R32Float, unknown blend factor/op, invalid write mask, depth write/compare without depth attachment, color format as depth, stencil on D32Float, no attachments, >4 color targets and unsupported sample count; device rejects wrong shader stage. |
| BIND-05 | Pass | RHI `PipelineCache` key changes with layout/shader/vertex layout/primitive/depth/blend/target but ignores label; same descriptor hits compiled handle and backend compile count stays 1; new device epoch invalidates old handle (`CrossContext`) and new cache misses once; lost device returns `DeviceLost`. |
| CMD-01 | Pass | Linear 64B-aligned stream appends four typed records in order and decodes exact payloads/offsets; full arena rejects next append with `OutOfCapacity` without cursor/count advance; reset reuses; undersized arena rejects large record with zero advance; truncated reader ends cleanly. |
| CMD-02 | Pass | Duplicate/nested BeginRenderPass and End without start fail; SetPipeline/Draw outside pass fail; legal pass nesting state (`PassIndex`/`PassCount`) queryable; overlapping attachment subresources rejected; stale view, color-as-depth, mismatched extent/sample guards; decoded Begin/SetPipeline/End order verified. |
| CMD-03 | Pass | Clear pass encodes LoadOp Clear payload and usage summary write; CopyBufferToBuffer tracks source read/destination write ranges and rejects bounds, zero size, missing usage, copy inside pass without advancing; CopyBufferToTexture accepts last byte boundary exactly, computes required range/rows, tracks buffer read/texture write, rejects short buffer, bad row stride, origin/mip/layer overflow, missing usage and compressed block misalignment without advancing. |
| CMD-04 | Pass | Draw/DrawIndexed replay exact params via decoder and usage summary records vertex/index ranges; every failure reports command position: draw outside pass, missing pipeline, missing vertex/index buffer, out-of-range/misaligned vertex offset, vertex range out of bounds, index count/offset overflow, invalid index format, missing/incorrect bind group (group index mismatch, group≥maxBindGroups) and scissor/viewport outside target/non-finite rejected. |
| CMD-05 | Pass | Finish seals buffer with hash/ID, subsequent writes fail, second Finish fails, Abort resets; unfinished render pass rejects Finish then recovers after End; resubmitting frozen buffer succeeds with unchanged hash; stale referenced handle rejects Submit without advancing token; unsealed buffer rejected without token advance. |
| SYNC-01 | Pass | Partial buffer upload makes only written bytes valid and whole read fails uninitialized; full write makes whole valid; texture mip0/1 and layer0/1 tracked independently (read/write layouts differ per subresource), unwritten mip/layer read rejected; overlapping read+write texture/buffer use in same scope rejected, disjoint subresource/range use allowed; invalid declarations/range/aspect/structure rejected. |
| SYNC-02 | Pass | Buffer write→read emits 1 RAW barrier with exact Transfer/TransferWrite → AllCommands/MemoryRead masks; read→read emits 0; read→write emits 1 WAR with merged reader frontier; write→write emits WAW; texture Undefined→CopyDst emits TopOfPipe transition, CopyDst→ShaderReadOnly emits exact transition+RAW, same-layout read→read emits 0, read→read layout change and read→write/write→write emit exact layout barriers. |
| SYNC-03 | Pass | Upload→fragment uniform/sample barriers expose exact stage/access visibility masks; after sampling state shows ShaderReadOnly frontier and reader flags; undeclared stage/access/layout, invalid write access, unwritten subresource and unknown handle return positioned diagnostics. |
| SYNC-04 | Pass | Compatible adjacent mip barriers merge into one range including bridge fold (0–3 mips → 1 barrier); non-adjacent mips stay 2; merged vs sequential state application yields identical layouts; conflicting layout/mask/aspect and buffer gap or differing dst access never merge; adjacent buffer ranges merge to 128 bytes. |
| SYNC-05 | Pass | Candidate state is visible but committed stays untouched until `CommitSubmission`; `AbortSubmission` discards candidate and barriers; same scope re-recorded produces byte-identical barriers; failed uninitialized read leaves candidate/committed intact; explicit failed-submit abort keeps old state and retry token/trace parity verified in NULL-02. |
| NULL-01 | Pass | Audit log records deterministic ResourceCreated/SubmissionSucceeded/Command order and barrier/copy entries; `FormatTrace` identical across two fresh devices; missing pipeline/bind group, pipeline attachment mismatch with command positions; copy+barrier trace entries verified. |
| NULL-02 | Pass | Injected submit failure returns error without advancing token or recording success; live handles remain valid; retry same buffer yields same token value 1 as clean baseline; filtered trace and stats (commands/copies/resources) match baseline; tracker abort leaves data unreadable until successful write+commit. |
| NULL-03 | Pass | Destroy order A,C,B recorded in audit; deferred FIFO destruction order verified; duplicate destroy reports `InvalidHandle` and first error/operation (`Buffer`) preserved; out-of-order texture-with-view destroy rejected; all live counts and total resourcesCreated==resourcesDestroyed zeroed; audit has exactly one ResourceDestroyed per resource (no double free). |
| PASS-01 | Pass | Nine passes registered scrambled sort by slot then registration order; duplicate pointer/name rejected; disabled passes skipped; unregister/removal and re-registration work; stale name reuse allowed after unregister; null encoder rejected; uninitialized pipeline returns `InvalidState`. |
| PASS-02 | Pass | Clear+Load pass pair emits 4 commands with 2 barriers (Undefined→ColorAttachment and WAW/hazard) and commits valid content; disabling first clear makes Load fail `InvalidState` with `LastFailedPassName="Load"`, zero commands, aborted tracker; enabling clear recovers; undeclared attachment access, invalid Load declaration without read and unfinished pass all abort with zero commands. |
| PASS-03 | Pass | Offscreen color+depth RenderTarget creates/uses views, clear pass transitions both, next pass sampled read emits ColorAttachment→ShaderReadOnly barrier and committed layout; feedback loop (clear/load attachment + sampled read same subresource) rejected before Execute; target destroy invalidates handles; depth state tracked independently. |
| PASS-04 | Pass | Viewport reference scaling and independent offscreen target resolution do not mutate stored main target; zero target/rect/disabled viewport reports empty and Render skips with zero commands, then recovers when restored; Canvas scale/clip/viewport/empty checks pass; viewport scale/rect/reference invalid inputs rejected. |
| PASS-05 | Pass | WindowRenderTargets resize 800×600→1024×768 creates new 4 resources and invalidates old handles while backend retains old 4 until old submission token completes, then reclaims exactly 4 once; zero extent releases current and later resize recreates; repeated release safe. |
| CORE-01 | Pass | Core `PipelineCache` key deterministic, label-insensitive, changes by domain/depth/blend/vertex layout; same description hits compiled pipeline, different domain misses; Material and RenderWorld validation/accessors pass; device rebuild rejects old pipeline cross-context and new cache compiles once; lost device returns `DeviceLost`. |

## 5. Notes and gaps

- Root `CMakeLists.txt` was intentionally not modified. Integration requires
  adding `add_subdirectory(engine/rendering/rhi)` and
  `add_subdirectory(engine/rendering/core)` after the Foundation include.
  `engine/rendering/core/CMakeLists.txt` links `nova_rhi` and
  `nova_foundation`, and links `nova_kernel` only when that target exists; no
  core header includes Kernel, Scene, UI or platform headers (verified by the
  restricted dependency probe and include scan).
- Public RHI headers live under `device/`, `resources/`, `binding/`,
  `commands/`, `sync/`, `backends/null/` with umbrella `rhi.hpp`, rather than
  a separate `public/` directory; backend isolation is enforced by include
  closure and link purity probes. RHI's `RenderPipelineHandle` /
  `RenderPipelineDesc` is the GPU PSO object from `docs/rhi.md` §2/§5, not
  core's ordered-slot `nova::render::RenderPipeline`; RHI never includes core.
- `NullDevice` is the only implemented backend in this wave; Vulkan 1.3 and
  WebGL2 backends, real WSI, compute pipelines, indirect draws, queries and
  Tier 2/3 extensions remain for separate work packages. Null advertises
  `BaseVertexFirstInst`, query and compressed-texture features while storage
  buffer/texture features remain unavailable through limits/feature checks.
- `DeviceReleaseOwner` implements CPU reference ownership binding and
  wrong-thread transfer queue; actual OS thread-affinity enforcement requires
  platform/backend thread identity in later integration. Tests are
  single-threaded (including wasm32).
- Core Wave 1 implements the ordered-slot `IRenderPass` scheduler plus
  declared-use enforcement for recorded attachment/copy/draw usages and
  automatic 3-axis barriers. Resource aliasing, transient allocation and
  multi-queue synchronization were outside this test.
- `NullDevice` audit log is a fixed 1024-event inline buffer for deterministic
  tests; no GPU golden images, throughput measurements, ASan/UBSan or real
  driver validation layers were run.
- Shared task tables in `specs/` and `docs/` remain untouched for the
  Integration Lead to update after review.

## 2026-12-15 follow-up for the 2D pass scheduler

The original tables describe the earlier run. The current scheduler has
seven slots. Slot ID 1 and shader domain ID 1 are retired and rejected.
The tests retain nine pass registrations, including two opaque passes to
verify stable order and selective disabling. They exercise cache separation
between canvas and postprocessing along with invalid-domain rejection.

The Windows x64 MinGW check rebuilt the five render core sources and
`tests/test_core_main.cpp` with C++20, warnings as errors, no exceptions
or RTTI, and linked the existing `libnova_rhi.a` and `libnova_foundation.a`
from `C:/AA/.temp/NovaEngine/TASK-003-01/rhi-core-20261215/native/`.
All six cases passed, 282 checks and zero failures. See
`C:/AA/.temp/NovaEngine/fix1215/rhi/core-2d.log`. This isolated NullDevice
run excludes a clean rebuild of the archives, wasm and real hardware.

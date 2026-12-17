# TASK-003-02 Evidence: Three-Backend RHI Conformance & Golden Image Verification (`CONF-01`..`CONF-05`)

Date: 2026-12-15
Scope: `tests/rhi/` only (strict parallel isolation; no modifications to
`CMakeLists.txt`, `engine/`, `tools/`, `specs/`, `docs/`, `probes/`, or
`tests/runtime/`).

All build outputs, HTML/JS/WASM artifacts, live render images, diff images,
Chrome profile and logs are out-of-repo under:
`C:/AA/.temp/NovaEngine/TASK-003-02/conformance-20261215/`

## 1. Deliverables

- `tests/rhi/golden_manifest.json`: pre-registered batch
  `m2-rhi-conformance-20261215-v1`, 64x64 RGBA8Unorm scene definitions,
  per-scene `maxChannelDiff` / `maxDiffPixels`, canonical reference SHA-256
  hashes and expected corner/sample colors for Scene A/B/C and recovery.
- `tests/rhi/conformance_common.hpp`: shared zero-STL reference image
  generators, RGBA diff metric, command/pass trace counter, PPM/RGBA writers,
  RHI resource/pipeline/scene command helpers, CONF-02 valid/invalid sequences,
  and CONF-04 in-flight destroy stress loop used by all three backends.
- `tests/rhi/conformance_native.cpp`: native **Null + Vulkan 1.3** conformance
  runner (scenes A/B/C offscreen render + readback + `.rgba`/`.ppm` writes,
  CONF-02 trace/error parity, 12-frame dynamic destroy stress, swapchain
  resize/recreate, simulated DeviceLost + rebuild + first-frame comparison,
  validation-layer negative injection mode).
- `tests/rhi/conformance_webgl2.cpp`: Emscripten wasm32 **Null + WebGL2**
  runner with live Headless Chrome execution, real `WEBGL_lose_context`
  loss/restore across browser event turns, scene/readback/stress checks and
  base64 artifact export.
- `tests/rhi/CMakeLists.txt`: native `rhi_conformance_native` and Emscripten
  `rhi_conformance_webgl2` targets (zero-STL flags via
  `nova_apply_own_target_options`).
- `tests/rhi/verify.py`: manifest policy/tamper guard, SPIR-V build
  (`glslangValidator` + `spirv-val`), native/wasm builds, Headless Chrome HTTP
  harness, artifact/diff/report generation, negative checks, docs/STL checks
  and `verification_summary.json`.
- `tests/rhi/evidence.md`: this report.

## 2. Environment and exact commands

- Windows 10 x64 (`10.0.19045`), NVIDIA GeForce RTX 2070 (Vulkan 1.3 backend
  adapter `NVIDIA GeForce RTX 2070`, driver string from backend
  `driver=2605056000`), Headless Google Chrome `158.0.8127.108`.
- WebGL2 live context: `WebGL 2.0 (OpenGL ES 3.0 Chromium)`, GLSL ES 3.00,
  unmasked renderer
  `ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 (0x00001F02) Direct3D11 vs_5_0 ps_5_0, D3D11)`.
- Vulkan SDK `C:/AA/.temp/NovaEngine/tools/vulkan-sdk-1.4.363.1`
  (`Glslang Version: 11:16.6.0`), validation layer
  `VK_LAYER_KHRONOS_validation` active (`validation=1`), VMA 3.0.1 header
  SHA-256 `087975b663fb5e5c0fd0ff9aac7f9fd5a0fada72f8d1f65b6bd8fcfd3a388359`.
- Emscripten `3.1.41` (`71634e036d20209a5d81c2b2171e145b44de1e12`), MinGW
  `g++` 15.1.0, CMake 3.27.0-rc4, Ninja 1.13.1, Python 3.11.0.

Run from `C:\AA\tools\GameEngine`:

```powershell
python -B tests/rhi/verify.py `
  --output C:/AA/.temp/NovaEngine/TASK-003-02/conformance-20261215
```

Result: **exit 0, `RESULT PASS`** (`verification_summary.json` `"result": "PASS"`).

Representative underlying commands (full logs under `conformance-20261215/logs/`):

```powershell
# SPIR-V shaders
glslangValidator.exe -V --target-env vulkan1.3 solid.vert -o solid.vert.spv
spirv-val.exe --target-env vulkan1.3 solid.vert.spv
# ... solid.frag, depth.vert, quadrant.vert, quadrant.frag, textured.vert, textured.frag

# Native Null + Vulkan build/run
cmake -S <root>/cmake_wrapper -B <root>/native -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_CXX_COMPILER=g++ -DCMAKE_EXPORT_COMPILE_COMMANDS=ON `
  -DNOVA_VMA_INCLUDE=<vma> -DVulkan_INCLUDE_DIR=<sdk>/Include `
  -DVulkan_LIBRARY=<sdk>/Lib/vulkan-1.lib
cmake --build <root>/native --target rhi_conformance_native
<root>/native/bin/rhi_conformance_native.exe `
  --spv-dir <root>/shaders --artifacts <root>/artifacts/vulkan
# Validation negative injection (expected exit 1 + non-zero errors)
<root>/native/bin/rhi_conformance_native.exe --validation-negative

# Emscripten wasm32 Null + WebGL2 build/run in Headless Chrome
emcmake cmake -S <root>/cmake_wrapper -B <root>/wasm -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build <root>/wasm --target rhi_conformance_webgl2
chrome.exe --headless=new --enable-webgl --ignore-gpu-blocklist --no-first-run `
  --no-default-browser-check --disable-background-networking `
  --user-data-dir=<root>/chrome-profile http://127.0.0.1:<port>/

# Manifest tamper/widening negative (expected exit 1)
python -B tests/rhi/verify.py --manifest-only --manifest <negative>/manifest_widened.json
# Diff CLI negative (expected exit 1 + diff ppm)
python -B tests/rhi/verify.py --compare-only --scene scene_a `
  --left <negative>/negative_channel_perturbed.rgba `
  --right <root>/artifacts/golden/golden_scene_a.rgba `
  --diff-out <negative>/negative_cli_channel_diff.ppm --report-out <negative>/report.json

# Repository checks
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

Both targets compiled with
`-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti` (verified from
`compile_commands.json`); zero-STL scan of `tests/rhi/*.cpp/*.hpp` reports 0
issues.

## 3. Results by item

### CONF-01 — Pre-registered golden manifest and tamper/widening guard

- Batch `m2-rhi-conformance-20261215-v1`: 64x64 RGBA8Unorm, canonical hashes:
  - `scene_a`: `f5c29d3e9733016341cc2bdd352e81f1947ed18035e04dd516ced3431bde2d1e`
    (`maxChannelDiff=2`, `maxDiffPixels=32`)
  - `scene_b`: `9194843f7c8c09aa420b8e69410afc73098f61b4601b445d30af37a77043e385`
    (`maxChannelDiff=2`, `maxDiffPixels=32`)
  - `scene_c`: `e968b658f3392b928f063c74da0cc8358f95a535c1ab1ac11bbbeb83150189b9`
    (`maxChannelDiff=3`, `maxDiffPixels=512`)
  - `recovery`: `scene_a`, `maxChannelDiff=2`, `maxDiffPixels=32`
- Reference generators in `verify.py` reproduce the pinned hashes exactly.
- Negative tamper/widening check: copy with `scene_a.maxChannelDiff` widened
  from `2` to `4` under the same batchId is rejected by the real CLI
  (`--manifest-only`) exit 1:
  `MANIFEST_REJECTED manifest scene 'scene_a' field 'maxChannelDiff' tampered/widened for batchId 'm2-rhi-conformance-20261215-v1': got 4, pinned 2 (register a new batchId)`.
- Unregistered new batchId with widened tolerance is also rejected
  (`rejected unregistered batchId ...`). Tolerance changes require registering
  a new batchId in `verify.py`'s pinned policy.

### CONF-02 — Three-backend command/pass trace and illegal command parity

The exact same shared RHI command sequence (valid: barrier + buffer copy +
two clear/draw render passes; invalid: draw without pipeline and Finish with
open pass) was executed on Null, Vulkan 1.3 and WebGL2.

| Semantic trace field | Null | Vulkan | WebGL2 |
| --- | ---: | ---: | ---: |
| beginPass / endPass | 2 / 2 | 2 / 2 | 2 / 2 |
| setPipeline | 2 | 2 | 2 |
| setBindGroup | 0 | 0 | 0 |
| setVertexBuffer | 2 | 2 | 2 |
| setViewport / setScissor | 2 / 2 | 2 / 2 | 2 / 2 |
| draw | 2 | 2 | 2 |
| copyBufferToBuffer | 1 | 1 | 1 |
| barriers | 1 | 1 | 1 |
| total commands | 15 | 15 | 15 |

Invalid command results (identical across all three backends):

| Invalid case | Null (code, position) | Vulkan (code, position) | WebGL2 (code, position) |
| --- | --- | --- | --- |
| `draw_without_pipeline` | `(8 InvalidState, 2)` | `(8 InvalidState, 2)` | `(8 InvalidState, 2)` |
| `unfinished_pass` (Finish) | `(8 InvalidState, 2)` | `(8 InvalidState, 2)` | `(8 InvalidState, 2)` |

Both backends also accepted the valid sequence and rejected the invalid
sequences with status `REJECTED` (`CONF02_*` lines in
`native_output.txt` / `webgl2_output.txt`).

### CONF-03 — Real Vulkan vs WebGL2 pixel comparison, golden and diff images

Readback is tightly packed top-left RGBA8 (64x64 = 16,384 bytes) from
non-MSAA RGBA8Unorm offscreen targets; Vulkan uses `VkBufferImageCopy` readback,
WebGL2 uses FBO `glReadPixels` with a single row flip.

Per-channel / differing-pixel table (both backends independently tested
against the mathematical reference and against each other):

| Comparison | maxChannelDiff | diffPixels | Allowed (channel / pixels) | Result |
| --- | ---: | ---: | --- | --- |
| Vulkan scene_a vs golden | 0 | 0 | 2 / 32 | PASS |
| WebGL2 scene_a vs golden | 0 | 0 | 2 / 32 | PASS |
| Vulkan vs WebGL2 scene_a | 0 | 0 | 2 / 32 | PASS |
| Vulkan scene_b vs golden | 0 | 0 | 2 / 32 | PASS |
| WebGL2 scene_b vs golden | 0 | 0 | 2 / 32 | PASS |
| Vulkan vs WebGL2 scene_b | 0 | 0 | 2 / 32 | PASS |
| Vulkan scene_c vs golden | 1 | 480 | 3 / 512 | PASS |
| WebGL2 scene_c vs golden | 1 | 480 | 3 / 512 | PASS |
| Vulkan vs WebGL2 scene_c | 0 | 0 | 3 / 512 | PASS |
| Vulkan recovery pre vs post | 0 | 0 | 2 / 32 | PASS |
| Vulkan recovery post vs golden | 0 | 0 | 2 / 32 | PASS |
| WebGL2 recovery pre vs post | 0 | 0 | 2 / 32 | PASS |
| WebGL2 recovery post vs golden | 0 | 0 | 2 / 32 | PASS |

Scene observations:

- Scene A (four-corner colored quad + two-pass offscreen resampling): exact
  corner colors TL `(255,0,0,255)`, TR `(0,255,0,255)`, BL `(0,0,255,255)`,
  BR `(255,255,0,255)` on both backends; 0 channel diff everywhere (orientation
  and UV parity exact).
- Scene B (near green quad in front of far red quad, depth test enabled):
  corner `(255,0,0,255)`, near center `(0,255,0,255)` on both backends; 0 diff.
- Scene C (transparent alpha blend + `[8,32)x[8,28)` scissor clip): outside
  scissor background `(40,80,120,255)` exact; inside scissor both backends
  produce `(122,66,111,127)` vs reference `(122,66,111,128)` (alpha 127 vs
  128, `maxChannelDiff=1` on the 480 clipped pixels, within pre-registered
  3/512 tolerance); Vulkan vs WebGL2 are byte-identical (0 diff).

Diff-image / negative checks:

- Every comparison wrote a P6 PPM diff image under `artifacts/diff/` (12,301
  bytes each for 64x64) and a JSON report `artifacts/diff_report.json`.
- Controlled negative 1 (one pixel channel perturbed beyond tolerance): pixel
  `(10,10)` red channel `255 -> 0` relative to reference gives
  `maxChannelDiff=255`, `diffPixels=1`, `passed=false`,
  `negative_channel_exceeds_tolerance_diff.ppm` non-empty (1 nonzero diff pixel).
- Controlled negative 2 (differing pixels exceed `maxDiffPixels` while within
  channel tolerance): 132 top-right green pixels `R 0 -> 1` give
  `maxChannelDiff=1 <= 2`, `diffPixels=132 > 32`, `passed=false`, non-empty
  `negative_exceeds_diff_pixels_diff.ppm` (132 nonzero diff pixels).
- CLI-level negative diff invocations (`verify.py --compare-only`) on both
  perturbed images exit `1` with `COMPARE_FAILED` and write non-empty diff PPMs
  (`negative_cli_channel_diff.ppm` 12,301 bytes / 1 nonzero pixel;
  `negative_cli_pixels_diff.ppm` 12,301 bytes / 132 nonzero pixels).
- Artifacts: actual `vulkan_scene_{a,b,c}.{rgba,ppm}`,
  `webgl2_scene_{a,b,c}.{rgba,ppm}`, recovery pre/post images, golden images and
  diff images under `artifacts/`.

### CONF-04 — Dynamic destroy stress and validation/leak gates

12 repeated frames created and submitted buffers, textures, views, samplers,
bind groups/layouts, pipelines/layouts, then destroyed all of them immediately
after Submit while the submission token was still in flight, followed by
completion and count checks.

| Backend | Frames | Max pending deferred | Live counts (buffers/textures/views/samplers/shaders/bind groups/layouts/pipeline layouts/pipelines) | Pending after | Validation / GL | Allocator blocks / bytes |
| --- | ---: | ---: | --- | ---: | --- | --- |
| Null | 12 | 11 | all 0 | 0 | N/A | 0 / 0 |
| Vulkan 1.3 | 12 | 11 | all 0 | 0 | errors=0, warnings=0 | 0 / 0 (VMA allocations=0, blocks=0) |
| WebGL2 | 12 | 0 (synchronous Submit completes immediately) | all 0 | 0 | `PollGlError()==0` | 0 / 0 |

- Vulkan validation was active with `VK_LAYER_KHRONOS_validation` on both the
  primary session (`errors=0 warnings=0 vmaAllocations=0 vmaBlocks=0
  pipelineBuilds=8 imageBarriers=15 bufferBarriers=15 presents=2`) and rebuilt
  session (`errors=0 warnings=0 vmaAllocations=0 vmaBlocks=0
  pipelineBuilds=18 imageBarriers=42 bufferBarriers=40 presents=1`).
- Real validation negative injection (`--validation-negative`, deliberately
  omitting the buffer WAW dependency via the Vulkan backend's test hook):
  runtime output `SYNC-HAZARD-WRITE-AFTER-WRITE`, summary
  `CONF04_VALIDATION_NEGATIVE errors=1 warnings=0 hazards=1 gate=FAIL`,
  `VALIDATION_GATE_FAIL errors=1 warnings=0`, process exit `1`. This proves the
  validator is active and an error gate is enforced.
- Gate policy unit check: `validation_gate(0,0)=true`; `(1,0)`, `(0,1)`,
  `(1,1)` all rejected, so both validation **errors > 0** and **warnings > 0**
  fail the gate.
- Foundation allocator active counts/bytes and invalid deallocations are `0` at
  the final teardown for all three backends (`CONF04_ALLOC` lines).

### CONF-05 — Cross-backend recovery, swapchain and old-epoch rejection

- **Vulkan 1.3**:
  - Swapchain created 320x240 (3 images), two presented frames, window and
    swapchain resized/recreated to 512x384; old swapchain texture/view handles
    rejected after reconfigure (`oldSwapchainHandlesRejected=1`
    `swapchainResized=1`).
  - Simulated DeviceLost (`VulkanProbe::PrepareLoss` + `SimulateDeviceLost`):
    `IsLost=1`, `GetEpoch()=0`, old handles rejected, old command buffer submit
    and `CreateBuffer` both return code `13` (`DeviceLost`), `WaitIdle` returns
    `DeviceLost`.
  - Rebuilt device (`oldEpoch=2 -> newEpoch=3`) rejects all pre-loss buffer/
    texture/view/shader/pipeline/layout/command handles (`CrossContext`);
    recreated swapchain at 512x384 and presented a frame; first rendered frame
    after recovery vs pre-loss Scene A frame: `maxChannelDiff=0 diffPixels=0`;
    post-recovery vs golden: `0 / 0`.
- **WebGL2**:
  - Real `WEBGL_lose_context.loseContext()` triggered from the browser context
    with `webglcontextlost`/`webglcontextrestored` events observed
    (`lostEvent=true`, `restoredEvent=true`).
  - While lost: `IsContextLost=1`, `IsLost=1`, old handles rejected, old command
    buffer submit code `13` (`DeviceLost`), `CreateBuffer` code `13`.
  - After restore: `FinishContextRestoreForTest` re-makes context current,
    generation `2`, `oldEpoch=2 -> newEpoch=3`; all old-epoch handles rejected
    with `CrossContext`; first rendered frame after recovery vs pre-loss frame:
    `maxChannelDiff=0 diffPixels=0`; vs golden `0 / 0`; `PollGlError()==0`.

## 4. Artifacts and repository checks

- `verification_summary.json` — pass/fail summary, environment, trace tables,
  stress/validation/recovery counters, manifest guard result.
- `artifacts/{vulkan,webgl2}/` — actual `.rgba` and `.ppm` scene/recovery images
  (`vulkan_recovery_pre/post` are the first Scene A frames before loss and after
  rebuild).
- `artifacts/golden/` — canonical reference `.rgba`/`.ppm` matching manifest
  SHA-256 hashes.
- `artifacts/diff/` — 12,301-byte P6 diff PPMs for every comparison plus
  `artifacts/diff_report.json` (metrics, tolerances, worst pixel, paths).
- `artifacts/negative/` — perturbed actual images, diff PPMs, JSON reports and
  `negative_diff_cli_results.json` for the controlled negative checks.
- `negative/` — widened and unregistered-batch manifest copies and rejection
  logs.
- `native_output.txt`, `webgl2_output.txt`, `webgl2_result.json`,
  `logs/` — raw command outputs, validation-negative output, build/Chrome logs.
- `python scripts/check_docs.py`: exit 0,
  `OK 142 documents, 7 PRDs, 14 ADRs, 8 specs, 58 requirements, 58 scenarios, 58 tasks, 13 experiments, 446 execution units`
  (zero ADR-0012 STL violations).
- `python -B -m unittest discover -s scripts -p "test_*.py"`: exit 0,
  `Ran 43 tests ... OK`.

## 5. Boundaries

- **Desktop Windows host only**: Vulkan 1.3 on NVIDIA RTX 2070 and WebGL2 in
  Headless Google Chrome (`ANGLE` D3D11 on the same RTX 2070) are verified.
  WeChat physical devices, WeChat mini-game runtime, mobile GPUs, and
  Chrome/ANGLE vs WeChat X5 differences are **not** covered by this run and
  require a separate device pass.
- Null has no pixel output; pixel checks (CONF-03/CONF-05) are N/A on Null,
  while command/validation/lifetime checks (CONF-02/CONF-04) cover all three
  backends.
- Vulkan DeviceLost is simulated through the backend's existing test friend
  hook (`VulkanProbe::PrepareLoss`/`SimulateDeviceLost`, same hook used by its
  own VK-12 verification), not a real GPU hang or physical device removal.
  WebGL2 uses the real `WEBGL_lose_context` extension and real browser events.
- WebGL2 `Submit` executes synchronously, so its observed
  `maxPendingDeferred` is `0` (resources are still created/submitted/destroyed
  in repeated frames and `PollGlError()` is checked); Null/Vulkan observe
  `maxPendingDeferred=11`.
- The Vulkan validation gate was exercised with a real validation error
  (`SYNC-HAZARD-WRITE-AFTER-WRITE`); a real validation **warning** was not
  induced, so warnings > 0 rejection is enforced by the runner's
  `errors==0 && warnings==0` checks and the `verify.py` gate policy unit check.
- Scene C uses the pre-registered tolerance (`maxChannelDiff=3`,
  `maxDiffPixels=512`) because the alpha output is 127 on the blended region
  vs the mathematical reference 128 on both GPU backends; the two real
  backends match each other byte-for-byte (0 diff).
- Full frame scheduling, compute Tier1, multisample/odd-row-width/font/texture
  cross-backend cases are outside this three-scene `CONF-01`..`CONF-05` batch.
  Golden tolerance changes require a new registered `batchId`; widening the
  existing batch is rejected by design.

### CONF-03 extension, 2026-12-15 — WebGL2 direct index buffers

The previous valid command trace used two non-indexed draws. The original
WebGL2 backend first bound every new buffer to ARRAY_BUFFER. On RTX 2070
(Chrome WebGL2, ANGLE D3D11), binding that buffer as an element array then
failed during the first Uint16 draw with GL_INVALID_OPERATION (0x0502),
both before and after context restoration. The original log is in
`C:/AA/.temp/NovaEngine/fix1215/rhi/run-m7qcyzlt/rhi_conformance_webgl2.json`.

The backend now allocates index buffers with ELEMENT_ARRAY_BUFFER, restores
the prior VAO binding and uses COPY_WRITE_BUFFER and COPY_READ_BUFFER for
transfers. The regular `python -B tests/rhi/verify.py` WebGL2 scene A path
requires two guard indices, firstIndex=2, byte-for-byte index readback,
Uint16 and Uint32 strip draws, and a non-indexed sampling pass. It repeats
after context restoration. The new indexed path additionally requires exact
scene A pixels. Existing cross-backend thresholds remain unchanged.

The isolated comparison logged both phases at exit 0 for the fixed backend,
four successful indexed draws and exact scene A and recovery images in
`index_fixed.json` in the same directory. The CMake wrapper timed out at
300 s. Ninja finished linking the two targets at 309 s and 311 s. The browser
comparison resumed from those binaries. The integrated backend sources
match the tested files byte for byte (SHA-256 prefixes `9caeb58c` and
`66474da9`). A fresh integrated build, other GPUs and mini-game hosts
were not exercised in this run. Mixed index/vertex usage rejection was
reviewed in source only.

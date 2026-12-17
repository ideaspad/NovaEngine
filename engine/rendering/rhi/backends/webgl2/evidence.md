# TASK-003-01 Wave 4 Evidence: WebGL2 Backend (`GL-01`..`GL-11`)

Date: 2026-12-15
Scope: `engine/rendering/rhi/backends/webgl2/` only (strict parallel isolation).
No changes were made to `CMakeLists.txt`, `engine/rendering/rhi/CMakeLists.txt`,
`engine/rendering/rhi/device/*`, `engine/rendering/core/*`, `specs/`, `docs/`,
`probes/`, `tests/`, or the Vulkan/camera worktrees.

All build outputs, HTML/JS/WASM artifacts, Chrome profile, logs and readback
JSON live out-of-repo under:
`C:/AA/.temp/NovaEngine/TASK-003-01/webgl2-20261215/`

## 1. Deliverables

- `webgl2_device.hpp`: public `WebGL2Device : public DeviceBase` API, POD
  descriptors/inspection structs and `Create`/`IsPlatformSupported`. This
  header contains **no** GL/Emscripten/STL include or token and compiles
  standalone on both `g++` and `em++`.
- `webgl2_internal.hpp`: private backend state (`Impl` entries, state cache,
  binding snapshot, draw state) with no GL/Emscripten/STL includes.
- `webgl2_device.cpp`: context creation + dynamic limit probing into
  `DeviceCaps`/`Limits`; format table mapping; buffer/texture/sampler/shader/
  pipeline lifecycle; two-stage GLSL ES 300 compile/link with source-line
  diagnostics; program reflection; `RecompilePipeline` atomic candidate swap;
  explicit state cache (blend/depth/cull/scissor/viewport/program/color mask/
  depth mask); real `WEBGL_lose_context` loss/restore with device epoch
  rotation and table/ring reset; native-host unavailable stubs.
- `webgl2_commands.cpp`: `Submit`/`CommandBuffer` translation, render pass FBO
  cache + completeness check, clear/copy/draw, bind group layout snapshot from
  `BackendBindingRemap`, GL reflection-driven texture unit/sampler/UBO binding,
  VAO attribute pointer + explicit divisor setup, buffer/texture readback and
  upload, `ValidateFramebufferAttachments`, `ReflectUniformBlock` /
  `ValidateUniformBlockLayout`, D32Float/D24S8 depth mapping.
- `tests/webgl2_test_harness.hpp`, `tests/webgl2_test_main.cpp`: Emscripten
  WASM test harness with `nova_webgl2_phase1` / `nova_webgl2_phase2` entry
  points and all `GL-01`..`GL-11` cases.
- `tests/header_probe.cpp`: native standalone public-header compile/link/run
  probe (expects clean UnsupportedPlatform on native host).
- `CMakeLists.txt`: `nova_rhi_webgl2` static library, `nova_webgl2_tests`
  Emscripten modularized executable, native `nova_rhi_webgl2_header_probe`.
- `verify.py`: dual-target build driver (Emscripten wasm32 + native g++),
  local HTTP result server, Headless Chrome runner, readback assertions,
  public-header standalone/negative checks, `check_docs.py` and scripts
  unittest checks.

## 2. Environment and exact commands

- Windows 10 x64 (`10.0.19045`), Headless Google Chrome `158.0.8127.108`
  (`C:\Program Files\Google\Chrome\Application\chrome.exe`).
- Emscripten `3.1.41` (`71634e036d20209a5d81c2b2171e145b44de1e12`), MinGW
  `g++` 15.1.0, CMake 3.27.0-rc4, Ninja 1.13.1, Python 3.11.0.
- Live WebGL2 context (from `result.json` / `GL01_*`):
  - `GL_VERSION`: `WebGL 2.0 (OpenGL ES 3.0 Chromium)`
  - `GL_SHADING_LANGUAGE_VERSION`: `WebGL GLSL ES 3.00 (OpenGL ES GLSL ES 3.00 (OpenGL ES GLSL ES 3.0 Chromium))`
  - `GL_VENDOR`/`GL_RENDERER` (WebGL masked): `WebKit` / `WebKit WebGL`
  - Unmasked via `WEBGL_debug_renderer_info`:
    `Google Inc. (NVIDIA)` / `ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 (0x00001F02) Direct3D11 vs_5_0 ps_5_0, D3D11)`

Run from `C:\AA\tools\GameEngine`:

```powershell
python -B engine/rendering/rhi/backends/webgl2/verify.py `
  --output C:/AA/.temp/NovaEngine/TASK-003-01/webgl2-20261215
```

Result: **exit 0, `RESULT PASS`**.

Representative commands executed by `verify.py` (full logs in
`webgl2-20261215/logs/`):

```powershell
# Emscripten wasm32
emcmake cmake -S <root>/cmake_wrapper -B <root>/wasm -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build <root>/wasm --target nova_webgl2_tests

# Native header probe
cmake -S <root>/cmake_wrapper -B <root>/native -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++
cmake --build <root>/native --target nova_rhi_webgl2_header_probe
<root>/native/bin/nova_rhi_webgl2_header_probe.exe

# Headless Chrome real WebGL2 execution (served on 127.0.0.1, isolated profile,
# result POSTed back to the local Python server)
chrome.exe --headless=new --enable-webgl --ignore-gpu-blocklist --no-first-run `
  --no-default-browser-check --disable-background-networking `
  --user-data-dir=<root>/chrome-profile http://127.0.0.1:<port>/

# Standalone public header on g++ and em++ (restricted include paths)
g++ -std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti `
  -I engine/foundation -I engine/rendering/rhi -I engine/rendering/rhi/backends/webgl2 `
  -fsyntax-only header_probes/public_header_probe.cpp
em++ <same flags>

# Negative control: injected #include <GLES3/gl3.h> into a public header copy
# is rejected by both scanner and g++ (exit 1).

# Repository checks
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

## 3. Live test results (Headless Chrome, real WebGL2)

Summary:
`NOVA_WEBGL2_TESTS summary cases=11 checks=496 failures=0 failed_cases=0`
`NOVA_WEBGL2_TESTS PASS`
Phase1 exit `0` (458 checks), Phase2 exit `0`; real
`webglcontextlost`/`webglcontextrestored` events both observed (`lost=True`,
`restored=True`); browser JS error `null`.

| Case | Checks | Status |
| --- | ---: | --- |
| GL-01 context probe and dynamic limits | 41 | PASS |
| GL-02 buffer mapping, readback and WASM heap growth | 21 | PASS |
| GL-03 texture uploads and pixel alignment | 75 | PASS |
| GL-04 framebuffer construction and attachment validation | 31 | PASS |
| GL-05 texture unit assignment and limit failure | 18 | PASS |
| GL-06 std140 uniform block layout validation | 34 | PASS |
| GL-07 shader compile/link diagnostics and program preservation | 56 | PASS |
| GL-08 VAO instancing and divisor reset | 23 | PASS |
| GL-09 coordinate translation and two-pass resampling | 67 | PASS |
| GL-10 state cache, blending and invalidation | 53 | PASS |
| GL-11 context loss, old-epoch rejection and restore | 77 | PASS |

### Probed raw GL limits (`GL01_LIMITS`)

```
tex2d=16384 cube=16384 tex3d=2048 arrayLayers=2048
texUnits=16 vertexTexUnits=16 combinedUnits=32
colorAttachments=8 drawBuffers=8 vertexAttribs=16
uniformBlockSize=65536 uniformBufferBindings=24 uboOffsetAlignment=256
renderbufferSize=16384 samples=8 varyingVectors=30
vertexUniformVectors=4095 fragmentUniformVectors=1024
maxElementIndex=4294967294 maxElementIndices=2147483647 maxElementVertices=2147483647
drawingBuffer=65x37
```

`DeviceCaps` is populated from these probes: `Tier0`, `Feature::None`,
`maxTextureDimension2D=16384`, `maxTextureDimension3D=2048`,
`maxTextureArrayLayers=2048`, `maxBindingsPerBindGroup=24`,
`maxSampledTexturesPerShaderStage=16` (min of vertex/fragment units),
`maxColorAttachments=8`, `maxVertexAttributes=16`, `maxVertexBuffers=8`
(encoder capacity min), `maxBufferSize=maxElementIndex+1=4294967295`,
`maxUniformBufferBindingSize=65536`,
`minUniformBufferOffsetAlignment=256`, storage/compute/push/bindless all `0`.
RHI logical group count remains `maxBindGroups=4` (Global/Pass/Material/Draw).
No GL limit is a hardcoded assumed value.

### Key readbacks / logs

- GL-02 heap growth: `GL02_HEAP_GROWTH before=16777216 after=101384192 grew=1`
  after a 96 MiB page-touched allocation/free; post-growth buffer upload,
  buffer readback via refreshed `HEAPU8` and a 2D texture upload all pass.
- GL-03: `GL03_R8_5x5_TL=(1,127,127,255)`, `GL03_R8_5x5_BR=(45,127,127,255)`,
  `GL03_RGBA8_TL=(255,0,0,255)`, `GL03_RGBA8_BR=(255,255,0,255)`;
  `LastUnpackAlignment` transitions `1 -> 1 -> 4` for 5x5 R8, 7x3 R8 and
  2x2 RGBA8 uploads.
- GL-04: `GL04_TL=(255,0,0,255)`, `TR=(0,255,0,255)`, `BL=(0,0,255,255)`,
  `BR=(255,255,0,255)` (color+depth FBO via `glReadPixels`); mismatched
  extent/depth/color/duplicate/empty attachments rejected before draw with
  `PollGlError()==0`.
- GL-05: `GL05_MULTITEX_CENTER=(255,255,0,255)`, limit failure
  `sampledMax=16 requested=17 errorCode=4 (OutOfCapacity)`.
- GL-06: `GL06_BLOCK dataSize=96 fields=2 binding=0`, fields
  `M offset=0 size=64 matrixStride=16` and
  `tint offset=64 size=32 arrayStride=16`, UBO render center
  `(223,127,127,255)` (tolerance 2 around expected `(223.1,127.5,127.5,255)`),
  all negative layout/alignment/binding-size cases rejected with no GL error.
- GL-07: compile diagnostic
  `ERROR: 0:4: 'missingSymbol' : undeclared identifier [source line 4: gl_Position = vec4(aPos, 0.0, missingSymbol);]`;
  link diagnostic reports varying type mismatch; failed recompile/link keeps
  the previous program and renders blue until valid recompile changes it to
  green.
- GL-08: instanced `GL08_INSTANCED_LEFT=(0,127,127,255)`,
  `GL08_INSTANCED_RIGHT=(255,127,127,255)`; non-instanced after instanced
  `TL=(255,2,0,255)`, `TR=(4,253,0,255)`, `BL=(4,2,251,255)`,
  `BR=(255,253,0,255)` (all four per-vertex colors observed; stale divisor
  would collapse the quad to one color).
- GL-09: two-pass offscreen 65x37 resampling exact corners
  `TL=(255,0,0,255)`, `TR=(0,255,0,255)`, `BL=(0,0,255,255)`,
  `BR=(255,255,0,255)`; `GL09_SCISSOR white_pixels=55 outside=0`,
  `GL09_VIEWPORT white_pixels=200 outside=0`;
  depth `GL09_DEPTH_NEAR_WINS=(255,0,0,255)`,
  far-only at depth clear 0.375 is black, near-only at 0.375 is red
  `(255,0,0,255)`.
- GL-10: `GL10_BLEND_REFERENCE=(127,77,128,127)`, cache stats
  `firstBlendApplies=2 secondBlendApplies=2 firstSkips=22 secondSkips=23`;
  external GL mutation without invalidation gives wrong
  `GL10_MUTATED_PIXEL=(204,51,102,127)`, after `InvalidateStateCache()` the
  reference pixel is restored exactly; cull Back sample `(0,0,0,255)` vs
  cull None `(0,255,0,255)`.
- GL-11: `GL11_PHASE1_LOST oldEpoch=1 newEpoch=2 lostFlag=1`;
  `GL11_RESTORED_INFO generation=2 epoch=2`; reference and restored corners
  all `TL=(255,0,0,255)`, `TR=(0,255,0,255)`, `BL=(0,0,255,255)`,
  `BR=(255,255,0,255)`; `GL11_RESTORED_PIXELS_MATCH=1` (exact 16x16 byte
  comparison, 1024 bytes).

### Readback corners (`readback_corners.json`)

All 12 parsed corner entries (`GL09_RESAMPLE_*`, `GL11_REF_*`,
`GL11_RESTORED_*`) equal `[255,0,0,255]`, `[0,255,0,255]`,
`[0,0,255,255]`, `[255,255,0,255]` for TL/TR/BL/BR respectively.

## 4. Public header, purity and repository checks

- `webgl2_device.hpp` standalone `g++` compile: exit 0.
- `webgl2_device.hpp` standalone `em++` compile: exit 0.
- Public/internal header text scan: zero GL/Emscripten/STL includes or
  forbidden tokens; all GL/Emscripten headers are private inside `.cpp`
  guarded by `#if defined(__EMSCRIPTEN__)`.
- Negative control: injected `#include <GLES3/gl3.h>` into a public header
  copy is flagged by the scanner and fails `g++` compilation (exit 1).
- Native header probe:
  `webgl2_header_probe platform_supported=0 create_ok=0 diagnostic=WebGL2 context unavailable: native host build has no WebGL2 (requires Emscripten wasm32)`
  -> `webgl2_header_probe PASS`, exit 0.
- `python scripts/check_docs.py`: exit 0,
  `OK 142 documents, 7 PRDs, 14 ADRs, 8 specs, 58 requirements, 58 scenarios, 58 tasks, 13 experiments, 446 execution units`
  (zero ADR-0012 STL violations).
- `python -B -m unittest discover -s scripts -p "test_*.py"`: exit 0.
- Both targets compiled with `-std=c++20 -O2 -Wall -Wextra -Werror
  -fno-exceptions -fno-rtti` (native and Emscripten).

## 5. Per-item status and boundaries

| Item | Status | Notes |
| --- | --- | --- |
| GL-01 | Pass | Real WebGL2 context on `#nova-webgl2-fixture` 65x37; all raw limits probed dynamically into `DeviceCaps`; invalid selector returns `UnsupportedPlatform` "WebGL2 context unavailable" without leaking device allocations. |
| GL-02 | Pass | `glBufferData`/`glBufferSubData` sub-range upload + `getBufferSubData` readback; 96 MiB `ALLOW_MEMORY_GROWTH` growth observed in `HEAPU8.length`; post-growth buffer/texture operations succeed using refreshed heap views. |
| GL-03 | Pass | R8 5x5 and 7x3 odd-row uploads set `GL_UNPACK_ALIGNMENT=1`, RGBA8 next upload explicitly resets to 4; exact pixel pattern verified through shader sampling + FBO readback. |
| GL-04 | Pass | Color RGBA8 + depth D32Float FBO complete; exact `glReadPixels` corners; mismatched/incomplete attachments validated before draw with no GL error leak. |
| GL-05 | Pass | Texture units from `BackendBindingRemap`; sampler objects via `glBindSampler` paired deterministically with sampled textures; two-texture shading yields yellow; exceeding probed `maxSampledTexturesPerShaderStage=16` with count 17 fails `OutOfCapacity`. |
| GL-06 | Pass | `glGetActiveUniformBlockiv`/`glGetActiveUniformsiv` reflection matches host std140 offsets/sizes; UBO render matches expected matrix result; misaligned offsets/sizes/bindings rejected before `glBindBufferRange`; failed draw does not advance token. |
| GL-07 | Pass | Two-stage compile+link with info log and resolved source-line text; failed shader compile/link does not change live counts; failed recompile/link preserves previously active/cached program; valid recompiles switch blue/green cleanly. |
| GL-08 | Pass | VAO shared with per-draw attribute pointers and explicit `glVertexAttribDivisor`; instanced two-quad colors exact; switching back to non-instanced draw resets attribute location 1 divisor to 0 and renders four distinct per-vertex colors. |
| GL-09 | Pass | Single top-left convention: viewport/scissor translate `y_gl=H-y-h`, texture upload/readback flip rows once, shader converts RHI depth `[0,1]` via `z*2-1` once and backend sets `glDepthRange(viewport.min/max)`; two-pass offscreen resampling exact TL red/TR green/BL blue/BR yellow; scissor 55 px, viewport 200 px, depth clear/near/far tests pass. |
| GL-10 | Pass | Blend/depth/cull/scissor/viewport/program cached; alpha blend reference `(127,77,128,127)`; repeat draw skips applies; external GL mutation without invalidate corrupts output, `InvalidateStateCache()` re-applies and restores exact reference; cull Back/None behavior verified. |
| GL-11 | Pass | Real `WEBGL_lose_context.loseContext()` via page extension; old epoch handles all rejected while lost and `CrossContext` after restore; context restored event handled; device re-makes context, rotates epoch/generation, new handles work; rebuilt 16x16 scene readback exact byte-for-byte equals pre-loss reference. |

### Boundaries (explicit)

- **Desktop Headless Chrome on Windows with NVIDIA RTX 2070 / ANGLE D3D11 is
  not a WeChat physical device.** WeChat mini-game runtime, X5/TBS WebView
  quirks, iOS/Android mobile GPUs, real device memory limits, touch/DOM
  lifecycle and WeChat WXML/JS bridge are not exercised here; mobile/WeChat
  validation requires a physical-device pass or WeChat DevTools runtime
  (not available in this environment).
- WebGL2 Tier0 only: no compute shaders, storage buffers/textures, push
  constants, bindless resources, timestamp/occlusion queries, multisample
  textures, resolve targets, indirect draws, or swapchain objects (renders to
  the canvas default framebuffer); `baseVertex`/`firstInstance` must be 0.
  Supported formats are the mapped subset (RGBA8Unorm, RGBA8Srgb, R8/RG8,
  R16F/RG16F/RGBA16F, R32F, D16/D24S8/D32F); BGRA and compressed formats
  report `Unavailable`.
- `maxColorAttachments` is probed as 8 in GL, while the existing RHI command
  encoder exposes at most 4 color attachments; `maxVertexBuffers` is capped
  to the encoder's 8 slots; `maxBindGroups=4` is the fixed RHI logical group
  count. Sampler arrays/uniform buffer arrays are rejected at draw time in
  this wave.
- `TriggerContextLossForTest` / `FinishContextRestoreForTest` are explicit
  verification hooks around the real `WEBGL_lose_context` extension and HTML
  event flow; product integration should call `HandleContextLost`/
  `HandleContextRestored`-style paths on browser events.
- Root `CMakeLists.txt` was not modified under parallel-isolation rules; the
  Integration Lead must wire `add_subdirectory(engine/rendering/rhi/backends/webgl2)`
  after `nova_rhi` (and optionally before/after `engine/rendering/core`).
  `verify.py` uses an out-of-repo wrapper including the repository's
  `cmake/NovaFoundation.cmake` and RHI CMakeLists with `NOVA_BUILD_RHI_TESTS=OFF`.
- No performance benchmarking, ASan/UBSan, multi-threaded WebGL, real
  swapchain/WSI or full frame scheduling tests were run in this wave.

## 6. Artifact index under `C:/AA/.temp/NovaEngine/TASK-003-01/webgl2-20261215/`

- `verification_summary.json` — machine-readable pass/fail summary,
  environment and Chrome/GL info.
- `result.json` — raw browser result (logs, glInfo, phase exits, event flags).
- `readback_corners.json` — parsed exact 4-corner readback results.
- `webgl2_test_output.txt` — full harness stdout.
- `wasm/bin/nova_webgl2_tests.js` + `.wasm` + `harness.html` — real
  Emscripten/WebGL2 artifacts executed in Headless Chrome.
- `native/bin/nova_rhi_webgl2_header_probe.exe`.
- `logs/` — configure/build/header/Chrome/check_docs/unittest logs and
  `http_requests.log`.

# RHI NullDevice Validation Guards Hardening Evidence

- **Worker**: `unit-harden-12`
- **Slice**: `tests/harden_rhi_null/` (RHI NullDevice validation guards: uninit read reject, format mismatch, destroyed handle, deferred reclaim)
- **Write Scope**: Strictly limited to 5 newly created files under `tests/harden_rhi_null/` (`CMakeLists.txt`, `sanitizer_probe.cpp`, `harden_rhi_null.cpp`, `verify.py`, `evidence.md`); zero edits outside `tests/harden_rhi_null/`.
- **Out-of-Tree Build / Logs**: `C:/AA/.temp/NovaEngine/unit-harden-12/` (customizable via `--output`).

## 1. Environment & Toolchain

- **OS**: Windows x64
- **Native Compiler**: `g++.exe (GCC) 15.1.0` (w64devkit MinGW x64) + Ninja + CMake
- **WASM Compiler**: `em++` / `emcc 3.1.41` (Emscripten wasm32) + Node `v26.8.1`
- **Python**: Python 3.11
- **Compile Flags**: `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions` (`-O2` Release, `-O1 -g -fsanitize=... -fno-sanitize-recover=all` Sanitizer)

## 2. Coverage Matrix (9 Cases, 1,694 Checks)

| Domain | Case | Checks | Key Guards & Invariants Verified |
| --- | --- | ---: | --- |
| Uninit Read Reject | `UNINIT_01_buffer_intervals_and_oracle` | 487 | Fresh whole/partial buffer read rejection (`InvalidState`); disjoint/gap/straddle/tail rejection & bridge interval merge; 120-step deterministic XorShift64 interval-coverage property test vs 256-byte bitmap oracle with committed & aborted writes. |
| Uninit Read Reject | `UNINIT_02_texture_subresources_discard_and_rollback` | 87 | `fullCoverage=false` rejection; multi-mip (4) x multi-layer (2) subresource isolation; `discardContents=true` re-invalidation; `D24UnormS8Uint` independent Depth/Stencil/All aspect validity; `NullDevice::SimulateNextSubmitFailure` + `ResourceStateTracker::AbortSubmission` rollback & retry equivalence; same-scope overlap hazards & malformed stage/access/layout/handle rejection. |
| Format Mismatch | `FORMAT_01_pass_and_pipeline_mismatch_matrix` | 138 | Full 6x6 color format compatibility matrix (`RGBA8Unorm`, `RGBA8Srgb`, `BGRA8Unorm`, `R16Float`, `RGBA16Float`, `RGB10A2Unorm`) at `SetPipeline` (with zero command-count mutation on reject); MRT count & swapped-slot mismatch; depth presence/format (`D32Float`/`D24UnormS8Uint`/`D16Unorm`) & depth-only pass checks; MSAA 4x vs 1x mismatch. |
| Format Mismatch | `FORMAT_02_descriptor_creation_and_boundary_guards` | 82 | `CreateRenderPipeline` format/capability guards (empty targets, depth-in-color, unknown enum, non-renderable `R32Float`/`R32Uint`/compressed formats, color-in-depth, stencil-on-depth-only, depth state with `Undefined` depth, invalid MSAA sample counts, shader stage swap, invalid writeMask/vertex format/stride/slot); `CreateTexture` / `CreateTextureView` / `CreateSwapchain` / `BeginRenderPass` / `CopyBufferToTexture` (BC1 4x4 block alignment, `bytesPerRow`, `rowsPerImage`, `UINT64_MAX` overflow) / `SetIndexBuffer` / `CreateBindGroup` usage & alignment guards. |
| Destroyed Handle | `HANDLE_01_all_eleven_kinds_and_dependency_guards` | 60 | Live-dependency destroy protection across all 11 `ResourceKind` types (Buffer, Texture, TextureView, Sampler, ShaderModule, BindGroupLayout, BindGroup, PipelineLayout, RenderPipeline, Fence, Swapchain + acquired swapchain image); leaf-to-root teardown; double-destroy & post-destroy query/write/acquire rejections (`InvalidHandle`); `FirstError`/`FirstErrorOperation` latching behavior (noting `DestroySwapchain` rejects stale handles in its pre-`BeginDestroy` lookup, so `Fence` is the first `BeginDestroy` stale-handle error latched). |
| Destroyed Handle | `HANDLE_02_anti_aba_cross_device_and_mid_flight_destroy` | 455 | 64-cycle same-slot generation bump anti-ABA (gen 1..64 all rejected while gen 65 stays intact); forged/zero/gen-0/OOB/wrong-kind handles; cross-device epoch isolation (`CrossContext`) across all resource kinds and cross-device `CommandBuffer` submission; mid-flight destruction between `Finish()` and `Submit()` (pipeline, bind group, texture view, buffer barrier, texture barrier) and mid-pass destruction before `Draw()`; `SimulateDeviceLost` full lockout. |
| Deferred Reclaim | `DEFER_01_multi_submission_fifo_and_slot_reuse` | 43 | Multi-submission fence-gated reclaim across T1/T2/T3; `Poll()`/`CollectGarbage()` no-op before completion; slot reuse (gen 2) while gen 1 is pending in deferred deletion queue without cross-destroying gen 2; strict FIFO audit ordering per wave and clamped `CompleteSubmissionsUpTo(T3 + 999)`. |
| Deferred Reclaim | `DEFER_02_queue_bounds_compaction_saturation_and_upload_ring` | 315 | `DeferredDeletionQueue` invalid init/id/duplicate/capacity/wrong-epoch isolation, in-place compaction on reuse, and `DestroyAll` idempotence; `NullDevice` transactional 256-slot deferred queue saturation (257th destroy returns `OutOfCapacity` while keeping the 257th resource alive and queryable until drained); `UploadRing` saturation and reclaim via `CompleteSubmissionsUpTo`. |
| Deferred Reclaim | `DEFER_03_cross_thread_release_owner_and_teardown_leak` | 27 | `DeviceReleaseOwner` retain/release refcounting, worker-thread transfer (`DeferredToOwnerThread`), non-owner `FlushOwnerThread` refusal, owner flush routing into fence-gated deferred deletion, duplicate release `Invalid`, and `Unique<NullDevice>` teardown with uncompleted submissions + pending deferred resources leaking 0 bytes. |

## 3. Execution Results & Cross-Target Parity

Command:
```powershell
python -B tests/harden_rhi_null/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-12
```

| Target | Elapsed | Cases | Checks | Failures | Allocs / Frees | Leaks | `overall_hash` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `native` (MinGW x64 Release) | 2.78s | 9 | 1,694 | 0 | 376 / 376 | 0 | `908cf017f88be88f` |
| `wasm` (Emscripten wasm32 Release) | 0.84s | 9 | 1,694 | 0 | 376 / 376 | 0 | `908cf017f88be88f` |
| `wasm_undefined` (Emscripten UBSan) | 1.86s | 9 | 1,694 | 0 | 376 / 376 | 0 | `908cf017f88be88f` |
| `wasm_address` (Emscripten ASan) | 0.95s | 9 | 1,694 | 0 | 376 / 376 | 0 | `908cf017f88be88f` |

Section hashes (byte-for-byte identical across all 4 targets, normalized stdout identical):
- `uninit_hash=aa267151f1588d19`
- `format_hash=579d148f412e2f94`
- `handle_hash=5f264460de02bfbf`
- `defer_hash=7e2474f004770f5e`
- `overall_hash=908cf017f88be88f`

## 4. Purity, Sanitizers & Repo Gates

- **ADR-0012 Zero STL**: Source scan passed; `nm -C` on `harden_rhi_null.cpp.obj` reported `0` STL symbols; all 4 link maps (`.map`) reported `0` forbidden library references; Native Release PE imports limited strictly to `KERNEL32.dll` and `msvcrt.dll`.
- **Sanitizer Self-Check**:
  - `emscripten_wasm32 undefined`: **LIVE** (`defect_exit=1`, `clean_exit=0`, matched signed integer overflow diagnostic).
  - `emscripten_wasm32 address`: **LIVE** (`defect_exit=1`, `clean_exit=0`, matched heap-buffer-overflow diagnostic).
  - `mingw_x64 undefined` / `address`: **UNAVAILABLE** (`w64devkit` lacks `-lubsan` and `-lasan`; honestly recorded in `sanitizer_selfcheck.json`).
- **Repository Gates**:
  - `python -B scripts/check_docs.py` -> exit `0` (`OK 143 documents, ...`).
  - `python -B -m unittest discover -s scripts -p "test_*.py"` -> exit `0` (`Ran 43 tests ... OK`).

## 5. Gaps & Reproducibility

- **Known Environment Gap**: Native MinGW `w64devkit` does not ship `libubsan` / `libasan`; sanitizer coverage is executed live under Emscripten wasm32 UBSan and ASan.
- **Independent Reproduction**:
  ```powershell
  python -B tests/harden_rhi_null/verify.py --output C:/AA/.temp/NovaEngine/harden_rhi_null_review
  ```

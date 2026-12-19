# P00 Presentation Contract Fixtures & Reference Specs

Frozen P00.a / P00.b inputs, negative-control fixtures, coordinate/colorspace/tolerance/capacity specs, and deterministic self-check script for Presentation work packages P01–P25 (`specs/presentation-plan.md`, `specs/presentation-work.md`, `specs/vfx-plan.md`, `docs/rfc/0016-presentation.md`, `docs/engineering/PRESENTATION_ACCEPTANCE.md`, `docs/engineering/VFX_ACCEPTANCE.md`).

> **Scope honesty:** Numeric trajectories, binary vectors, and memory arithmetic in this directory are deterministic protocol/analytic reference fixtures. Platform/hardware execution rows remain `untested` until real builds and device captures land in downstream packages (P01–P25).

## Layout

### P00.a Fixtures (`fixtures/`)
- `fixtures/catalog_empty.json` — explicit empty catalog declaration (`presentationEnabled: false`) + 32-byte empty `NPAC` v1 header vector.
- `fixtures/catalog_two_textures_v1.json` — canonical 200-byte `NPAC` v1 vector (`asset-catalog.md §5`, SHA-256 `78eab86d...`) with two 1×1 `NRG1` textures (`0020000000000000`, `0020000000000001`).
- `fixtures/catalog_effect_7entry_v1.json` — 7-entry 620-byte `NPAC` v1 vector for 4-node effect + 2 materials + 4 textures, topological order, and closure-digest delta check.
- `fixtures/effect_single_node_v2.json` — schema 2 single-node effect (`ab00000000000002`, emitter 10 halo, seed `424242`, `120 Hz`).
- `fixtures/effect_four_node_v2.json` — canonical schema 2 4-node effect (`ab00000000000001`, seed `424242`, `120 Hz`, anchor `(120t, 0)`).
- `fixtures/effect_group_20_30_v2.json` — dependency-group-only split input (`ab00000000000003`, emitters 20+30).
- `fixtures/effect_node_40_trail_v2.json` — trail-only split input (`ab00000000000004`, emitter 40).
- `fixtures/nef1_micro_vector_v1.json` — exact 1,092-byte `NBL1+NEF1` v1 vector (`effect-cook.md §4`, SHA-256 `af7eac94...`) + 4 targeted corruption vectors.
- `fixtures/shader_layouts_and_mismatch.json` — 48 B Quad, 20 B Mesh/Spine, 48+4 B inline material, 32 B paged material, 20+64 B analytic particle, compute 65-item/WG=64 & compaction vectors, `SHADER_PACKAGE.md §6` mapping SHA-256 vectors (`3ffc3487...`, `a16b51a2...`), and layout mismatch rejections.
- `fixtures/spine_gate_v1.json` — P03 Spine admission contract, 328-byte `NBL1+SPN1` v1 structural vector + 47-byte corrupted page table negative, disabled-build zero-symbol contract, and two-instance `Sequence` isolation contract.
- `fixtures/malformed_inputs.json` — malformed JSON syntax, duplicate keys, non-finite numbers, negative capacity, zero GUID, parent 99 (`/emitters/2/onDeath/source`), 2-node cycle, unregistered texture GUID, corrupted NPAC headers/overlaps/cycles, and protocol rejections.
- `fixtures/retired_animation_fields.json` — ADR-0020 retired project fields (`animJson`, `animClip`, `animation` at root and `runtime2d.*` -> `retired_field_adr0020`) and forbidden Runtime2D animation symbols.

### P00.b Specs (`specs/`)
- `specs/coordinates_and_colorspace.json` — 2D Y-down coordinate convention, camera dual-matrix projection, parallax negative wrap, V05 sprite crop/pivot/flip/rotated atlas table, Spine hand socket, RmlUi preview hit-test, V14 concave polygon triangulation, linear premultiplied group alpha (`0.375` vs `0.4375`), material blends, and Spine two-color tint.
- `specs/tolerances_and_acceptance.json` — discrete exact rules, float/curve/RGBA8 image tolerances, V03 tween timing/loop modes, V12 9-window adaptive hysteresis (`[2, 9]`) & tier scaling, V01/V12 A–E experiments, V00–V17 matrix, and platform/device matrix (`untested`).
- `specs/capacities_and_budgets.json` — NPAC/Asset/Script-Bridge (1024/256/64/2048, inbound 32)/VFX/Renderer2D/Geometry capacity bounds, exact memory arithmetic formulas, 14-metric WASM baseline anchor (`ci/perf_baseline.json`), and clean-rebuild reproducibility scope.
- `specs/vfx_reference_trajectory.json` — exact trajectory for `ab00000000000001` at steps `0/2/15/31/32/33/44/45/46/59/60/61/62/74/89/90/92`, 0/1/4-substep equivalence, channel RNG (`0x937b451d`), rate+distance vector, analytic wraparound (`0xfffffffe` -> `[224,0,64,1]`), and 5 fault-injection points.

## Verification Command (PowerShell 5.1)

```powershell
$out = Join-Path $env:TEMP "nova-swarm-p00"
python -B tests/presentation/contracts/verify_contracts.py --output $out
if ($LASTEXITCODE -ne 0) { throw "P00 contracts verification failed" }
```

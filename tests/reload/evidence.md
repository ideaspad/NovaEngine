# TASK-005-03 Evidence — M4 Transactional Hot Reload (RELOAD-01..03, HOT-01..02)

Scope of changes: `engine/scripting/reload/` and `tests/reload/` only. No existing
`engine/scripting/` source, root/shared CMake, docs, specs or changelog files were
modified. CROSS/WeChat/other devices are not involved in this task.

## Commands run

```powershell
python -B tests/reload/verify.py --output C:/AA/.temp/NovaEngine/TASK-005-03/reload-20261215
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

Additional standalone library CMake smoke check:

```powershell
cmake -G Ninja -S engine/scripting/reload -B C:/AA/.temp/NovaEngine/TASK-005-03/reload-20261215/reload-standalone -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++
cmake --build C:/AA/.temp/NovaEngine/TASK-005-03/reload-20261215/reload-standalone --parallel 6
```

Results (last run):

- `tests/reload/verify.py`: exit 0, verify checks **72/72 passed**, 0 failures.
  - Test binary (both targets): `NOVA_RELOAD_TESTS groups=5 checks=383 failures=0 leaks=0`.
  - Purity probe (both targets): `NOVA_RELOAD_PURITY ok`.
- `python scripts/check_docs.py`: exit 0,
  `OK 142 documents, 7 PRDs, 14 ADRs, 8 specs, 58 requirements, 58 scenarios, 58 tasks, 13 experiments, 446 execution units`.
- `python -B -m unittest discover -s scripts -p "test_*.py"`: exit 0, `Ran 43 tests`, `OK` (43/43).
- `engine/scripting/reload` standalone CMake configure/build: exit 0, builds `libnova_script_reload.a`.

## Environment / tool versions

| Tool | Version / path |
| --- | --- |
| g++ (MinGW-w64) | 15.1.0 (`F:\w64devkit\bin\g++.exe`) |
| Emscripten em++ | 3.1.41 (`F:\emsdk\upstream\emscripten`) |
| cmake | 3.27.0-rc4 |
| Ninja | `F:\ninja-win` |
| node | v26.8.1 |
| Python | 3.11.0 |

## Deliverables

Under `engine/scripting/reload/`:

- `reload.hpp` — umbrella header.
- `reload_types.hpp/.cpp` — `ModuleId`/`ProgramId`/`MethodSignature`, structured
  `ReloadDiagnostic` (`error.code`, `phase`, `program`, `module`, `fieldId`,
  `line`, `file`, `detail`), alias-safe diagnostic setter.
- `state_schema.hpp/.cpp` — reflection-backed `StateSchema` built from
  `ClassDB` `TypeInfo` properties (`stableFieldId`, `VariantType`,
  `exactTypeGuid`, defaults), `StateInstance`, `MigrateState` matching strictly
  by stable field ID; explicit `MigrationStats` (`preservedFields`,
  `addedFields`, `droppedFields`, dropped ID list).
- `dependency_graph.hpp/.cpp` — module graph with imports, provided/required
  symbols, cycle detection, missing dependency/unresolved symbol pre-check and
  transitive change closure returning sorted modules + affected program IDs.
- `reload_session.hpp/.cpp` — `IReloadProgram`/`ProgramFactory` VM adapter,
  transactional `PrepareFromClosure`/`PreparePrograms`/`CommitPrepared`/
  `CancelPrepared`, call-drain lease (`CallLease`), tick-boundary guards,
  callback subscription generation table with drained/revoked old IDs,
  per-call transactional state clone/commit, no-allocation commit path.
- `CMakeLists.txt` — static `nova_script_reload` linking only
  `nova_foundation` + `nova_reflection`; standalone guard for native/Emscripten.

Under `tests/reload/`:

- `test_reload.cpp` — zero-STL C++20 suite covering RELOAD-01..03 and
  HOT-01..02 (383 checks).
- `purity_probe.cpp` — minimal link/use/destruct probe with zero leaks.
- `verify.py` — isolated dual-target build/run verifier.
- `evidence.md` — this file.

## RELOAD-01 — Change closure & dependency pre-check: PASS

- Graph modules: `10` (program 100, `compute_score`), sibling `11` (program 100),
  `20` (program 200, imports 10, provides `format_ui`, requires `compute_score`),
  `30` (program 300, imports 20, requires `format_ui`), unrelated `40` (program 400).
- Changed `{10}` → closure modules `10,11,20,30`, programs `100,200,300`
  (sibling module of the same program and full transitive dependents are batched).
- Changed `{20}` → modules `20,30`, programs `200,300`.
- Changed `{11}` → modules `10,11,20,30`, programs `100,200,300`.
- Changed `{30}` → modules `30`, programs `300`.
- Negative missing dependency (`module 50 imports 999`): rejected with
  `MISSINGDEPENDENCY`, phase `Graph`, module 50, detail
  `missing dependency module=999`, before any prepare/swap.
- Negative unresolved import symbol (`module 60 requires missing_symbol`):
  rejected with `MISSINGDEPENDENCY`, phase `Graph`, detail
  `unresolved import symbol=missing_symbol`, before any prepare/swap.
- Live session with program 100 at version 1 and score 10 remains untouched
  (`ProgramVersion=1`, `PreparedProgramCount=0`, factory `prepareCalls=0`, state
  score 10, no combo field, active callbacks 0).

## RELOAD-02 — Stable field ID state migration: PASS

Schemas derived from reflection `ClassDB` property metadata:

- V1 type GUID `1001`: `score` id `7` Int64 default 0; `signal_count` id `8`
  Int64 default 0; `legacy_bonus` id `10` Int64 default 5.
- V2 type GUID `1001`: fields declared in order `combo` id `9` default **1**,
  `score` id `7`, `signal_count` id `8`; `legacy_bonus` removed. Combo is
  intentionally declared before score to prove migration is by stable field ID,
  not array index or byte offset.
- Live V1 state: `score=10`, `signal_count=4`, `legacy_bonus=7`.
- Migrated V2 output: `score=10` preserved, `signal_count=4` preserved,
  `combo=1` populated from declared default, `legacy_bonus` dropped;
  `MigrationStats`: `preservedFields=2`, `addedFields=1`, `droppedFields=1`,
  dropped ID `10`; output entry order `[9, 7, 8]`; source live state unchanged.
- Negative incompatible type change `score Int64 -> String`: rejected
  `INCOMPATIBLECONTENT`, phase `Migration`, `fieldId=7`, detail contains
  `incompatible field type change field=7 from=Int64 to=String`; output sentinel
  state (score 777) and source live state unchanged; stats untouched.
- Negative same-category exact type mismatch (`exactTypeGuid 0 -> 9001` on
  Int64): rejected `INCOMPATIBLECONTENT`, phase `Migration`, `fieldId=7`, detail
  includes `exactFrom=0 exactTo=9001`; output/source untouched.
- Negative TypeGUID change (`1001 -> 2002`): rejected `INCOMPATIBLECONTENT`,
  phase `Migration`; output/source untouched.

## RELOAD-03 — Atomic multi-program binding swap & call drain: PASS

Batch graph: modules `10 -> 20 -> 30` mapping to programs `100,200,300`, with
one live instance per program at score 10, version 1.

- Last program binding failure: candidates for 100/200 bind, candidate 300
  `Bind` returns injected `COMPILEFAILED`; prepare fails phase `Binding`,
  `program=300`, detail `injected binding failure on program`. All candidates
  destroyed, versions remain `1,1,1`, states remain V1 (score 10, legacy_bonus
  present, combo absent), `PreparedProgramCount=0`, old programs not invoked.
- Last program migration failure: candidate 300 has `score` changed Int64→String;
  prepare fails phase `Migration`, `program=300`, `fieldId=7`; entire batch rolls
  back, none of programs 100/200/300 is published; states/versions unchanged.
- Valid batch prepared: all three programs bound and staged, but versions still
  `1,1,1` and states still V1 before commit.
- Call drain: an active `CallLease` (`InFlightCalls=1`) causes
  `CommitPrepared(2)` to fail `INVALIDSTATE` phase `Drain` with
  `in-flight script calls must drain before commit`; prepared batch remains
  intact and live state/version unchanged; after lease end in-flight is 0.
- Tick boundary: commit inside `BeginTick`/`EndTick` fails phase `Drain`
  (`tick boundary`), still prepared; wrong tick number (`2` after tick advanced
  to 2) fails phase `Commit`; `CommitPrepared(3)` succeeds.
- Atomic publish: versions become `2,2,2`; all three states migrated (score 10,
  combo 1, legacy dropped); aggregate stats preserved 6 / added 3 / dropped 3;
  old program instances destroyed exactly once (no double calls), new programs
  not invoked during migration.

## HOT-01 — Score migration & failing branch verification: PASS

- Success branch: live program 100 V1 (+10 per click); click once → score 10.
  Hot reload to V2 (+20 per click, added `combo` default 1, `legacy_bonus`
  dropped): commit at next tick boundary; version 2; state score 10 preserved,
  combo 1, signal_count 0, legacy absent; migration stats preserved 2 / added 1 /
  dropped 1. Click again → **score 30**; old program calls stay 1, new program
  calls 1, combo remains 1.
- Failure branch (independent session starting at score 10): batch programs
  `100,200`; candidate 100 binds, last candidate 200 binding fails; prepare fails
  phase `Binding` program 200, entire batch rolled back, versions stay 1, no
  combo field, no candidate invocation. Clicking the old button again invokes
  old program once → **score 20** (+10 only, not +20 and not double-fired);
  old click count 2, candidates click/invoke count 0.

## HOT-02 — Old callback injection & candidate cancellation: PASS

- Registered two callbacks (event 100 “ui_button”, event 200 “signal_score”)
  bound to a live V1 instance; dispatch delivered once each and updated state
  signal_count 8.
- After hot reload commit: both old subscription IDs are inactive
  (`IsCallbackActive(old)==false`), `RevokedCallbackCount=2`, active callback
  count stays 2 with new IDs bound to the new program; new events 100/200 route
  only to new program (`new_calls=2`), old program invocation count stays at 2
  (zero ghost calls), migrated state signal_count 8 → 12 → 13, version 2.
- Negative candidate missing callback method signature (`SupportsMethod=false`):
  prepare fails `INCOMPATIBLECONTENT` phase `Callback` program 100, candidate
  destroyed, active version 2/old callback IDs/state unchanged; dispatch still
  routes active program (state 15).
- Candidate cancellation: fresh session V1 with callback; dispatch state 5;
  prepare V2 candidate successful (`PreparedProgramCount=1`); `CancelPrepared()`
  (called twice idempotently) clears pending (`CanceledBatchCount=1`), version
  stays 1, callback subscription ID remains active, next event routes to live V1
  program (state 5 → 8), candidate invoke count 0, candidate destroyed once;
  zero leaks.

## Build / verification assertions (verify.py, 72/72)

- Zero-STL scan: 11 `engine/scripting/reload` + `tests/reload` C++/header files,
  0 violations.
- Public headers (`reload_types.hpp`, `state_schema.hpp`,
  `dependency_graph.hpp`, `reload_session.hpp`, `reload.hpp`) include only
  `foundation.hpp`, reflection value/schema headers and peer reload headers.
- Standalone header compilation with strict flags
  `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti` passes for
  all 5 headers on both **g++ 15.1.0** and **em++ 3.1.41**; header trace contains
  no platform/STL-container/SDL/GL/Vulkan headers and no foreign engine modules.
- Strict compile flags verified in native + wasm `compile_commands.json` for all
  6 sources (4 library + 2 test/probe).
- Direct library links: `nova_foundation;nova_reflection` only. Native link maps
  for both test and purity probe contain only
  `libnova_script_reload.a`, `libnova_reflection.a`, `libnova_foundation.a`.
- Native archive `nm -C` contains no STL container symbols.
- Native PE imports for both `nova_reload_tests.exe` and
  `nova_reload_purity_probe.exe`: only `KERNEL32.dll` + `msvcrt.dll`.
- wasm imports for both artifacts: only `env` + `wasi_snapshot_preview1`.
- Normalized native and wasm stdout/stderr are identical for both test binary
  and purity probe; dual-target summaries equal (`groups=5 checks=383 failures=0
  leaks=0`); both purity probes print `NOVA_RELOAD_PURITY ok`.
- Source hashes for `engine/scripting/reload/` and `tests/reload/` unchanged by
  verification. All build trees/logs/summary are under
  `C:/AA/.temp/NovaEngine/TASK-005-03/reload-20261215/`.

## Explicit gaps / limitations

- Hot-reload execution runs against the native-backed `IReloadProgram` /
  `ProgramFactory` VM abstraction; **live daScript JIT/interpreter program swap
  integration is not exercised** in this task (no daScript runtime is linked).
- Existing `engine/scripting/scripting.hpp` (`ScriptGroup`, `ScriptStateBlock`)
  and `mock_language.hpp` were read first for contract alignment (stable field
  IDs, generations, busy guard, bindings), but are single-group / Int32-opaque
  state-block based and do not cover reflection `Variant` schema migration,
  dropped-field accounting, multi-program closure batching or callback drain.
  `nova_script_reload` therefore links only `nova_foundation` +
  `nova_reflection`; adapting daScript or the C99 mock VM to `IReloadProgram`
  and wiring live runtime program swap is a follow-up integration gap.
- Callback test double covers UI/event/signal subscription routing and drain at
  the session layer; real RmlUi DOM callbacks or engine signal receiver bindings
  beyond this event-id subscription table are not integrated.
- Dual-target execution is MinGW x64 and Node wasm32; browser/WebGL/WeChat and
  mobile runtime hosts are not part of this task.

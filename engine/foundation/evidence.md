# TASK-002-01 Foundation Build, Migration and Core Library Evidence

Date: 2026-12-15
Scope: Wave 1 Foundation (`BUILD-01..03`, `MIG-01..04`, `MEM-01..07`, `STAT-01..03`,
`ARR-01..07`, `HASH-01..04`, `TEXT-01..04`, `MATH-01..04`) for
FR-002-01 / TEST-002-01.

This record covers only the Foundation library and its build/verification
targets. Shared task tables (`specs/`, `docs/`) are intentionally untouched;
the Integration Lead updates them after review.

## 1. Deliverables

### Build system

- `CMakeLists.txt` (root): MinGW x64 or Emscripten wasm32 guard, project
  options, includes `cmake/NovaFoundation.cmake`.
- `cmake/NovaFoundation.cmake`: `nova_foundation` static library,
  `nova_foundation_tests` executable, private compile/link options applied per
  target, generated `target_options_Release.txt`, and custom verification
  target `nova_verify_foundation_links`.
- `CMakePresets.json`: `native-mingw` and `wasm-emscripten` configure presets
  plus build presets. Build directory root is selected with
  `NOVA_FOUNDATION_BUILD_ROOT`.
- `cmake/check_foundation_links.py`: migration ledger check, source closure /
  Godot coupling scan, checker negative self-test, standalone public-header
  compile check, link-map check, PE import parse and WASM import parse.

### Migration ledger

- `engine/foundation/upstream/sources.json`: byte-identical to
  `probes/foundation/sources.json`, locking Godot 4.5.1-stable commit
  `f62fdbde15035c5576dad93e586201f4d41ef0cb` and the 25 header digests plus
  `LICENSE.txt`.
- `engine/foundation/upstream/LICENSE-Godot.txt`: upstream MIT license
  (SHA-256 `b0435e3b3e4e55238f05f4b306f30524a1b2e20147810d436eaa554fa6855c80`).
- `engine/foundation/upstream/MIGRATION.md`: source-to-local mapping,
  intentional differences, minimal include closure, differential cases and
  license notes.

### Core headers and implementation

| Area | Files |
| --- | --- |
| Memory | `memory/capacity.hpp`, `memory/allocator.hpp`, `memory/linear_arena.hpp`, `memory/paged_pool.hpp`, `memory/slab_allocator.hpp`, `memory/ownership.hpp`, `memory/lease.hpp` |
| Accounting | `accounting/memory_accounting.hpp` |
| Sequence | `sequence/error.hpp`, `sequence/optional.hpp`, `sequence/callback.hpp`, `sequence/span.hpp`, `sequence/fixed_array.hpp`, `sequence/array.hpp`, `sequence/small_vector.hpp`, `sequence/queue.hpp`, `sequence/snapshot.hpp` |
| Hash | `hash/hash.hpp`, `hash/flat_hash_map.hpp` |
| Text | `text/utf8.hpp`, `text/string_view.hpp`, `text/string.hpp`, `text/string_name.hpp` |
| Math | `math/vec2.hpp`, `math/rect2.hpp`, `math/transform2d.hpp`, `math/integer_math.hpp`, `math/pcg32.hpp` |
| Library/umbrella | `foundation.hpp`, `nova_foundation.cpp` |
| Tests | `tests/test_harness.hpp`, `tests/test_main.cpp`, `tests/test_memory.cpp`, `tests/test_accounting.cpp`, `tests/test_sequence.cpp`, `tests/test_hash.cpp`, `tests/test_text.cpp`, `tests/test_math.cpp`, `tests/test_migration.cpp` |

Total: 43 files under `engine/foundation/` (29 public headers including
`foundation.hpp`), plus root `CMakeLists.txt`, `CMakePresets.json` and the two
files under `cmake/`. No files in `specs/`, `docs/`, `probes/`, `scripts/`,
`engine/kernel/`, `engine/platform/` or `shells/` were edited.

## 2. Environment and isolated build root

- Windows x64, MinGW GCC 15.1.0 (`g++`), CMake 3.27.0-rc4, Ninja 1.13.1.
- Emscripten 3.1.41 (`emcmake`/`em++`), Node 26.8.1.
- Python 3.11.0.
- Build root (all build dirs, test binaries, logs and verification work dirs):
  `C:\AA\.temp\NovaEngine\TASK-002-01\foundation-20261215\`

From `C:\AA\tools\GameEngine`:

```powershell
$env:NOVA_FOUNDATION_BUILD_ROOT = 'C:\AA\.temp\NovaEngine\TASK-002-01\foundation-20261215'

# Native MinGW x64 + Ninja
cmake --preset native-mingw
cmake --build --preset native-mingw-release
& "$env:NOVA_FOUNDATION_BUILD_ROOT\native\bin\nova_foundation_tests.exe"

# Emscripten wasm32 + Ninja (preset generator is Ninja; -G Ninja keeps emcmake
# from substituting MinGW Makefiles)
emcmake cmake --preset wasm-emscripten -G Ninja
cmake --build --preset wasm-emscripten-release
node "$env:NOVA_FOUNDATION_BUILD_ROOT\wasm\bin\nova_foundation_tests.js"
```

Clean-build results (logs in `foundation-20261215\verification\`):

| Step | Native | wasm32 |
| --- | --- | --- |
| Configure | exit 0 | exit 0 |
| Build | exit 0 | exit 0 |
| Test run | exit 0 | exit 0 |
| Test cases / checks | 36 / 1716 | 36 / 1716 |
| Failures | 0 | 0 |

Both test binaries print identical 39-line output after normalizing the
platform line ending (native Windows CRLF vs Node LF); normalized SHA-256:
`6ee560b13ce35753d6f75ad573b7c6ca13ca2f2cd0feaf495b26a145a4cd1ebc`.

## 3. Work-item status

All items below were exercised on both targets unless noted. "Pass" means the
acceptance operation and its counterexample were both executed and observed.

| Item | Status | Evidence |
| --- | --- | --- |
| BUILD-01 | Pass | `nova_foundation` static library and `nova_foundation_tests` executable configured by root CMake; unsupported platform fails configure; test calls `FoundationVersionTag()` to prove static-library link. |
| BUILD-02 | Pass | `target_options_Release.txt` from both builds shows per-target private options (`-O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti`, empty `INTERFACE_COMPILE_OPTIONS`); 29/29 public headers compile standalone on g++ and em++ (zero forbidden project dependencies); source closure scans 39 C++ files / 246 includes; checker self-test rejects synthetic transitive `<vector>` include and `godot::Object::cast`. `python scripts/check_docs.py` exit 0. |
| BUILD-03 | Pass | Link map has no forbidden window/GPU/UI/audio library members and contains `FoundationVersionTag`; native PE imports only `KERNEL32.dll,msvcrt.dll` (49 functions); wasm binary imports only `env.emscripten_memcpy_big`, `wasi_snapshot_preview1.fd_write`, `env.emscripten_resize_heap`; no kernel/platform/probe objects in map. |
| MIG-01 | Pass | `upstream/sources.json` equals `probes/foundation/sources.json`; upstream comparison reports 26/26 digests matching (25 Godot headers + license) against pinned sample. |
| MIG-02 | Pass | Source scan finds no Godot object/global-state coupling token and only relative Foundation or ADR-0012 support includes; runtime isolation test shows two allocators, intern tables, PCG streams and accounting instances do not observe each other. |
| MIG-03 | Pass | `LICENSE-Godot.txt` matches upstream and probe digests; `MIGRATION.md` records source paths, local units, intentional differences and license. |
| MIG-04 | Pass | Differential suite: capacity rounding vs independent reference (`0,1,5,2^31,2^31+1,UINT32_MAX` and 0..4096); 1024-round ring model for capacities 1/5/8; declared differences (swap-remove indices, all-or-nothing batch, instance-scoped intern, empty slicing). |
| MEM-01 | Pass | `HeapAllocator`/`IAllocator`/`AllocatorContext` injection; allocation/deallocation returns to same context; cross-instance deallocation rejected (`CrossContextDeallocationCount=1`) without freeing. |
| MEM-02 | Pass | `NextPowerOf2` 0->0, 1->1, 5->8, 2^31->2^31, >2^31 and `UINT32_MAX` fail leaving output untouched; `CheckByteSize` overflow leaves output untouched; wasm32 rejects 2^31 x 4 bytes while 64-bit returns 2^33; alignment/byte-add overflow checks. |
| MEM-03 | Pass | 256 B / 64 B-aligned arena: allocate 193 B -> used 193; 1 B at 64 B alignment fails keeping used 193; 63 B at 1 B alignment fills to 256 exactly; reset/rewind/mark, alignment padding only counted on success, allocation failure handled. |
| MEM-04 | Pass | `PagedPool<Counted,2>`: slot reuse increments generation, old tickets invalid, double release rejected, generation wrap quarantines slot 0 and moves to slot 2; object lifetimes zero after scope; page allocation failure leaves pool empty. |
| MEM-05 | Pass | Slab classes 16..256; per-class alignment/page allocation; wrong-size and double free rejected without corrupting free list; second page after 33 chunks; OOM failure leaves state intact; zero active/leak at teardown. |
| MEM-06 | Pass | `Unique<T>` move-only/custom deleter/OOM; `Shared<T>` copy/move and final-reader destroy; `SharedCount` reports `DoubleRelease`/`DoubleRetain` and refuses resurrection from zero; single-threaded. |
| MEM-07 | Pass | `LeaseSpace`: frame allocation, cross-frame allocation, epoch begin invalidates frame lease and rewinds only frame arena while cross-frame bytes stay intact, stale/released leases resolve null, oversized/alignment failures leave state untouched. |
| STAT-01 | Pass | Root/child/gpu domains: requested/reserved/active/peak/failure/pendingFree/allocation/release totals; parent rollup equals direct + child without double count; invalid domain and domain cap rejected. |
| STAT-02 | Pass | Independent per-domain peaks A=100/B=100 yield global same-instant peak 100 (not 200); overlapping allocations raise peak to 150; deferred reload trace active 1000+1000=2000 peak recomputed from events; unknown device memory tracked in separate domain. |
| STAT-03 | Pass | Fixed 16-record failure array records first failure (domain, size, alignment, error, sequence, kind); overflow drops are counted; no recursion/allocation; byte stats unaffected; valid allocation works after log full. |
| ARR-01 | Pass | `FixedArray<T,N>` including `N=0`, `Span<T>` empty/end slicing, invalid offsets rejected, nullptr never offset, conversion to `Span<const T>`. |
| ARR-02 | Pass | Explicit `Reserve`; capacity-internal append keeps address; failed reserve keeps values/address/capacity/generation; successful reserve changes address and increments generation; destructor frees storage. |
| ARR-03 | Pass | `FragileElement` fails at k=1 and k=3 relocation: originals intact, generation unchanged, candidate objects destroyed in reverse order (`[20,10]`), retry succeeds; swap-remove and last-item no-move covered. |
| ARR-04 | Pass | `SmallVector<Counted,4>` inline push/clear/transition to heap; failed transition leaves inline values/live count; `SmallVector<FragileElement,2>` rollback destroys only candidate `[10]` in reverse and frees heap block. |
| ARR-05 | Pass | `TrySwapRemove` returns removed/movedFrom/movedTo/moved flags; last element removal reports `moved=false` and invalid indices; out-of-range rejected; non-trivial destructors balanced. |
| ARR-06 | Pass | `SnapshotPublisher`/`Snapshot`: reader copy retains old values after new publish; writer mutation not visible to snapshot; failed allocation publish leaves old snapshot/generation intact; final reader releases block; k-th snapshot copy failure rolled back preserving published snapshot. |
| ARR-07 | Pass | `Queue<int,5>` physical 8: 4 items + batch of 2 rejected all-or-nothing, order preserved, retry after freeing space yields each item once; empty read leaves output untouched; 200-step reference model and 1024-round differential for capacities 1/5/8; non-trivial Counted queue clear/teardown. |
| HASH-01 | Pass | Robin Hood `FlatHashMap` with forced-collision key type (12 all same hash): all found, missing lookup does not insert or allocate, duplicate insert rejected, insert-or-assign updates, 50-key map probes and deletes. |
| HASH-02 | Pass | Backward-shift delete on collision cluster and 50-key map: removing first/middle/even keys preserves all remaining lookups; repeated delete returns false with no side effect; reinsert works. |
| HASH-03 | Pass | `Reserve`/growth rehash; injected allocation failure returns `OutOfMemory` keeping old capacity/generation/values; subsequent insert succeeds; failed reserve preserves old table; overwrite existing does not allocate. |
| HASH-04 | Pass | `ExportSorted` on maps built in opposite insertion orders yields identical sorted keys/values and identical serialized bytes; capacity failure reports required count; duplicate persistent key comparator rejected with count 0; `StringView` keys sorted lexicographically. |
| Hash primitives | Pass | FNV-1a 64 and versioned XXH3-style `Hash64` locked against known vectors; seed sensitivity; `Mix64`/`HashKey` checked. |
| TEXT-01 | Pass | UTF-8 round-trip through ASCII, 2-byte, CJK (`中`, `文`), non-BMP U+1F600 and embedded NUL; invalid sequences (truncated 2/3/4-byte at start offsets, bad continuation, overlong 2/3/4, surrogate, >U+10FFFF, invalid lead, mid-sequence error after valid code point) report the sequence start offset and preceding code-point count. |
| TEXT-02 | Pass | `StringView` borrow/slice/prefix/suffix/embedded NUL checks; owning `String` copy remains valid after source release; embedded NUL allowed in content, `TryCStr` returns null, `TryAssignCString`/`TryAppendCString` reject embedded NUL preserving old value; OOM on assign/append preserves pointer/capacity/generation/value; move and clear safe. |
| TEXT-03 | Pass | Interning same bytes reuses index; forced constant-hash table stores 24 distinct colliding names with byte comparison; embedded NUL keys distinct; lookup never allocates. |
| TEXT-04 | Pass | Two tables interning identical text both have index 1 but compare unequal due to table identity/instance id; teardown returns all blocks/bytes; table A clear does not affect table B; table destroyed then new table gets distinct instance id; OOM intern preserves existing entries. |
| MATH-01 | Pass | Vec2 arithmetic/dot/cross/length; zero and tiny vector normalize returns false leaving sentinel untouched; nonzero normalize unit length; Rect2 half-open `HasPoint`, intersection/touching edges false, merge, contains, `FromMinMax`, `AABB2D` alias. |
| MATH-02 | Pass | Transform2D parent/child compose matches nested Apply; rotation 90 degrees; inverse round trips; singular (det 0) returns false leaving output unchanged; Mat3 from Transform2D matches Apply and multiply; Mat3 general inverse round trip and singular rejection. |
| MATH-03 | Pass | `DivFloor`/`ModFloor` cases including negatives and sign rules, exhaustive [-50,50]x[-10,10] consistency and floor property, zero divisor and INT_MIN/-1 failure; int32 overflow; `CheckedAdd/Sub/Mul` overflow rejected leaving output unchanged; near-boundary 32/64-bit products. |
| MATH-04 | Pass | PCG32 seed+stream reproducible sequence locked against vectors; different seed/stream differs; default matches (0,1); 64-bit draws fixed order; snapshot/restore reproduces continuation; interleaved streams match independent solo runs; unbiased bound 0..5, bound 0 failure, float [0,1). |

## 4. Verification commands and results

```powershell
$root = 'C:\AA\.temp\NovaEngine\TASK-002-01\foundation-20261215'
$godot = 'C:\AA\.temp\NovaEngine\TASK-001-09\20261214-foundation-3434863e3\upstream'

python -B cmake/check_foundation_links.py --root C:\AA\tools\GameEngine `
  --platform native --compiler g++ `
  --map "$root\native\nova_foundation_tests.map" `
  --binary "$root\native\bin\nova_foundation_tests.exe" `
  --work-dir "$root\verify-native" --godot $godot

python -B cmake/check_foundation_links.py --root C:\AA\tools\GameEngine `
  --platform wasm --compiler em++ `
  --map "$root\wasm\nova_foundation_tests.map" `
  --binary "$root\wasm\bin\nova_foundation_tests.js" `
  --work-dir "$root\verify-wasm" --godot $godot
```

Both commands exit 0. Logs: `verification\native_verify.txt` and
`verification\wasm_verify.txt`.

| Check | Native (g++) | wasm32 (em++) |
| --- | --- | --- |
| Migration ledger | 26 pinned digests; `sources.json` matches probes | same |
| Source closure | 39 C++ files, 246 includes, no forbidden/coupling | same |
| Checker self-test | synthetic transitive `<vector>` + coupling rejected | same |
| Standalone public headers | 29/29 compiled, 0 forbidden project deps | 29/29 compiled, 0 forbidden project deps |
| Link map | 193,748 bytes, no forbidden members, `FoundationVersionTag` present | 37,791 bytes, no forbidden members, `FoundationVersionTag` present |
| Binary imports | `KERNEL32.dll`, `msvcrt.dll`; 49 functions; no window/GPU/UI/audio | 231,429-byte wasm; 3 imports from `env`/`wasi_snapshot_preview1` |
| Upstream sample comparison | 26/26 digests match | 26/26 digests match |
| Result | `RESULT PASS platform=native` | `RESULT PASS platform=wasm` |

The CMake custom targets also pass: `cmake --build --preset
native-mingw-release --target nova_verify_foundation_links` exit 0 and
`cmake --build --preset wasm-emscripten-release --target
nova_verify_foundation_links` exit 0.

Repository checks from `C:\AA\tools\GameEngine`:

| Command | Result |
| --- | --- |
| `python -B scripts/check_docs.py` | exit 0: `OK 142 documents, 7 PRDs, 14 ADRs, 8 specs, 58 requirements, 58 scenarios, 58 tasks, 13 experiments, 446 execution units` |
| `python -B -m unittest discover -s scripts -p "test_*.py"` | exit 0: 43 tests OK |

There are zero STL violations across the new C++ sources and tests. Direct
includes in Foundation are limited to relative Foundation headers and
`<stddef.h>`, `<stdint.h>`, `<limits>`, `<type_traits>`, `<utility>`,
`<initializer_list>`, `<atomic>`, `<new>`, `<string.h>`, `<stdlib.h>`,
`<math.h>`, `<stdio.h>`.

## 5. Known gaps and notes

- No full Godot checkout was compiled or linked. Upstream headers (25) plus the
  license were compared by SHA-256 only; differential tests compare capacity
  rounding and ring-buffer behavior against independent reference models, not
  executed Godot code. `MIGRATION.md` records all intentional differences.
- `Hash64` is a deterministic XXH3-style local algorithm versioned as
  `nova.kHashAlgorithmVersion = 1`; it is not claimed to be bit-identical to
  upstream xxHash. PCG32 is a local implementation of the PCG32 core with
  versioned stream/snapshot behavior.
- Memory accounting, `Shared<T>`/`SharedCount`, and lease tokens were tested
  single-threaded. No multi-threaded stress, ASan/UBSan run, WASM memory-growth
  reentrancy test, or performance/code-size measurement was performed in this
  wave.
- Foundation builds use normal standard-header search per ADR-0012/CPP_STYLE;
  the M0 `-nostdinc++` empty-shell mode is intentionally not applied because
  `<atomic>`, `<type_traits>` and `<new>` support is required.
- `FlatHashMap` keys/values currently require default construction/assignment;
  `Array::TrySwapRemove` requires move assignment. These constraints are
  documented in the headers and are sufficient for the verified use cases.
- `clang-format` and `clang-tidy` were not available on this machine's PATH, so
  formatting/static-tidy checks were not run; warning-clean builds used
  `-Wall -Wextra -Werror` on both compilers instead.
- `scripts/check_docs.py` and the script unit tests were run on the unmodified
  baseline plus new Foundation files; shared task status/evidence tables remain
  for the Integration Lead.

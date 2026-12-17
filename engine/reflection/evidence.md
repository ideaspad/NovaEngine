# TASK-002-03 Wave 1 Evidence: Reflection, Pure C ABI and Binding Generator

Date: 2026-12-15
Scope: FR-002-03 / TEST-002-03 / E02 Wave 1 covering `REF-01..05`,
`VAL-01..03`, `CALL-01..03`, `GEN-01..03`, `ABI-01..04`.

This record covers only `engine/reflection/`, `engine/extension/` and
`tools/binding_generator/`. Root `CMakeLists.txt`, `engine/foundation/`,
`engine/kernel/`, `engine/scene/`, `engine/platform/`, `shells/`, `docs/`,
`specs/` and `probes/` were not edited; the Integration Lead wires the two new
CMake subdirectories into the root after review.

## 1. Deliverables

### Reflection (`engine/reflection/`)

- `value/value_types.hpp`: shared `TypeID`/`TypeGUID`/`PropertyID`/`MethodID`/
  `SignalID`, `EntityHandle` (8 B), `EntityRef` (16 B), `AssetHandle`,
  `CallableRef` (24 B), math value structs and `VariantType`.
- `value/variant.hpp` / `variant.cpp`: fixed 32-byte / 8-byte-aligned
  `Variant` with `static_assert(sizeof(Variant) == 32 && alignof(Variant) == 8)`;
  refcounted COW `String` payload, inline `StringName`, tag validation,
  construction-failure preservation and explicit conversion matrix.
- `registry/type_info.hpp`, `registry/class_db.hpp` / `class_db.cpp`,
  `registry/schema_export.cpp`: transactional `ClassDB` (`TypeGUID` vs dense
  `TypeID`, stable field table, method signatures/defaults/enums, property flag
  rules, overload ambiguity rejection, `Freeze()`, generation-scoped cached
  types, `Reset()`, canonical `ExportApiSchemaJson()`).
- `call/call.hpp` / `call.cpp`: `CallDirect` baseline, `PtrCall` slot-validated
  thunk entry, `VariantCall` argument/default/enum validation and return-slot
  isolation, `ResolveMethod` overload lookup.
- `reflection.hpp`, `CMakeLists.txt`, `tests/` (`test_harness.hpp`,
  `test_main.cpp`, `test_registry.cpp`, `test_value.cpp`, `test_call.cpp`,
  `test_schema.cpp`) and `verify.py`.

### C99 Extension ABI (`engine/extension/`)

- `nova_extension_api.h`: strict C99 public header with `struct_size` /
  `abi_major` / `abi_minor` prefix negotiation, required prefix size macro,
  `GetProcAddress`-style `nova_extension_host_get_proc`, host function
  prototypes, language table v1, value clone/release, report error and
  owner-domain allocation protocol (all `extern "C"` guarded, no C++ `bool`).
- `nova_extension.c`: pure C99 host runtime (token validation/revocation,
  short-struct and ABI major/minor checks, duplicate/callback validation,
  language registry, allocator table with cross-domain/double-free detection,
  diagnostics).
- `mock_c99_lang.h` / `mock_c99_lang.c`: independent pure C99 Mock
  `ScriptLanguage` (`c99-mock`, owner domain 2) registering through host procs,
  executing methods/properties, snapshot/restore with validation, rejecting bad
  inputs without state corruption and freeing state through host `Free`.
- `CMakeLists.txt` (strict C99 options for C targets; C++ test host uses
  `nova_apply_own_target_options` and links `nova_foundation`) and
  `tests/test_extension_main.cpp`.

### Binding generator (`tools/binding_generator/`)

- `export_schema.py`: canonical `api_schema.json` exporter, deterministic
  digest, sorts tables/flags, strips paths/timestamps/host metadata.
- `generate.py`: pure Python 3.11+ stdlib generator emitting `engine_c_api.h`
  (C99), `das_bindings.hpp` (C++20 no-STL) and `DAS_GAME_API.md`.
- `verify_generated.py`: compiles generated C99/C++20 standalone on both
  toolchains, scans for ADR-0012 STL violations and private includes, includes
  negative injections.
- `tests/test_generator.py`, `tests/fixtures/sample_api_schema.json`,
  `tests/fixtures/invalid_unmapped_type.json`, `README.md`.

## 2. Environment and build root

- Windows x64, MinGW GCC 15.1.0, CMake 3.27.0-rc4, Ninja 1.13.1.
- Emscripten 3.1.41, Node 26.8.1, Python 3.11.0.
- All build directories, test binaries, generated outputs and logs:
  `C:\AA\.temp\NovaEngine\TASK-002-03\reflection-20261215\`

Run from `C:\AA\tools\GameEngine`:

```powershell
python -B engine/reflection/verify.py
```

Exit code 0. The driver creates `cmake_wrapper/CMakeLists.txt` under the build
root, which includes the repository's `cmake/NovaFoundation.cmake` and adds
the repository's `engine/reflection/CMakeLists.txt` and
`engine/extension/CMakeLists.txt`; log files are in
`reflection-20261215\logs\` and the machine-readable result is
`verification_summary.json`.

Representative commands run by the driver:

```powershell
# Native MinGW x64 + Ninja
cmake -S <root>/cmake_wrapper -B <root>/native -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_CXX_COMPILER=g++ -DCMAKE_C_COMPILER=gcc
cmake --build <root>/native --target nova_reflection_tests nova_extension_tests
<root>/native/bin/nova_reflection_tests.exe
<root>/native/bin/nova_extension_tests.exe

# Emscripten wasm32 + Ninja + Node
emcmake cmake -S <root>/cmake_wrapper -B <root>/wasm -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build <root>/wasm --target nova_reflection_tests nova_extension_tests
node <root>/wasm/bin/nova_reflection_tests.js
node <root>/wasm/bin/nova_extension_tests.js

# Strict C99 compile checks (extension host, mock, header probe)
gcc -std=c99 -Wall -Wextra -Werror -pedantic -I engine/extension -c ... -o <root>/c99/gcc_*.o
emcc -std=c99 -Wall -Wextra -Werror -pedantic -I engine/extension -c ... -o <root>/c99/emcc_*.o

# Schema -> canonical schema -> generated bindings -> compile/STL verification
<root>/native/bin/nova_reflection_tests.exe --emit-schema > <root>/generated/native_raw_api_schema.json
node <root>/wasm/bin/nova_reflection_tests.js --emit-schema > <root>/generated/wasm_raw_api_schema.json
python -B tools/binding_generator/export_schema.py --input ... --output <root>/generated/api_schema.json --digest-out ...
python -B tools/binding_generator/generate.py --schema <root>/generated/api_schema.json --out-dir <root>/generated/bindings --manifest ...
python -B tools/binding_generator/verify_generated.py --out-dir <root>/generated/bindings `
  --c-compilers gcc,emcc --cpp-compilers g++,em++ --work-dir <root>/generated/verify_generated_work

# Python generator unit tests and repository checks
python -B -m unittest discover -s tools/binding_generator/tests -p "test_*.py" -v
python -B scripts/check_docs.py
```

## 3. Results

### Dual-target test counts

| Suite | Native MinGW x64 | Emscripten wasm32 / Node | Parity |
| --- | --- | --- | --- |
| `nova_reflection_tests` (REF/VAL/CALL/GEN-01) | 12 cases, 528 checks, 0 failures, exit 0 | 12 cases, 528 checks, 0 failures, exit 0 | 16-line output identical after CRLF/LF normalization |
| `nova_extension_tests` (ABI-01..04 + C99 Mock) | 4 cases, 201 checks, 0 failures, exit 0 | 4 cases, 201 checks, 0 failures, exit 0 | identical after excluding pointer-width `EXT_ABI_VALUES` line |
| `Variant` layout | `VARIANT_LAYOUT size=32 align=8` | `VARIANT_LAYOUT size=32 align=8` | equal |
| Strict C99 compile (`-std=c99 -Wall -Wextra -Werror -pedantic`) | `gcc`: 3/3 files exit 0 | `emcc`: 3/3 files exit 0 | equal |
| Binding generator unit tests | 9 tests OK; generated C99 compiled with gcc+emcc, C++20 with g+++em++ | same | all 9 passed under both compiler pairs |
| Canonical `api_schema.json` | two runs identical; `export_schema.py` exit 0 | `--emit-schema` exit 0; canonical output equal to native | SHA-256 `e536838aaebe0d0ccc7c1e9d037626950b6fc4f001b189168f926d8dfa701b83` |
| `engine_c_api.h` / `das_bindings.hpp` / `DAS_GAME_API.md` | two generation runs byte-identical | same canonical schema used | hashes below |
| `scripts/check_docs.py` | exit 0: `OK 142 documents, 7 PRDs, 14 ADRs, 8 specs, 58 requirements, 58 scenarios, 58 tasks, 13 experiments, 446 execution units` | n/a | zero STL violations |

Native `EXT_ABI_VALUES init_required=32 table_required=112`; wasm32
`init_required=20 table_required=64` — expected pointer-width difference in
the prefix sizes; both pass prefix, short-struct, ABI major/minor and token
tests. Generated output SHA-256 manifest:

| File | SHA-256 |
| --- | --- |
| `engine_c_api.h` | `179a10ff9edd168e38e2b285b1273a863e96084c530f2d4e75b1b17163f8df11` |
| `das_bindings.hpp` | `97fcb339c75243cb93e867dcbc0e6200580253b0fa9542783f9a51b7d39457d2` |
| `DAS_GAME_API.md` | `d5bc64450b4a65c43f6d5f7278c4d3d77ff74e169edc4f3aeb88a17db5c495c8` |

### Per-case checks (identical counts on both targets)

| Case | Checks |
| --- | ---: |
| REF-01 TypeGUID vs dense TypeID and duplicate rejection | 25 |
| REF-02 stable field table rollback and property flags | 22 |
| REF-03 method signatures, overloads and resolution | 30 |
| REF-04 defaults and enum validation | 25 |
| REF-05 Freeze, cached generations and Reset rebuild | 30 |
| VAL-01 fixed 32B Variant layout and invalid tag rejection | 51 |
| VAL-02 non-trivial String ownership/failure preservation | 40 |
| VAL-03 explicit conversion matrix | 138 |
| CALL-01 static direct-call baseline and stale target rejection | 19 |
| CALL-02 PtrCall parity and slot validation | 27 |
| CALL-03 VariantCall defaults, enums and result isolation | 56 |
| GEN-01 canonical schema export determinism and ordering | 60 |
| ABI-01 init info prefix/version negotiation and tokens | 41 |
| ABI-02 capability proc query and missing symbol diagnostics | 30 |
| ABI-03 owner alloc/free domain protocol and value clone/release | 46 |
| ABI-04 C99 Mock ScriptLanguage registration/calls/snapshot/unload | 84 |

## 4. Per-item status

| Item | Status | Evidence and counterexample observed |
| --- | --- | --- |
| REF-01 | Pass | Same types registered A,B vs B,A get swapped dense `TypeID`s (1/2 vs 2/1) while `TypeGUID` lookup plus `stableFieldId` resolves the same field; duplicate `TypeGUID` and duplicate name rejected with `AlreadyExists`, registry count/generation unchanged. |
| REF-02 | Pass | Fields keyed by non-zero 64-bit `stableFieldId`; duplicate field in same type, zero field ID, `Transient+Save` flags and `Animatable` without `Writable` all rejected with full type rollback; valid flag combinations register with dense `PropertyID`. |
| REF-03 | Pass | Param/return/default tables expose `Int64`/`Float64`/`Nil` methods and parameter defaults; duplicate same-signature overload and prefix-with-default ambiguity rejected; distinct overloads resolve by argument types; >16 params and unsupported return type rejected. |
| REF-04 | Pass | Enum registration validates unique GUID/name/value names and numbers; `spawn` fills missing trailing enum/count defaults; invalid enum default at registration, unknown enum GUID, non-Int64 enum param, non-trailing default and default type mismatch all rejected; invalid enum value at call rejected. |
| REF-05 | Pass | `Freeze()` blocks type/enum mutation while lookups remain readable; cached `{id, generation, info}` resolves after freeze, returns null after `Reset()`/rebuild and after any later structure change; rebuilt types get new IDs while GUID lookup still works. |
| VAL-01 | Pass | Compile-time and runtime checks show `sizeof(Variant)==32 && alignof(Variant)==8` on x64 and wasm32; all supported tags validate and round-trip getters; injected tag 250 rejected (`InvalidArgument`), `Array`/`Dictionary` rejected (`UnsupportedPlatform`), invalid `StringName`/`Callable` payloads rejected, invalid copy preserves destination. |
| VAL-02 | Pass | `String` value payload is refcounted (copies retain, move empties source, final destroy frees control block + buffer, allocator blocks return to 0); failed allocation in `TrySetString` and invalid `TryCopyFrom` leave previous value and refcount intact; replacing a String detaches COW cleanly. |
| VAL-03 | Pass | Same-type lossless conversion for all 15 supported types; Bool/Int64/Float64 exact widening/narrowing rules; `2^53+1 -> Float64`, `INT64_MAX -> Float64`, fractional/NaN/Inf/out-of-range `Float64 -> Int64`, `2/0.5 -> Bool`, `String -> Int64/StringName`, `EntityHandle -> AssetHandle`, unsupported targets all rejected leaving output sentinel unchanged; `StringName -> String` allocates and OOM leaves output unchanged. |
| CALL-01 | Pass | Typed direct call returns 15 and mutates state/checksum; stale generation, wrong world key, wrong index, null instance, invalid expected entity and null function all fail before touching state. |
| CALL-02 | Pass | `PtrCall` produces identical result and state to `CallDirect`; wrong slot type, wrong size, insufficient alignment, misaligned argument pointer, null data, wrong count, null/small/misaligned return slot and missing thunk rejected with state/call count/return sentinel unchanged. |
| CALL-03 | Pass | `VariantCall` fills 1/2 trailing defaults, validates count/type/enum values; zero args, too many args, wrong type, invalid enum (3/0), null instance, injected thunk failure, wrong return type and missing thunk all return errors while the sentinel return `Variant` stays unchanged; overload resolution via `CallVariantByName` and three-channel parity (`CallDirect`/`PtrCall`/`VariantCall` same result, score, calls, dirty flags, checksum) confirmed. |
| GEN-01 | Pass | `ClassDB::ExportApiSchemaJson` twice yields identical bytes/digest; registry with reversed type registration order yields identical schema; schema has no runtime IDs, byte offsets, paths, timestamps or host metadata; ordering by GUID/stableFieldId/method signature confirmed; enum-only registry differs; `export_schema.py` two runs with changed paths/timestamps/order produce identical canonical JSON and SHA-256; native vs wasm emitted raw schemas canonicalize identically. |
| GEN-02 | Pass | `generate.py` emits `engine_c_api.h`, `das_bindings.hpp` and `DAS_GAME_API.md` byte-identically on repeated runs; expected enum macros, property getters/setters (only Writable), overload-mangled symbols (`nova_player_scale__i64`/`__f64`), field ID constants, descriptor tables and docs confirmed; unmapped field type `BogusType` on `Player.health` fails with `unmapped type 'BogusType' at type 'Player' field 'health'` and writes no output; unmapped method parameter/return and unknown enum GUID report method/parameter context; invalid identifiers and ABI major 2 rejected. |
| GEN-03 | Pass | `verify_generated.py` compiles `engine_c_api.h` with gcc and emcc (`-std=c99 -pedantic`), `das_bindings.hpp` and a combined TU with g++ and em++ (`-std=c++20 -fno-exceptions -fno-rtti -Werror`); STL/include scan reports zero violations; negative control injects `#include <vector>`/`std::vector` and a private `engine/kernel/core/kernel.hpp` include and both are detected (CLI returns nonzero). |
| ABI-01 | Pass | Full init info loads C99 mock; a short compatible prefix buffer (`struct_size = NOVA_EXT_INIT_INFO_REQUIRED_SIZE`) loads cleanly; truncated `struct_size` rejected with `SHORT_STRUCT`; `abi_major=2` and language table `abi_minor=1 > host minor 0` rejected with `ABI_MISMATCH`; revoked token rejected with `INVALID_TOKEN`; registered language preserved on all failures. |
| ABI-02 | Pass | `QueryProc` resolves known capability and returns `MISSING_SYMBOL` with `missing host symbol: does_not_exist_v1` diagnostic; mock reports missing required `nova_language_register_v1` with proc name in host diagnostic and returns `MISSING_SYMBOL`; optional `nova_debug_trace_v1` present sets `NOVA_LANG_CAP_DEBUG_TRACE` and traces once, absent loads cleanly with capability bit clear and trace count 0; missing `nova_report_error_v1` still rejects cleanly. |
| ABI-03 | Pass | Host `Alloc` returns 64/32-byte-aligned pointers and tracks count/bytes; cross-domain free rejected with `CROSS_DOMAIN` leaving pointer valid/allocation live; owner free succeeds; double/invalid/null free and invalid domain/size/alignment args rejected; `value_clone`/`value_release` copy and zero borrowed string values and reject invalid kind/null; `report_error` copies/truncates to capacity-1 with NUL and rejects null text; revoked token rejects all host procs. |
| ABI-04 | Pass | Pure C99 mock registers via `get_proc_address`; create uses owner-domain host alloc (1 live block), `add_score`/`reset` and property get/set (`score`, `counter`, `name`) work; wrong type/count/out-null/unknown names leave state intact; snapshot too-small reports required size, snapshot is deterministic; corrupt magic/version/name length and truncated/null restore rejected with state intact; valid restore returns exact prior state; invalid table registration attempts (duplicate, missing callback, short table, wrong major/minor, empty name, null table) reject while existing language remains registered/callable; destroy frees allocation (0 live), unregister removes language, second unregister returns `NOT_FOUND`, reload works end-to-end. |

## 5. Notes and gaps

- Root `CMakeLists.txt` was intentionally not modified. Integration requires
  adding `add_subdirectory(engine/reflection)` and
  `add_subdirectory(engine/extension)` after the Foundation include.
  `engine/extension/CMakeLists.txt` calls `enable_language(C)` when needed and
  applies strict C99 flags to the pure C targets; its C++ test host uses
  `nova_apply_own_target_options` and links `nova_foundation` (and
  `nova_reflection` when the target exists).
- `das_bindings.hpp` is a self-contained C++20 no-STL descriptor/enum/field-ID/
  C-symbol binding header. Real daScript SDK binding (`addExtern`, DVM-01..05,
  L1 hot reload) belongs to the later daScript wave and was not compiled or
  linked here; the header deliberately avoids daScript SDK headers.
- `VariantType::Array` and `Dictionary` are reserved tags per `docs/scripting.md`
  and explicitly rejected (`UnsupportedPlatform`) in this wave; COW container
  payloads are not implemented yet.
- `CallDirect`/`PtrCall`/`VariantCall` parity uses a deterministic in-test
  state machine (result, state fields, call count, dirty flags, checksum), not
  a throughput benchmark; E02 1K–50K throughput measurements remain future work.
- Tests are single-threaded. No ASan/UBSan, wasm memory-growth/reentrancy, or
  performance/code-size measurements were run; `clang-format`/`clang-tidy`
  were not available on PATH, so warning-clean `-Wall -Wextra -Werror` builds
  on both compilers were used.
- Extension `EXT_ABI_VALUES` required prefix sizes differ between native x64
  and wasm32 (32/112 vs 20/64 bytes) because they embed pointer-width fields;
  all negotiation checks pass on both targets. Function-pointer casts through
  `get_proc_address` are executed on wasm32 under Node, verifying the exact
  prototype round-trip for the exercised host functions.
- Shared task tables in `specs/` and `docs/` remain untouched for the
  Integration Lead to update after review.

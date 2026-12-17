# NovaEngine Binding Generator (GEN-01..03)

Python 3.11+ standard-library-only tooling that consumes canonical reflection
schema (`api_schema.json`) and emits deterministic bindings:

- `engine_c_api.h`: strict C99, self-contained C ABI declarations.
- `das_bindings.hpp`: C++20, no-STL, self-contained descriptor tables, enum
  classes, value structs, stable field IDs and stable C symbol names.
- `DAS_GAME_API.md`: deterministic API documentation.

## Commands

From `C:\AA\tools\GameEngine`:

```powershell
# 1. Canonicalize a raw schema (strips paths/timestamps, sorts tables, digest)
python -B tools/binding_generator/export_schema.py `
  --input raw_api_schema.json --output api_schema.json --digest-out api_schema.sha256

# 2. Generate bindings (all outputs are generated in memory before writing)
python -B tools/binding_generator/generate.py `
  --schema api_schema.json --out-dir generated --manifest manifest.json

# 3. Compile generated C99/C++20 on both toolchains and run STL/include scans
python -B tools/binding_generator/verify_generated.py `
  --out-dir generated --c-compilers gcc,emcc --cpp-compilers g++,em++ `
  --work-dir verify_generated_work

# 4. Generator unit tests
python -B -m unittest discover -s tools/binding_generator/tests -p "test_*.py" -v
```

## Schema notes

- 64-bit identifiers (`guid`, `stableFieldId`) and `Int64` default values are
  JSON strings; runtime dense IDs and C++ byte offsets are never exported.
- Enums are sorted by GUID, values by numeric value then name, types by GUID,
  properties by `stableFieldId`, methods by name/signature, flags in ADR order.
- Unmapped types (including `Array`/`Dictionary` in this wave) are rejected by
  `generate.py` with an error naming the exact type and field/method/parameter,
  e.g. `unmapped type 'BogusType' at type 'Player' field 'health'`.
- Generated headers are self-contained (only `<stdint.h>` and `<stddef.h>`),
  free of ADR-0012 forbidden STL headers/types and free of private includes.

The C++ reflection test executable can emit the live ClassDB sample schema
with `nova_reflection_tests --emit-schema` (works on both native and wasm32
Node targets); `engine/reflection/verify.py` runs the full pipeline.

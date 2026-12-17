# Foundation Godot Migration Ledger (MIG-01..04)

Upstream sample: [Godot 4.5.1-stable](https://github.com/godotengine/godot/releases/tag/4.5.1-stable),
commit `f62fdbde15035c5576dad93e586201f4d41ef0cb`.
`sources.json` is byte-identical to `probes/foundation/sources.json` and locks the upstream
paths and SHA-256 digests. `LICENSE-Godot.txt` matches the upstream `LICENSE.txt` digest
recorded there.

## Source-to-local mapping

| Upstream path (commit above) | Local unit | Preserved behavior | Intentional differences |
| --- | --- | --- | --- |
| `core/typedefs.h` (`nearest_power_of_2`) | `memory/capacity.hpp` `NextPowerOf2` | Zero stays zero, 1 -> 1, 5 -> 8, 2^31 -> 2^31 | Requests above 2^31 fail explicitly without writing the output. `CheckByteSize` and `AlignUpChecked` validate byte multiplication and alignment overflow before allocation; wasm32 rejects 2^31 x 4 bytes while multiplying in the target width. |
| `core/templates/ring_buffer.h` | `sequence/queue.hpp` `Queue<T, LogicalCapacity>` | Power-of-two physical storage and masked wrap-around | Explicit logical vs physical capacity (logical 5 / physical 8) instead of a reserved empty slot. Batches are accepted all-or-nothing instead of partially. Reads from empty leave the output untouched. Supports non-trivial elements with manual construction. |
| `core/templates/local_vector.h` | `sequence/array.hpp` `Array<T>`, `sequence/small_vector.hpp` `SmallVector<T,N>` | Contiguous storage, swap-remove with affected indices, trivial relocation where safe, inline small storage as a local extension | Reserve and write are separate: append never grows implicitly. Failed relocation destroys constructor candidates in reverse order and keeps the old storage. Swap-remove reports the moved item's old and new indices (or no move for the last item). |
| `core/templates/span.h` | `sequence/span.hpp` `Span<T>`, `text/string_view.hpp` `StringView` | Borrowed pointer + length, empty ranges allowed | Slices validate the start offset before comparing the remainder; a null data pointer is never offset. Strings count bytes and are validated as UTF-8 separately. |
| `core/templates/hash_map.h` | `hash/flat_hash_map.hpp` `FlatHashMap<K,V>` | Robin Hood probing and backward-shift deletion | Lookup never inserts. Rehash failure keeps the old table fully queryable. Traversal order is unspecified; `ExportSorted` emits a caller-ordered stable view and rejects duplicate persistent keys. |
| `core/string/ustring.h`, `core/string/string_name.h` | `text/utf8.hpp`, `text/string.hpp`, `text/string_view.hpp`, `text/string_name.hpp` | UTF-16/32 code units upstream vs UTF-8 byte interface locally; interned name equality | UTF-8 validation reports the starting byte offset of truncated or ill-formed sequences. Owning strings may hold embedded NUL bytes but C-string entry points reject them. The intern table is per instance; equal indices from two tables are never equal. |
| `core/templates/rid_owner.h`, `core/templates/paged_allocator.h` | `memory/paged_pool.hpp` `PagedPool<T,MaxGeneration>` | Slot reuse detection with a local generation counter | Tickets carry local index + generation; slots that would wrap are quarantined permanently. Pools belong to an explicit allocation context; raw slot addresses must not escape. |
| `core/templates/safe_refcount.h`, `core/os/memory.h` | `memory/allocator.hpp`, `memory/ownership.hpp` | Atomic reference counting; central allocation hooks | No global memory entry point: all owners receive an `AllocatorContext`. `Unique<T>` and `Shared<T>` record their allocation domain; `SharedCount` detects double release and refuses resurrection from zero. |
| `core/math/vector2.h`, `core/math/rect2.h`, `core/math/random_pcg.h` | `math/vec2.hpp`, `math/rect2.hpp`, `math/transform2d.hpp`, `math/integer_math.hpp`, `math/pcg32.hpp` | Two-dimensional vectors, rectangles and PCG32 core | Geometry is checked against Nova's 2D +Y-down column-vector convention. Zero-vector normalization fails explicitly instead of producing NaN. Rect2 keeps Godot's half-open boundary convention. PCG32 stream is versioned and supports state snapshots; integer math rejects overflow before mutation. |

## Minimal include closure (MIG-02)

Every file under `engine/foundation/` includes only:

- relative Foundation headers inside `engine/foundation/`, and
- the language/numeric/synchronization support headers permitted by ADR-0012:
  `<stddef.h>`, `<stdint.h>`, `<limits>`, `<type_traits>`, `<utility>`,
  `<initializer_list>`, `<atomic>`, `<new>`, `<string.h>`, `<stdlib.h>`,
  `<math.h>`, `<stdio.h>`.

No upstream Godot header, `Object`, `ClassDB`, `SceneTree`, `Engine`, `OS` singleton,
rendering server, or platform shell is referenced. `cmake/check_foundation_links.py`
fails if a Foundation source includes anything outside this closure, references
Godot object/global-state identifiers, or links a window/GPU/UI/audio library.
`engine/foundation/tests/test_migration.cpp` exercises the differential cases and
two-instance isolation (allocator, intern table, random stream) to confirm that no
hidden global singleton couples instances.

## Differential cases (MIG-04)

1. Capacity rounding inputs `0, 1, 5, 2^31, 2^31+1, UINT32_MAX` compared against an
   independent reference implementation of the upstream algorithm; byte-size checks
   validate the actual allocatable size separately (2^31 x 4 on wasm32 fails while
   rounding succeeds).
2. Ring buffer logical 5 / physical 8: wrap, full, batch reject-all, retry after
   releasing space, and empty read not overwriting the output.
3. Migration differences: swap-remove reports indices, failed array growth preserves
   old values, interned indices are instance-scoped, and two independent instances
   of allocators, intern tables and PRNG streams do not observe each other.

## License

Migrated algorithms are distributed under the upstream MIT license in
`LICENSE-Godot.txt`; copyright and modification notes remain in local headers.
Godot's external libraries are not imported by Foundation and therefore keep their
own licenses if later taken.

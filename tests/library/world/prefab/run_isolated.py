"""Install NovaWorld once, then run the lifetime and Prefab applications on Windows x64.

Use --sdk for the directory containing files.json, runtime, modules, dev and ship.
Give --out a new path outside the checkout and the original SDK.
"""

import importlib.util
from pathlib import Path
import struct


HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("lifetime", HERE.parent / "lifetime/run_isolated.py")
lifetime = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(lifetime)
embed = lifetime.embed

PREFAB = 0xB500000000000002
HALO = 0xA001002003004005
OUTER = 0xC500000000000001
BRANCH = 0xC500000000000002
LEAF = 0xC500000000000003


def encode_block(guid, nodes):
    """Independent NBL1 fixture writer. No pack, catalog or private engine API is needed."""
    node_rows = []
    components = []
    fields = []
    for local_id, rows in nodes:
        node_rows.append((local_id, len(components), len(rows)))
        for type_guid, values in rows:
            components.append((type_guid, len(fields), len(values)))
            fields.extend(values)
    body = bytearray(struct.pack("<IIII", len(node_rows), len(components), len(fields), 0))
    for row in node_rows + components:
        body.extend(struct.pack("<QII", *row))
    for field in fields:
        body.extend(struct.pack("<QQQBB6x", *field))
    # All three tables are multiples of eight bytes. No trailing padding is needed.
    header = struct.Struct("<4sHBBQII")
    return header.pack(b"NBL1", 1, 2, 0, guid, header.size + len(body), 0) + body


def prepare_blocks(directory):
    sample = lifetime.project_sample()
    blade = sample["art/blade.png.meta"]
    texture = (1, int(blade["guid"], 16), int(blade["import"]["slices"][0]["localId"]), 1, 1)

    def placement(local_id, target):
        # Intrinsic field 2 points to a whole Prefab, without a local ID.
        return local_id, [(PREFAB, [(2, target, 0, 2, 0)])]

    # The caller visits site 91 before 17, opposite to the serialized order.
    # The empty intrinsic component remains present even on the Halo node.
    root = (1, [(PREFAB, [])])
    blocks = {
        "outer": encode_block(OUTER, [root, placement(17, BRANCH), placement(91, BRANCH)]),
        "branch": encode_block(BRANCH, [root, placement(4, LEAF)]),
        "leaf": encode_block(LEAF, [(9, [(PREFAB, []), (HALO, [texture])])]),
    }
    for name in ("main", "preview"):
        asset = sample[f"prefabs/{name}.json"]
        node, = asset["nodes"]
        image = node["image"]
        key = "key" if name == "main" else "guid"
        embed.require(image[key] == blade[key] and int(image["localId"]) == texture[2],
                      f"V05 {name} no longer references the blade slice")
        nodes = [(int(node["localId"]), [(PREFAB, [texture])])]
        blocks[name] = encode_block(int(asset["guid"], 16), nodes)

    directory.mkdir()
    expected = {"outer": 200, "branch": 136, "leaf": 120, "main": 104, "preview": 104}
    for name, size in expected.items():
        embed.require(len(blocks[name]) == size, f"unexpected block size for {name}")
        (directory / f"{name}.nbl1").write_bytes(blocks[name])
    return embed.inventory(directory)


def main():
    run, origin, inputs = lifetime.start(__doc__, ("lifetime", "prefab"))
    work = run.work
    blocks = work / "blocks"
    manifest = {"script": embed.digest(Path(__file__)), "blocks": prepare_blocks(blocks),
                "source": embed.digest(work / "inputs.json")}
    embed.write_json(work / "prefab-inputs.json", manifest)
    summary = {"provider": lifetime.install(run), "prefab_inputs": embed.digest(work / "prefab-inputs.json")}
    for profile in ("dev", "ship"):
        summary[profile] = lifetime.consume(run, profile, origin)
        summary[f"prefab-{profile}"] = lifetime.consume(
            run, profile, origin, project="prefab", headers=("world_prefab.hpp",),
            extra_symbols=("PreparePrefab", "LocatePrefab"), options=(f"-DNOVA_PREFAB_BLOCKS={blocks.as_posix()}",))
        embed.require(embed.inventory(blocks) == manifest["blocks"], f"modified NBL1 input in {profile}")
    lifetime.finish(run, inputs, summary)
    print(f"Installed lifetime and Prefab applications passed twice per profile. See {work / 'summary.json'}")


if __name__ == "__main__":
    main()

"""Produce corrupt 09 deliveries paired with their unmodified recovery inputs for TEST-010-10."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory


_BLADE = "c300000000000012"
_MAIN = "c300000000000021"
_PREVIEW = "c300000000000022"
_FILES = ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack")


def _canonical(value):
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"), allow_nan=False).encode()


def _digest(data):
    return sha256(data).hexdigest()


def _binding(catalog):
    packs = {key: {"file": p["file"], "size": p["size"]} for key, p in catalog["packs"].items()}
    return sha256(_canonical({**catalog, "packs": packs})).digest()


def _load(data, rows, key):
    directory = data / "out" / key
    files = {name: (directory / name).read_bytes() for name in _FILES}
    delivery = json.loads(files["delivery.json"])
    catalog = json.loads(files["catalog.json"])
    profile, target, _ = key.split("/")
    args = [key, target, {"d": "development", "s": "shipping"}[profile], str(delivery["abi"]),
            delivery["compatibility"], _digest(files["delivery.json"])]
    revision = _digest(files["catalog.json"])
    if (rows[key] != args or delivery["target"] != target or delivery["profile"] != args[2]
            or catalog["target"] != target or catalog["compatibility"] != args[4]
            or delivery["catalog"]["sha256"] != revision or delivery["contentRevision"] != revision
            or delivery["packs"] != catalog["packs"] or delivery["linked"] is not False):
        raise ValueError(f"Unmatched input or pin for {key}")
    for group, descriptor in catalog["packs"].items():
        raw = files[group + ".pack"]
        if (raw[:4] != b"NPK1" or raw[48:80] != _binding(catalog) or descriptor["file"] != group + ".pack"
                or len(raw) != descriptor["size"] or _digest(raw) != descriptor["sha256"]):
            raise ValueError(f"Unmatched input pack for {key}/{group}")
    return files, args


def _seal(files, catalog):
    # Hashes form a chain. The NPK1 binding omits only pack hashes, keeping the
    # block descriptors and the graph. Recompute it before hashing each pack.
    binding = _binding(catalog)
    for group, description in catalog["packs"].items():
        name = group + ".pack"
        raw = files[name]
        files[name] = raw[:48] + binding + raw[80:]
        description["sha256"] = _digest(files[name])
    files["catalog.json"] = _canonical(catalog)
    receipt = json.loads(files["delivery.json"])
    receipt["packs"] = catalog["packs"]
    receipt["contentRevision"] = receipt["catalog"]["sha256"] = _digest(files["catalog.json"])
    files["delivery.json"] = _canonical(receipt)


def _pin_cases(files, args):
    for index, value, name in (
        (1, "web" if args[1] == "windows" else "windows", "target"),
        (2, "shipping" if args[2] == "development" else "development", "profile"),
        (3, "2" if args[3] == "1" else "1", "abi"),
        (4, "0" * 64, "compatibility"),
        (5, "0" * 64, "delivery"),
    ):
        pins = args.copy()
        pins[index] = value
        fault = "Digest" if index == 5 else "Version"
        yield f"{fault}-Delivery-x-pin-{name}", files, pins


def _physical_cases(files):
    for name, member in (("delivery.json", "Delivery"), ("catalog.json", "Catalog"), ("startup.pack", "Startup")):
        yield f"Missing-{member}-x-absent", {k: v for k, v in files.items() if k != name}
    startup = files["startup.pack"]
    yield "Truncated-Startup-x-short", {**files, "startup.pack": startup[:-1]}
    yield "Trailing-Startup-x-extra", {**files, "startup.pack": startup + b"0"}
    for offset, name in ((0, "magic"), (4, "version"), (6, "target"), (7, "group"),
                         (8, "count"), (12, "reserved"), (16, "compatibility"), (48, "binding")):
        broken = bytearray(startup)
        broken[offset] ^= 1
        yield f"Pack-Startup-{offset}-{name}", {**files, "startup.pack": bytes(broken)}
    yield "Digest-Catalog-x-stale", {**files, "catalog.json": files["catalog.json"] + b" "}
    yield "Json-Delivery-x-trailing", {**files, "delivery.json": files["delivery.json"] + b" "}
    receipt = json.loads(files["delivery.json"])
    if "sourceMap" in receipt:
        del receipt["sourceMap"]
    else:
        receipt["sourceMap"] = {"file": "sources.json", "sha256": "0" * 64}
    yield "Json-Delivery-x-map", {**files, "delivery.json": _canonical(receipt)}


def _catalog_cases(sample):
    if sample == "rich":
        yield "Key", "duplicate-alias", lambda c: c["assets"][_BLADE]["aliases"].insert(1, "game:gear/blade")
        yield "Key", "alias-order", lambda c: c["assets"][_BLADE]["aliases"].reverse()
        yield "LocalId", "slice-order", lambda c: c["assets"][_BLADE]["slices"].reverse()
        yield "LocalId", "node-duplicate", lambda c: c["assets"][_MAIN]["nodes"][1].update(localId="1")
        yield "Graph", "shared-edge", lambda c: c["graph"]["edges"].pop(1)
        yield "Graph", "dependency-order", lambda c: c["graph"]["dependencies"][_PREVIEW].reverse()
        yield "Graph", "edge-order", lambda c: c["graph"]["edges"].insert(1, c["graph"]["edges"].pop(3))
        return
    if sample == "halo":
        def field(c):
            return c["assets"][_MAIN]["nodes"][0]["components"][1]["fields"][1]

        yield "Type", "nan", lambda c: field(c).update(bits=0x7FC00000)
        yield "Type", "unknown-kind", lambda c: field(c).update(type="int32")
        yield "Type", "duplicate-id", lambda c: field(c).update(stableFieldId="1")
        yield "Graph", "project-field", lambda c: c["graph"]["edges"][0].update(stableFieldId="5")
        return
    yield "Key", "uppercase", lambda c: c["assets"][_MAIN].update(key="Game:unit/main")
    yield "Key", "key-segment", lambda c: c["assets"][_MAIN].update(key="game:unit//main")
    yield "Key", "shadow", lambda c: c["assets"][_MAIN].update(aliases=["game:gear/blade"])
    yield "Catalog", "zero-width", lambda c: c["assets"][_BLADE].update(width=0)
    yield "Catalog", "slice-rect", lambda c: c["assets"][_BLADE]["slices"][0].update(rect=[1, 1, 2, 2])
    yield "LocalId", "slice-leading-zero", lambda c: c["assets"][_BLADE]["slices"][0].update(localId="07")
    yield "LocalId", "slice-overflow", lambda c: c["assets"][_BLADE]["slices"][0].update(localId=str(2**64))
    yield "Type", "wrong-guid", lambda c: c["assets"][_MAIN].update(typeGuid="b500000000000001")
    yield "Version", "asset-version", lambda c: c["assets"][_MAIN].update(version=2)
    yield "Pack", "offset", lambda c: c["assets"][_MAIN].update(offset=80)
    yield "Graph", "order", lambda c: c["graph"]["order"].reverse()
    yield "Graph", "order-duplicate", lambda c: c["graph"]["order"].append(_MAIN)
    yield "Graph", "group-duplicate", lambda c: c["graph"]["onDemand"].append(_MAIN)
    yield "Graph", "group-incomplete", lambda c: c["graph"]["startup"].remove(_BLADE)
    yield "Graph", "dependencies-absent", lambda c: c["graph"]["dependencies"].pop(_BLADE)
    yield "Graph", "dependencies-extra", lambda c: c["graph"]["dependencies"][_MAIN].append(_BLADE)
    yield "Graph", "edge-absent", lambda c: c["graph"]["edges"].pop()
    yield "Graph", "edge-duplicate", lambda c: c["graph"]["edges"].append(c["graph"]["edges"][-1])
    for name, change in (
        ("node", {"nodeLocalId": "2"}), ("field-path", {"field": "nodes[0].bad"}),
        ("field-id", {"stableFieldId": "2"}), ("slice", {"localId": "8"}),
        ("self", {"target": _MAIN}), ("missing", {"target": "d300000000000099"}),
        ("type", {"expectedType": "Prefab"}), ("component", {"typeGuid": "b500000000000001"}),
    ):
        yield "Graph", "edge-" + name, lambda c, patch=change: c["graph"]["edges"][0].update(patch)
    for name, change in (("source", {"source": "old.json"}), ("index", {"field": "groups.startup[00]"}),
                         ("field", {"field": "groups.onDemand[0]"}), ("missing", {"guid": "d300000000000099"})):
        yield "Graph", "root-" + name, lambda c, patch=change: c["graph"]["groups"]["startup"][0].update(patch)


def _block_cases(files, sample):
    if sample == "rich":
        return
    if sample == "halo":
        edits = ((_MAIN, 72, "project-guid"), (_MAIN, 168, "scalar"))
    else:
        edits = (
            (_BLADE, 0, "magic"), (_BLADE, 8, "guid"), (_BLADE, 24, "width"),
            (_BLADE, 40, "slice-id"), (_BLADE, 48, "slice-x"), (_BLADE, 64, "pixel"),
            (_MAIN, 32, "fields"), (_MAIN, 40, "node"), (_MAIN, 48, "node-first"),
            (_MAIN, 56, "component"), (_MAIN, 68, "component-count"), (_MAIN, 72, "field-id"),
            (_MAIN, 80, "reference"), (_MAIN, 88, "local"), (_MAIN, 96, "kind"),
            (_MAIN, 97, "presence"), (_MAIN, 98, "padding"),
        )
    for guid, offset, label in edits:
        catalog = json.loads(files["catalog.json"])
        row = catalog["assets"][guid]
        raw = bytearray(files["startup.pack"])
        start = row["offset"]
        if row["pack"] != "startup" or offset >= row["size"] or raw[start:start + 4] != b"NBL1":
            raise ValueError(f"Unexpected block {sample}/{label}")
        raw[start + offset] ^= 1
        changed = {**files, "startup.pack": bytes(raw)}
        # The pixel has no descriptor. Keep its original block digest while
        # refreshing the outer hashes so the block checksum is the only fault.
        if label == "pixel":
            name = f"Digest-Startup-{start}-{label}"
        else:
            row["sha256"] = _digest(raw[start:start + row["size"]])
            name = f"Block-Startup-{start + offset}-{label}"
        _seal(changed, catalog)
        yield name, changed
    if sample == "halo":
        # A finite scalar outside the application range, consistent in both
        # representations, must reach the project's support callback.
        catalog = json.loads(files["catalog.json"])
        row = catalog["assets"][_MAIN]
        field = row["nodes"][0]["components"][1]["fields"][1]
        field["bits"] = 0x3FC00000
        raw = bytearray(files["startup.pack"])
        start = row["offset"]
        struct.pack_into("<I", raw, start + 168, field["bits"])
        row["sha256"] = _digest(raw[start:start + row["size"]])
        changed = {**files, "startup.pack": bytes(raw)}
        _seal(changed, catalog)
        yield "Type-Catalog-x-project-range", changed


def _cases(files, sample):
    if sample == "v05":
        yield from _physical_cases(files)
    for fault, label, mutate in _catalog_cases(sample):
        changed = files.copy()
        catalog = json.loads(files["catalog.json"])
        mutate(catalog)
        _seal(changed, catalog)
        yield f"{fault}-Catalog-x-{label}", changed
    yield from _block_cases(files, sample)


def _write(root, key, files):
    directory = root / "out" / key
    directory.mkdir(parents=True)
    for name, raw in files.items():
        (directory / name).write_bytes(raw)


def _generate(data, root):
    rows = json.loads((data / "argv.json").read_bytes())
    result = {}
    for profile in ("d", "s"):
        for target in ("windows", "web"):
            prefix = f"invalid/{profile}/{target}/"
            for sample in ("v05", "rich", "halo"):
                files, args = _load(data, rows, f"{profile}/{target}/{sample}")
                good = prefix + "good-" + sample
                _write(root, good, files)

                def add(label, changed, pins):
                    key = prefix + label
                    if key in result or (files == changed and args == pins):
                        raise ValueError(f"Duplicate or unchanged case {key}")
                    _write(root, key, changed)
                    result[key] = [key, *pins[1:], good, *args[1:]]

                if sample == "v05":
                    for label, unchanged, pins in _pin_cases(files, args):
                        add(label, unchanged, pins)
                for label, changed in _cases(files, sample):
                    pins = args.copy()
                    if "delivery.json" in changed:
                        pins[5] = _digest(changed["delivery.json"])
                    add(label, changed, pins)
    (root / "argv.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return len(result)


def _publish(data, out):
    data = data.resolve(strict=True)
    out = out.resolve()
    if out.exists() or out.is_relative_to(data):
        raise ValueError("Use a new output directory outside the original input tree")
    out.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=out.parent) as temp:
        stage = Path(temp) / "invalid"
        count = _generate(data, stage)
        stage.rename(out)
    return count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    try:
        count = _publish(args.data, args.out)
    except (OSError, ValueError, KeyError, TypeError, IndexError, struct.error) as error:
        parser.error(str(error))
    print(f"invalid directories={count}")


if __name__ == "__main__":
    main()

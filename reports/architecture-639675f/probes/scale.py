"""Reproduce REF-ARCH-639-SCALE offline with Python 3.11+ and a NovaEngine checkout."""
import argparse
from contextlib import ExitStack
from datetime import datetime, timezone
from decimal import Decimal
from hashlib import sha256
import json
import os
from pathlib import Path
import platform
from statistics import median
import subprocess
import sys
from time import perf_counter_ns
import traceback
from unittest.mock import patch

sys.dont_write_bytecode = True
SCENE = "c300000000000022"
UI = "c300000000000021"
TARGET = (SCENE, ("17", "4"), "9", "12", "opacity")
BASE_COUNT = 6  # Scene, UI, two Prefabs, VFX and a texture sidecar


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def encode(value):
    return json.dumps(value, separators=(",", ":")).encode("ascii")


def digest(raw):
    return sha256(raw).hexdigest()


def save(path, value):
    with path.open("xb") as stream:
        stream.write((json.dumps(value, indent=2, ensure_ascii=False) + "\n").encode("utf-8"))


def fixture(f, count):
    # Reuse the source reader tests and the public Halo declaration without a C# build.
    ui = f.cards()
    del ui["children"][1]["overrides"]
    override = dict(placements=["4"], node="9", component="12", field="opacity", value=0.5)
    scene = dict(schemaVersion=1, type="Scene", guid=SCENE, key="shop/scene", children=[
        dict(localId="16", prefab=dict(key="ui/card")),
        dict(localId="17", prefab=dict(key="ui/card"), overrides=[override])])
    card = dict(schemaVersion=1, type="Prefab", guid="c300000000000024", key="ui/card",
                children=[dict(localId="4", prefab=dict(key="ui/sword"))])
    texture = dict(guid="c300000000000012", key="gear/blade", type="Texture")
    texture["import"] = dict(slices=[dict(localId="7", name="tip", rect=[0, 0, 1, 1])])
    items = [(scene, ["16", "17"]), (ui, ["16", "17"]), (card, ["4"]),
             (f.prefab([f.halo()]), ["9", "12"]), (f.stars(), ["9007199254740992", "9007199254740993"])]
    for i in range(count):
        items.append((dict(schemaVersion=1, type="Prefab", guid=f"{2**60+i:016x}",
                           key=f"extra/f{i}", children=[]), []))
    sources = {"assets/" + obj["key"] + ".json": encode(obj) for obj, _ in items}
    events = [dict(allocate=obj["guid"], key="game:" + obj["key"], locals=ids)
              for obj, ids in items + [(texture, ["7"])]]
    return sources, {"art/blade.png.meta": encode(texture)}, encode(dict(events=events))


def describe(data):
    sources, meta, history = data
    files = sources | meta | {"assets.ids.json": history}
    return dict(total_assets=len(sources)+len(meta), definition_bytes=sum(map(len, sources.values())),
                history_bytes=len(history), sidecar_bytes=sum(map(len, meta.values())),
                input_sha256=digest(encode([(path, digest(raw)) for path, raw in sorted(files.items())])))


def counted(operation):
    # Count calls at distinct layers. read_asset wraps the definition parser.
    from nova_baker import structured_graph, structured_asset, source_json, asset_identity
    counts = {}

    def observe(fn, record):
        def call(raw, *args, **kwargs):
            record["calls"] += 1
            record["bytes"] += len(raw)
            return fn(raw, *args, **kwargs)
        return call

    with ExitStack() as stack:
        for module, name in ((structured_graph, "read_asset"), (structured_asset, "parse"),
                             (source_json, "parse"), (asset_identity, "parse")):
            dest = counts[module.__name__.split(".")[-1]+"."+name] = dict(calls=0, bytes=0)
            stack.enter_context(patch.object(module, name, observe(getattr(module, name), dest)))
        return operation(), counts


def check(old, new, sources):
    require(old.assets.keys() == new.assets.keys(), "asset membership changed")
    require(old.dependencies == new.dependencies and old.targets == new.targets, "references changed")
    require(old.resolve(*TARGET).value == Decimal("0.5"), "original changed")
    require(new.resolve(*TARGET).value == Decimal("0.7"), "wrong target value")
    for root, placement in ((SCENE, "16"), (UI, "16"), (UI, "17")):
        args = (root, (placement, "4"), *TARGET[2:])
        require(old.resolve(*args).value == new.resolve(*args).value == 1, "sibling changed")
    reused = 0
    for guid, asset in old.assets.items():
        raw = sources[old.identities.paths[guid]]
        require(asset.document.raw == raw, "original bytes changed")
        other = new.assets[guid].document.raw
        if guid == SCENE:
            require(raw.count(b"0.5") == 1 and other == raw.replace(b"0.5", b"0.7"), "wrong span")
        else:
            require(raw == other, "unrelated source changed")
            reused += len(raw) if other is asset.document.raw else 0
    return dict(definitions_changed=1, bytes_changed=1,
                definition_bytes_preserved=sum(map(len, sources.values()))-1,
                unchanged_raw_bytes_reused_by_identity=reused)


def measure(sg, data, catalog, repeats):
    old = sg.build_graph(*data, catalog)
    try:
        old.edit_override(*TARGET, b"1.1")
    except sg.GraphError as exc:
        require(exc.code == "field_out_of_range", str(exc))
        rejection = str(exc)
    else:
        raise AssertionError("invalid override accepted")
    require(old.resolve(*TARGET).value == Decimal("0.5"), "failed edit changed old view")

    def edit():
        return old.edit_override(*TARGET, b"0.7")

    candidate, counters = counted(edit)
    control = check(old, candidate, data[0])
    del candidate
    samples = []
    for _ in range(repeats):
        start = perf_counter_ns()
        candidate = edit()
        samples.append(perf_counter_ns()-start)
        require(check(old, candidate, data[0]) == control, "edit result changed between samples")
        del candidate
    return dict(rejection=rejection, counted_retry=counters, **control), dict(
        samples_ns=samples, median_ms=round(median(samples)/1e6, 4))


def boundaries(sg, f, catalog, top):
    def attempt(n):
        data = fixture(f, n)
        def build():
            try:
                result = sg.build_graph(*data, catalog)
            except sg.IdentityError as exc:
                return exc.code
            return str(result.resolve(*TARGET).value)
        status, counters = counted(build)
        return dict(total_assets=n+BASE_COUNT, status=status, counts=counters)

    sequence = [attempt(n) for n in (top, top+1, top)]
    require([s["status"] for s in sequence] == ["0.5", "asset_limit", "0.5"], repr(sequence))
    return sequence


def run(repo, out, sizes, repeats):
    sys.path[:0] = [str(repo / folder) for folder in
                    ("tools/asset_baker", "tools/binding_generator", "tests/refactor/data")]
    import test_structured_asset as f
    from declared_types import build_catalog
    from type_catalog import Catalog
    from nova_baker import structured_graph as sg
    from nova_baker.registry import MAX_ASSETS

    halo = repo / "tests/library/metadata/halo.json"
    declaration = encode(build_catalog(native=[halo]))
    catalog = Catalog.from_bytes(declaration, digest=digest(declaration), version=1)
    top = MAX_ASSETS-BASE_COUNT
    inputs = {n: describe(fixture(f, n)) for n in dict.fromkeys([*sizes, top, top+1])}
    paths = {Path(m.__file__).resolve() for m in tuple(sys.modules.values()) if getattr(m, "__file__", None)}
    files = sorted(p.relative_to(repo).as_posix() for p in paths | {halo}
                   if p.is_relative_to(repo) and p != Path(__file__).resolve())

    def hashes():
        return {k: digest((repo/k).read_bytes()) for k in files}

    def git(*args):
        return subprocess.check_output(["git", "-C", str(repo), *args], encoding="utf-8").strip()

    before = hashes()
    save(out / "preflight.json", dict(
        task="REF-ARCH-639-SCALE", utc=datetime.now(timezone.utc).isoformat(),
        machine=dict(os=platform.platform(), arch=platform.machine(), cpu=os.environ.get("PROCESSOR_IDENTIFIER"),
                     logical_cpus=os.cpu_count(), python=sys.version, executable=sys.executable),
        command=[sys.executable, *sys.orig_argv[1:]], cwd=str(Path.cwd()), repo=str(repo),
        revision=git("rev-parse", "HEAD"), source_status=git("status", "--short", "--", *files),
        script_sha256=digest(Path(__file__).read_bytes()), source_sha256=before,
        catalog_sha256=digest(declaration), inputs=inputs, target=TARGET, unrelated_prefabs=sizes,
        definition="Five structured JSON documents and one texture sidecar plus N empty independent Prefabs",
        checks=["Reject 1.1 and preserve the old graph, then set 0.5 to 0.7 in the Scene",
                "Exactly one byte changes, references and the three other placements stay fixed",
                f"{MAX_ASSETS} assets resolve, {MAX_ASSETS+1} returns asset_limit, then valid inputs recover"],
        counts="Instrument one retry in memory. read_asset contains structured_asset.parse. Count them separately.",
        timing=f"{repeats} uninstrumented edits per size from the original graph. Median for context only. "
               "No disk IO, gameplay, publishing or C# latency is measured."))

    measures, timing = {}, {}
    for n in sizes:
        data = fixture(f, n)
        require(describe(data) == inputs[n], "fixture drift")
        measures[n], timing[n] = measure(sg, data, catalog, repeats)
        save(out / f"case-{n}.json", dict(measure=measures[n], timing=timing[n]))
        print(n, measures[n]["counted_retry"]["structured_graph.read_asset"], timing[n]["median_ms"], flush=True)
    results = dict(cases=measures, boundaries=boundaries(sg, f, catalog, top))
    require(before == hashes(), "source changed during run")
    save(out / "results.json", dict(deterministic=results, timing=timing,
                                     deterministic_sha256=digest(encode(results))))
    print("deterministic_sha256", digest(encode(results)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=Path.cwd())
    parser.add_argument("--out", type=Path, required=True, help="Fresh directory outside the checkout")
    parser.add_argument("--sizes", type=int, nargs="+", default=[0, 100, 1000, 4000])
    parser.add_argument("--repeats", type=int, default=5)
    args = parser.parse_args()
    repo, out = args.repo.resolve(), args.out.resolve()
    if out.is_relative_to(repo) or out.exists():
        parser.error("select a fresh output outside the checkout")
    if args.repeats < 1 or len(set(args.sizes)) != len(args.sizes) or min(args.sizes) < 0:
        parser.error("use positive repeats and unique non-negative sizes")
    out.mkdir(parents=True)
    try:
        run(repo, out, args.sizes, args.repeats)
    except Exception:
        save(out / "failure.json", {"traceback": traceback.format_exc()})
        raise
    finally:
        with (out / "SHA256SUMS").open("x", encoding="ascii", newline="\n") as stream:
            for path in sorted(out.glob("*.json")):
                stream.write(f"{digest(path.read_bytes())}  {path.name}\n")


if __name__ == "__main__":
    main()

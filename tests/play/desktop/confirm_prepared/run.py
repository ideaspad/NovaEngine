"""CPU-only confirmation experiment with already signed input packages and a separate test selector."""
from __future__ import annotations

import argparse
import importlib.util
import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent), str(HERE)]
try:
    from store_cut import capture
    from store_cut.capture import BOOT, ROOT, UPDATE, application, archive, digest, read, require
    from prepared_proof import CASES, CUTS, review
finally:
    del sys.path[:2]


def reference_inputs(public, pin, builds, reference_pin):
    # Test a newer selector against an earlier sealed batch. Keep the original validator's
    # equality check between all four archived builds, using a separately pinned reference.
    header = builds / "Starfall-pack/work/host/boot"
    read(header / "BusinessStore.cs", reference_pin)
    require(read(header / "BusinessFormat.cs") == read(BOOT / "BusinessFormat.cs"), "different wire format")
    spec = importlib.util.spec_from_file_location("reference_inputs", capture.__file__)
    reference = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(reference)
    reference.BOOT = header
    return reference.pairs(public, pin, builds)


def around(source, anchor, before, after):
    require(source.count(anchor) == 1, "missing or ambiguous hook: " + anchor.decode())
    return source.replace(anchor, before + anchor + after)


def instrument(source, store):
    if store:
        source = around(source, b"using var file = new FileStream(path, FileMode.CreateNew,",
                        b"Probe.Opening(path); ", b"")
        source = around(source, b"File.Move(temp, Journal, overwrite: true);",
                        b'Probe.Move(step, temp, "before"); ', b' Probe.Move(step, temp, "after");')
    marks = (b"prepare", b"prepared") if store else (b"write", b"flushed")
    return around(source, b"file.Flush(flushToDisk: true);",
                  b'Probe.Flush(path, "' + marks[0] + b'"); ', b' Probe.Flush(path, "' + marks[1] + b'");')


def sources():
    result = {"Probe.cs": read(HERE / "Probe.cs"), "Probe.csproj": read(capture.HERE / "Probe.csproj")}
    for name in capture.SOURCES:
        raw = read(BOOT / name)
        result[name + ".original"] = raw
        result[name] = instrument(raw, name == "BusinessStore.cs")
    return result


def build(out, net):
    work = out / "work"
    work.mkdir()
    for name, raw in sources().items():
        (work / name).write_bytes(raw)
    compiler = application.Compiler(work, net)
    target = compiler.compile("prepared", work / "Probe.csproj")
    return [net, target / "StoreCut.dll"], compiler.env


def run_case(pair, folder, case, command, env):
    app, candidate, trust, pins = pair
    folder.mkdir(parents=True)
    store = folder / "save/business" / pins["baseline"]
    rows = [capture.execute([*command, case, app, trust, candidate], env, folder, store, case)]
    for phase in ("first", "second"):
        rows.append(capture.execute([*command, "read", app, trust], env, folder, store, phase))
    application.save(folder / "processes.json", rows)
    review(folder, case, pins)


def evidence(out, pairs, args):
    work = out / "work"
    source = {}
    for name, raw in sources().items():
        require(read(work / name) == raw, "different source " + name)
        source[name] = archive.sha(raw)
    records = {}
    for label, (_, _, _, pins) in pairs.items():
        cases = {case: review(out / label / case, case, pins) for case in CASES}
        require(len({row["draft"] for row in cases.values()}) == len(cases), "repeated private path")
        records[label] = dict(inputs=pins, cases=cases)
    return dict(schema="nova.desktop.confirm-prepared.v1", cpuOnly=True, publicPin=args.pin,
                referenceStorePin=args.reference_store_pin, sources=source,
                probe=digest(work / "compiled/prepared/StoreCut.dll"), shared=digest(Path(capture.__file__)),
                driver={f: digest(HERE / f) for f in ("run.py", "prepared_proof.py")}, records=records)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("public", "build-root"):
        parser.add_argument("--" + name, type=Path, required=True, action=application.Once)
    for name in ("pin", "reference-store-pin"):
        parser.add_argument("--" + name, required=True, action=application.Once)
    parser.add_argument("--dotnet", type=Path, action=application.Once)
    parser.add_argument("--result-pin", action=application.Once)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--out", type=Path, action=application.Once)
    mode.add_argument("--check", type=Path, action=application.Once)
    args = parser.parse_args(argv)
    if bool(args.dotnet) != bool(args.out) or bool(args.result_pin) != bool(args.check):
        parser.error("use --out with --dotnet or --check with --result-pin")
    api = UPDATE["build_game"]
    public, builds = api.plain_path(args.public), api.plain_path(args.build_root)
    inputs = (public, args.pin, builds, args.reference_store_pin)
    pairs = reference_inputs(*inputs)
    if args.check:
        out = api.plain_path(args.check)
        original = read(out / "result.json", args.result_pin)
    else:
        net = api.plain_path(args.dotnet)
        protected = [ROOT, builds, public.parent, net.parent]
        for app, candidate, _, _ in pairs.values():
            protected.extend((app, candidate))
        out = application.fresh(api, args.out, *protected)
        out.mkdir(parents=True)
        command, env = build(out, net)
        for label, pair in pairs.items():
            for case in CASES:
                run_case(pair, out / label / case, case, command, env)
        require(pairs == reference_inputs(*inputs), "reference inputs changed")
    data = archive.canonical(evidence(out, pairs, args)) + b"\n"
    if args.check:
        require(data == original, "changed evidence")
    else:
        with (out / "result.json").open("xb") as f:
            f.write(data)
    count = len(pairs) * len(CASES)
    return dict(cpuOnly=True, cases=count, coldReads=count * 2, hardStops=len(pairs) * len(CUTS),
                pin=archive.sha(data))


if __name__ == "__main__":
    print(json.dumps(main(sys.argv[1:])))

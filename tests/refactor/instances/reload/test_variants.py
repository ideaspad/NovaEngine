"""Check authored sources independently, then optionally run the installed RFSCENE-03 consumer."""
import argparse
from contextlib import ExitStack
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path[:0] = [str(HERE), str(ROOT / "tools/asset_baker"), str(ROOT / "tools/binding_generator")]
try:
    import variants
    from nova_baker.structured_graph import build_graph, GraphError
    from type_catalog import Catalog
finally:
    del sys.path[:3]


PAIR, ROOM, GATE = "c400000000000003", "c400000000000004", "c400000000000005"
LEFT, RIGHT = "9007199254740992", "9007199254740993"
DOOR = "18446744073709551615"
GATE_FILE = "assets/gate.json"


def check(ok, reason):
    if not ok:
        raise AssertionError(reason)


def snapshot(root):
    return {file.relative_to(root).as_posix(): file.read_bytes() for file in sorted(root.rglob("*")) if file.is_file()}


def hashes(files):
    return {name: sha256(data).hexdigest() for name, data in files.items()}


def speed(graph, side):
    return graph.resolve(PAIR, [side, "4"], "9", DOOR, "speed")


def layers(graph, side, variant, updated):
    effective = speed(graph, side)
    check((effective.type_guid, effective.stable_id, effective.chain) ==
          ("d400000000000001", "2", (PAIR, ROOM, GATE)), "lost the original Door field or owner chain")
    reverse = variant == "reordered"
    component = ("children", int(reverse), "components", 0)
    base = ("field", 3, GATE_FILE, component + ("fields", "speed")) if updated else ("default", 1, GATE_FILE, component)
    expected = [base]
    if variant == "shadow":
        expected.append(("placement", 2.5, "assets/room.json", ("children", 0, "overrides", 0, "value")))
    if side == RIGHT:
        expected.append(("placement", 2, "assets/pair.json", ("children", int(not reverse), "overrides", 0, "value")))
    actual = [(v.layer, v.runtime, v.location.file, v.location.path) for v in effective.layers]
    check(actual == expected and effective.runtime == expected[-1][1], f"{variant} {side}: {actual}")
    for v in effective.layers:
        src = v.location
        raw = graph.assets[src.guid].document.raw[slice(*src.span)]
        if v.layer == "default":
            check("speed" not in json.loads(raw)["fields"], "serialized declaration default")
        else:
            check(json.loads(raw) == v.runtime, "wrong effective source byte span")
    return actual


def verify(root, types, variant):
    files = snapshot(root / "project")
    changes = snapshot(root / "changes")
    check(set(changes) == {"old.json", "new.json", "invalid.json"}, "unexpected replacement file")
    declaration = json.loads(files["nova.project.json"])["declarations"]
    check(files[declaration["path"]] == types, "changed installed declaration")
    catalog = Catalog.from_bytes(types, digest=declaration["sha256"], version=declaration["version"])
    spec = catalog.field("Door", "speed")
    check(spec["type"] == "float32" and spec["stableId"] == "2" and spec["defaultText"] == "1" and
          {"create", "prefab", "read"} <= set(spec["permissions"]), "unexpected Door.speed declaration")
    old = files[GATE_FILE]
    new = changes["new.json"]
    invalid = changes["invalid.json"]
    check(changes["old.json"] == old and new.count(b'"speed": 3') == 1 and
          new.replace(b',\n            "speed": 3', b'') == old and
          new.replace(b'"speed": 3', b'"speed": 0') == invalid, "edit changed unrelated bytes")
    sources = {path: raw for path, raw in files.items() if path.startswith("assets/")}

    def graph(gate):
        return build_graph(sources | {GATE_FILE: gate}, {}, files["assets.ids.json"], catalog)

    original = graph(old)
    summary = {"files": hashes(snapshot(root))}
    try:
        graph(invalid)
    except GraphError as error:
        path = ("children", int(variant == "reordered"), "components", 0, "fields", "speed")
        check((error.file, error.path, error.code) == (GATE_FILE, path, "field_out_of_range") and
              error.offset == invalid.index(b'"speed": 0') + len(b'"speed": '), error)
        summary["rejected"] = dict(file=error.file, path=error.path, code=error.code, offset=error.offset)
    else:
        raise AssertionError("accepted invalid speed, even when a placement overrides it")

    edited = graph(new)
    for label, active, updated in (("new", edited, True), ("live", original, False)):
        summary[label] = {side: layers(active, side, variant, updated) for side in (LEFT, RIGHT)}
        # Removing just the outer override should reveal the intermediate or base source.
        cleared = active.edit_override(PAIR, [RIGHT, "4"], "9", DOOR, "speed", None)
        check(speed(cleared, RIGHT).layers == speed(active, LEFT).layers and speed(active, RIGHT).runtime == 2,
              "clearing an override altered another source or snapshot")
    return summary


def protect(stack, file):
    if os.name != "nt":
        stack.callback(file.chmod, file.stat().st_mode)
        file.chmod(0o444)
        return
    # File.Copy transfers Windows file attributes to the destination. Deny writes by
    # sharing only reads, leaving the three replacement documents' attributes intact.
    import ctypes
    from ctypes import wintypes as win

    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateFileW.argtypes = (win.LPCWSTR, win.DWORD, win.DWORD, win.LPVOID, win.DWORD, win.DWORD, win.HANDLE)
    kernel.CreateFileW.restype = win.HANDLE
    kernel.CloseHandle.argtypes = (win.HANDLE,)
    kernel.CloseHandle.restype = win.BOOL
    generic_read, share_read, open_existing = 0x80000000, 1, 3
    handle = kernel.CreateFileW(str(file), generic_read, share_read, None, open_existing, 0, None)
    if handle == win.HANDLE(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())
    stack.callback(kernel.CloseHandle, handle)


def exercise(root, variant, dotnet, reload):
    before = snapshot(root)
    writable = "project/" + GATE_FILE
    guarded = [root / path for path in before if path != writable]
    temp = root.parent / (variant + "-temp")
    temp.mkdir()
    env = dict(os.environ, TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp), DOTNET_CLI_HOME=str(temp),
               DOTNET_ROOT=str(dotnet.parent), DOTNET_ROOT_X64=str(dotnet.parent),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1")
    command = [str(dotnet), str(reload), str(root), variant]
    with ExitStack() as stack:
        # In the newly created test copy only Gate is allowed to change, even temporarily.
        for file in guarded:
            protect(stack, file)
        result = subprocess.run(command, cwd=temp, capture_output=True, env=env, timeout=90)
    (temp / "stdout.log").write_bytes(result.stdout)
    (temp / "stderr.log").write_bytes(result.stderr)
    check(before == snapshot(root), "runtime or rejected candidate modified the fixture")
    output = result.stdout.decode("utf-8").splitlines()
    check(result.returncode == 0 and not result.stderr, f"{variant} exit {result.returncode}, see {temp}")
    live, preview = ("2.5", "2.5") if variant == "shadow" else ("1", "3")
    expected = f"Refresh variant={variant} live={live} preview={preview} local=2 argument=4 source=argument"
    rejected = (f"Rejected variant={variant} invalid=field_out_of_range changed=source_changed "
                "stale=stale_request async=ok recovered=ok")
    check(output == [expected, rejected], f"wrong gameplay or missing failure checks: {output}")
    return dict(command=command, exit=result.returncode, output=output, protected=len(guarded))


def run(out, types, dotnet=None, reload=None):
    if (dotnet is None) != (reload is None):
        raise ValueError("pass --dotnet and --reload together for the installed consumer")
    out, types = out.resolve(), types.resolve(strict=True)
    inputs = [types, HERE / "variants.py", HERE / "test_variants.py", HERE.parent / "fixture.py"]
    if dotnet:
        dotnet, reload = dotnet.resolve(strict=True), reload.resolve(strict=True)
        inputs.extend([dotnet, reload])
        inputs.extend(reload.with_name(name + ".dll") for name in
                      ("Game.Types", "Nova.Assets", "Nova.Language", "Nova.Scene", "Nova.SceneAssets"))
    if out.is_relative_to(ROOT) or (dotnet and (out.is_relative_to(dotnet.parent) or
                                              out.is_relative_to(reload.parent))):
        raise ValueError("use a fresh output directory outside the checkout and input folders")
    out.mkdir(parents=True)
    report = {"inputs": hashes({str(p): p.read_bytes() for p in inputs})}
    raw = types.read_bytes()
    for name in variants.VARIANTS:
        root = out / name
        variants.make_project(root, types, variant=name)
        report[name] = verify(root, raw, name)
        if dotnet:
            report[name]["game"] = exercise(root, name, dotnet, reload)
    original = report["normal"]["files"]
    check(len(original) == 11, "unexpected project or change files")
    for name, expected in (("shadow", {"project/assets/room.json"}),
                           ("reordered", {"project/assets/gate.json", "project/assets/pair.json",
                                          "changes/old.json", "changes/new.json", "changes/invalid.json"})):
        files = report[name]["files"]
        check(set(original) == set(files) and {k for k in files if original[k] != files[k]} == expected,
              "variant changed an unrelated source or the identity ledger")
    check(report["inputs"] == hashes({str(p): p.read_bytes() for p in inputs}), "changed test or SDK input")
    summary = out / "summary.json"
    summary.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print("RFSCENE-03 variants passed", "with game" if dotnet else "graph only",
          summary, sha256(summary.read_bytes()).hexdigest())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("out", "types", "dotnet", "reload"):
        parser.add_argument("--" + name, type=Path, required=name in ("out", "types"))
    run(**vars(parser.parse_args()))

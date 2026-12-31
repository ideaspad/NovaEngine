"""RFLOAD-01/02-STORE. One offline build, then mutate only an isolated card project."""
import argparse
import base64
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SOURCES = ROOT / "engine/asset/preview"
saved = sys.path.copy()
sys.path[:0] = [str(HERE.parent), str(HERE.parents[1] / "data"), str(ROOT / "tests/library/platform/mobile_web")]
try:
    import card_fixture as cards
    from prepare import _environment, digest
    from test_screenshots import _chunk, _encode_adam7_rgba8
    from check_screenshots import encode_png_rgba
finally:
    sys.path[:] = saved


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def images(call):
    width, height = 19, 11
    pixels = bytes((n * 13 + n // 23) % 256 for n in range(4 * width * height))
    for data in [_encode_adam7_rgba8(width, height, pixels),
                 *(encode_png_rgba(width, height, pixels, filter_type=i) for i in range(5))]:
        image = call("texture", png=base64.b64encode(data).decode())
        require((image["width"], image["height"], base64.b64decode(image["rgba"])) == (width, height, pixels),
                "RGBA readback mismatch")

    def png(depth, kind, compressed, extra=b""):
        header = struct.pack(">IIBBBBB", 2, 1, depth, kind, 0, 0, 0)
        data = (b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", header) + extra + _chunk(b"IDAT", compressed)
                + _chunk(b"IEND", b""))
        return base64.b64encode(data).decode()

    rows = zlib.compress(b"\0\x40")
    palette = _chunk(b"PLTE", b"\0\xff\0\xff\0\0") + _chunk(b"tRNS", b"\x80")
    for data, expected in [
        (png(1, 3, rows, palette), "00ff0080ff0000ff"),
        (png(1, 0, rows, _chunk(b"tRNS", b"\0\0")), "00000000ffffffff"),
        (png(16, 4, zlib.compress(b"\0\xff\xff\x80\0\0\0\xff\xff")), "ffffff80000000ff"),
        (png(8, 2, zlib.compress(b"\0\x01\x02\x03\x04\x05\x06")), "010203ff040506ff"),
    ]:
        require(base64.b64decode(call("texture", png=data)["rgba"]).hex() == expected, "PNG sample mismatch")
    for invalid, code in [(rows[:-4], "invalid_deflate"), (rows[:-1], "invalid_deflate"),
                          (rows + b"!", "invalid_png_size"), (rows + rows, "invalid_png_size"),
                          (zlib.compress(b"\0\x40\0"), "invalid_png_size"), (zlib.compress(b"\x05\0"), "png_filter")]:
        call("texture", code, png=png(1, 0, invalid))


def exercise(root, call):
    originals = {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}
    material = {name: json.loads(raw) for name, raw in originals.items() if not name.endswith(".png")}

    @contextmanager
    def change(name, data):
        path = root / name
        try:
            path.write_bytes(data if isinstance(data, bytes) else json.dumps(data).encode())
            yield
        finally:
            path.write_bytes(originals[name])

    def resolve(target, code=None, file=cards.SWORD_PATH, kind="Texture"):
        return call("resolve", code, target=target, kind=kind, file=file)

    snapshot = call("capture")
    require(set(snapshot["reads"]) == set(originals) and len(snapshot["reads"]) == 11, "unexpected input")
    require(call("verify")["reads"] == snapshot["reads"] * 2, "verify did not reread all files")
    require(len(snapshot["paths"]) == 7 and snapshot["paths"][cards.IMAGE_GUID] == cards.META_PATH, "wrong identity")
    key = "game:gear/blade"
    blade = {"key": "gear/blade", "localId": "7"}
    require(resolve(blade)["guid"] == cards.IMAGE_GUID == call("key", key=key)["guid"], "wrong alias")
    require(resolve({"guid": cards.CARD_GUID}, kind="Prefab")["guid"] == cards.CARD_GUID, "wrong GUID")
    for ref, code in [({}, "invalid_reference"), (dict(blade, guid=cards.IMAGE_GUID), "invalid_reference"),
                      ({"key": "MISSING"}, "invalid_key"), ({"key": "removed"}, "missing_target"),
                      ({"guid": "0" * 16}, "invalid_guid"), ({"guid": cards.UI_GUID}, "wrong_type"),
                      (dict(blade, localId="8"), "missing_slice")]:
        fault = resolve(ref, code)
        require(fault["file"] == cards.SWORD_PATH and fault["path"].startswith("/ref"), "lost reference site")
    for bad in ["0", "07", "-1", "７", "18446744073709551616", 7, None]:
        resolve(dict(blade, localId=bad), "invalid_local_id")

    ui = root / cards.UI_PATH
    stat = ui.stat()
    with change(cards.UI_PATH, originals[cards.UI_PATH].replace(b'"width": 80', b'"width": 90')):
        os.utime(ui, ns=(stat.st_atime_ns, stat.st_mtime_ns))
        require(call("verify", "source_changed")["file"] == cards.UI_PATH, "mtime used as identity")
    call("verify")
    (root / "unrelated.json").write_bytes(b"!")
    require(call("capture") == snapshot, "read outside roots or leaked previous reads")
    moved = root / "assets/嵌套 目录/武器.json"
    moved.parent.mkdir()
    source = root / cards.SWORD_PATH
    source.rename(moved)
    call("verify", "source_changed")
    require(call("capture")["paths"][cards.SWORD_GUID] == "assets/嵌套 目录/武器.json", "path became identity")
    moved.rename(source)
    require(call("capture") == snapshot, "move retry failed")

    manifest = material[cards.PROJECT_PATH]
    for name in ["..", "assets/../art", "a\\b", "art/", "C:/", "/tmp", "a\0b", "x/COM¹", "a:/b", "x*"]:
        with change(cards.PROJECT_PATH, dict(manifest, assetRoots=[name])):
            require(call("capture", "invalid_path")["reads"] == [cards.PROJECT_PATH], "read beyond root")
    for paths in [["assets", "ASSETS"], ["assets", "assets/嵌套 目录"]]:
        with change(cards.PROJECT_PATH, dict(manifest, assetRoots=paths)):
            call("capture", "duplicate_path")
    with change(cards.PROJECT_PATH, dict(manifest, declarations={"path": "../types.json"})):
        call("capture", "invalid_path")
    with change(cards.PROJECT_PATH, b'{"assetRoots":[],"\\u0061ssetRoots":[]}'):
        call("capture", "invalid_json")
    if os.name == "nt":
        import _winapi
        orphan = root.parent / "outside"
        orphan.mkdir()
        (orphan / "extra.json").write_bytes(b"!")
        _winapi.CreateJunction(str(orphan), str(root / "assets/alias"))
    else:
        (root / "assets/alias").symlink_to(root.parent, target_is_directory=True)
    try:
        require(call("capture", "invalid_path")["reads"] == [cards.PROJECT_PATH], "followed directory link")
    finally:
        link = root / "assets/alias"
        link.rmdir() if os.name == "nt" else link.unlink()
    image = root / cards.IMAGE_PATH
    image.rename(root / "held.png")
    call("capture", "unpaired_source")
    (root / "held.png").rename(image)
    with change(cards.IMAGE_PATH, originals[cards.IMAGE_PATH][:-1]):
        call("capture", "invalid_png_chunk")
    with change(cards.IMAGE_PATH, b"not a PNG"):
        call("capture", "expected_png")
    meta = material[cards.META_PATH]
    row = meta["import"]["slices"][0]

    def slices(*items):
        return change(cards.META_PATH, {**meta, "import": {"slices": list(items)}})

    with slices(dict(row, rect=[1, 0, 2, 1])):
        require(call("capture", "invalid_import")["path"] == "/import/slices/0/rect", "lost crop site")
    with slices(row, row):
        call("capture", "duplicate_local")
    with change(cards.SCENE_PATH, dict(material[cards.SCENE_PATH], guid=cards.CARD_GUID)):
        call("capture", "duplicate_guid")
    with change(cards.SCENE_PATH, dict(material[cards.SCENE_PATH], key="UI/CARD")):
        call("capture", "duplicate_key")

    events = material[cards.HISTORY_PATH]["events"]
    guid = cards.IMAGE_GUID

    def append(*more):
        return change(cards.HISTORY_PATH, {"events": events + list(more)})

    for index in (3, 5):
        with change(cards.HISTORY_PATH, {"events": [dict(e, locals=e["locals"][:-1]) if i == index else e
                                                   for i, e in enumerate(events)]}):
            call("capture", "identity_mismatch")
    for entry, code in [({"allocate": guid}, "reused_guid"), ({"retire": guid}, "retired_asset"),
                        ({"addLocal": guid, "localId": "7"}, "reused_local"), ({}, "invalid_event"),
                        ({"retireLocal": guid, "localId": "8"}, "inactive_local"),
                        ({"allocate": "a000000000000001", "key": key}, "reused_key"),
                        ({"allocate": "a000000000000001"}, "missing_asset")]:
        with append(entry):
            call("capture", code)
    rename = dict(rename=guid, old=key, new="extra:gear/blade", redirect=True)
    with change(cards.META_PATH, dict(meta, key=rename["new"])):
        with append(rename):
            call("capture")
            require(resolve(blade)["guid"] == resolve({"key": rename["new"]})["guid"] == guid, "lost redirect")
        with append(dict(rename, redirect=False)):
            call("capture")
            resolve(blade, "missing_target")
            require(resolve(blade, file=cards.META_PATH)["guid"] == guid, "wrong package for relative key")
    retired = dict(retireLocal=guid, localId="7")
    ids = ["9007199254740992", "9007199254740993", "18446744073709551615"]
    with append(retired, *(dict(addLocal=guid, localId=v) for v in ids)), slices(*(dict(row, localId=v) for v in ids)):
        call("capture")
        resolve(blade, "retired_slice")
        for value in ids:
            require(resolve(dict(blade, localId=value))["guid"] == guid, "imprecise slice")
    with append(retired, dict(addLocal=guid, localId="7")):
        call("capture", "reused_local")
    with append(rename, dict(retire=guid)):
        hidden = root / "retired"
        (root / "art").rename(hidden)
        (root / "art").mkdir()
        try:
            call("capture")
            for target in ({"key": key}, {"key": rename["new"]}, {"guid": guid}):
                resolve(target, "retired_asset")
        finally:
            (root / "art").rmdir()
            hidden.rename(root / "art")
    require(call("capture") == snapshot, "failed to recover baseline")
    call("verify")
    require(all((root / path).read_bytes() == data for path, data in originals.items()), "unexpected source writes")
    images(call)
    reloads(root, call, originals, change)


def reloads(root, call, originals, change):
    pins = [cards.PROJECT_PATH, cards.HISTORY_PATH, cards.TYPES_PATH]
    # Pass the declared UI dependency closure without the PNG. The store
    # supplies the matching image and deduplicates repeated inputs.
    ui = cards.UI_PATH
    scope = [ui, cards.CARD_PATH, cards.SWORD_PATH, cards.FX_PATH, cards.META_PATH, ui]
    expected = pins + sorted(set(scope) | {cards.IMAGE_PATH})
    require(len(expected) == 9 and cards.SCENE_PATH not in expected and cards.DATA_PATH not in expected,
            "unexpected read closure")

    def prepare(name, code=None, paths=scope):
        return call("prepare", code, id=name, paths=paths)

    def width(number):
        return originals[ui].replace(b'"width": 80', f'"width": {number}'.encode())

    call("foreign", "foreign_snapshot", paths=scope)
    for paths in [["../escape.json"], ["unrelated.json"], ["assets/Panel.json"], ["assets/new.json"]]:
        require(prepare("unknown", "invalid_path", paths)["reads"] == [], "unknown path opened")
    prepare("none", "empty_scope", pins)
    for name in pins:
        with change(name, originals[name] + b" "):
            result = prepare("other baseline", "baseline_changed")
            require(result["file"] == name and result["reads"] == pins[:pins.index(name) + 1], "late pin check")
    # Keep identical bytes behind the replaced directory. A digest alone
    # cannot show that a path has escaped the declared source root.
    prepare("before link")
    art = root / "art"
    outside = root.parent / "moved art"
    art.rename(outside)
    try:
        if os.name == "nt":
            import _winapi
            _winapi.CreateJunction(str(outside), str(art))
        else:
            art.symlink_to(outside, target_is_directory=True)
        try:
            result = call("commit", "invalid_path", id="before link")
            require(result["reads"] == expected + pins, "read through a link during verification")
            require(prepare("linked", "invalid_path")["reads"] == pins, "read through a link during capture")
        finally:
            art.rmdir() if os.name == "nt" else art.unlink()
    finally:
        outside.rename(art)
    for name, bad, code in [
        (ui, b'{"children":[', "invalid_json"),
        (cards.SWORD_PATH, originals[cards.SWORD_PATH].replace(b'"localId": "7"', b'"localId": "8"'), "missing_slice"),
        (cards.IMAGE_PATH, b"!", "expected_png"),
        (cards.META_PATH, originals[cards.META_PATH].replace(b'"rect": [', b'"rect": [3,'), "invalid_import"),
    ]:
        prepare("old")
        with change(name, bad):
            failed = prepare("broken", code)
            require(failed["file"] == name and failed["reads"] == expected, "wrong source of bad candidate")
            require(call("active")["active"] == 80, "broken source replaced the view")
        call("commit", "stale_request", id="old")

    # An invalid, unrelated data edit and missing scene must not be opened.
    scene = root / cards.SCENE_PATH
    parked = root / "held-scene"
    scene.rename(parked)
    try:
        with change(cards.DATA_PATH, b"{"), change(ui, width(90)):
            trial = prepare("first")
            require(trial == dict(reads=expected, changed=[ui], staged=90, active=80),
                    "unaffected bytes were not shared")
            prepare("second")
            # Identical content, different requests. Only the later one is eligible.
            call("commit", "stale_request", id="first")
            call("commit", "read_set_mismatch", id="second", paths=[ui])
            require(call("active")["active"] == 80, "narrowed selection committed")
            prepare("racing")
            target = root / ui
            stat = target.stat()
            target.write_bytes(width(91))
            os.utime(target, ns=(stat.st_atime_ns, stat.st_mtime_ns))
            raced = call("commit", "source_changed", id="racing")
            require(raced["file"] == ui and raced["reads"] == expected + expected[:expected.index(ui) + 1],
                    "same-mtime edit missed or verification continued after drift")
            target.write_bytes(width(90))
            call("commit", "unknown_request", id="racing")
            for name in [*pins, cards.SWORD_PATH, cards.META_PATH, cards.IMAGE_PATH]:
                prepare("pin")
                with change(name, originals[name] + b" "):
                    error = call("commit", "source_changed", id="pin")
                    require(error["file"] == name, "dependency drift missed")
            require(call("active")["active"] == 80, "stale candidate published")
            prepare("valid")
            result = call("commit", id="valid", paths=[*reversed(scope), *pins, cards.IMAGE_PATH])
            require(result == dict(reads=expected * 2, active=90), "wrong commit read set")
            call("commit", "unknown_request", id="valid")
    finally:
        parked.rename(scene)

    # A later reload can use a previously verified partial snapshot. Changing
    # only the data root reads just its pins and does not open any image.
    with change(cards.IMAGE_PATH, b"bad"), change(cards.DATA_PATH, originals[cards.DATA_PATH] + b"\n"):
        update = prepare("data", paths=[cards.DATA_PATH])
        require(update == dict(reads=pins + [cards.DATA_PATH], changed=[cards.DATA_PATH], staged=90, active=90),
                "read unrelated texture or lost retained UI")
        require(call("commit", id="data")["reads"] == (pins + [cards.DATA_PATH]) * 2, "implicit verification scope")
    prepare("restore", paths=[*scope, cards.DATA_PATH])
    require(call("commit", id="restore")["active"] == 80, "failed to restore the source view")
    require(all((root / name).read_bytes() == raw for name, raw in originals.items()), "source drift")


def run(out, dotnet, types):
    out, dotnet, types = out.resolve(), dotnet.resolve(strict=True), types.resolve(strict=True)
    require(not any(out.is_relative_to(p) for p in (ROOT, dotnet.parent, types.parent)), "choose an isolated output")
    out.mkdir(parents=True)
    src, temp, project = out / "src", out / "tmp", out / "双卡 工程"
    src.mkdir()
    temp.mkdir()
    env = _environment(dotnet, temp)
    files = [HERE / "Identity.csproj", HERE / "Program.cs", SOURCES / "SourceStore.cs", SOURCES / "SourceIdentity.cs"]
    helpers = [Path(__file__), Path(cards.__file__), HERE.parent / "prepare.py", types,
               *(ROOT / "tests/library/platform/mobile_web" / name for name in
                 ("check_screenshots.py", "test_screenshots.py"))]
    inputs = {p.name: digest(p) for p in [*files, *helpers]}
    for source in files:
        shutil.copyfile(source, src / source.name)
    version = subprocess.check_output([dotnet, "--version"], cwd=src, env=env, text=True).strip()
    require(version.startswith("10."), "requires .NET SDK 10")
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")
    command = [str(dotnet), "build", "Identity.csproj", "-c", "Release", "--disable-build-servers",
               "-p:UseSharedCompilation=false", f"-p:RestoreConfigFile={config}"]
    with (out / "build.log").open("xb") as log:
        subprocess.run(command, env=env, cwd=src, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=120)
    dll = src / "bin/Release/net10.0/Identity.dll"
    cards.make_project(project, types)
    results = []
    with (out / "receipts.jsonl").open("x", encoding="utf-8") as log, subprocess.Popen(
            [dotnet, dll, project], env=env, cwd=out, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            encoding="utf-8") as proc:

        def call(op, expected=None, **args):
            request = dict(op=op, **args)
            proc.stdin.write(json.dumps(request) + "\n")
            proc.stdin.flush()
            response = json.loads(proc.stdout.readline())
            log.write(json.dumps(dict(input=request, expected=expected, actual=response)) + "\n")
            require(response.get("error") == expected, (op, expected, response))
            results.append(expected)
            return response

        try:
            exercise(project, call)
        finally:
            proc.stdin.close()
            require(proc.wait(timeout=15) == 0, "consumer failed")
    require(all(inputs[path.name] == digest(path) == digest(src / path.name) for path in files), "input drift")
    require(all(inputs[path.name] == digest(path) for path in helpers), "helper drift")
    report = dict(dotnet=version, command=command, inputs=inputs, assembly=digest(dll),
                  total=len(results), rejected=sum(code is not None for code in results),
                  receipts=digest(out / "receipts.jsonl"))
    (out / "summary.json").write_text(json.dumps(report, indent=2) + "\n", "utf-8")
    print(report)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("dotnet", "types", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    run(**vars(parser.parse_args()))

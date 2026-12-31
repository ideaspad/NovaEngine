"""RFLOAD-01-FIELD and RFLOAD-02-LAYOUT: compare .NET readers with the source contracts."""
import argparse
from decimal import Decimal, localcontext
from hashlib import sha256
import json
import os
from pathlib import Path
import platform
import shutil
import struct
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
TOOLS = ROOT / "tools/binding_generator"
sys.path[:0] = [str(p) for p in (TOOLS, HERE.parent, HERE.parents[1] / "data", ROOT / "tools/asset_baker")]
try:
    import card_fixture
    import prepare
    from declaration_bindings import bindings
    from library_metadata import canonical
    from nova_baker.structured_asset import read_asset
    from nova_baker.source_json import SourceError
    from type_catalog import Catalog, CatalogError, _binary32
finally:
    del sys.path[:4]

SOURCES = [prepare.PREVIEW / name for name in ("FieldCatalog.cs", "AssetReader.cs", "SourceStore.cs")]
SOURCES += [ROOT / "engine/reflection/managed/Nova.Declarations.cs", HERE / "Fields.cs"]
SOURCES += [ROOT / "tests/refactor/types" / name for name in ("Health.cs", "Sprite.cs")]
INPUTS = SOURCES + [Path(__file__).resolve(), Path(card_fixture.__file__), Path(prepare.__file__),
                    ROOT / "tools/asset_baker/nova_baker/source_json.py",
                    ROOT / "tools/asset_baker/nova_baker/structured_asset.py", TOOLS / "type_catalog.py",
                    TOOLS / "library_metadata.py", TOOLS / "declaration_bindings.py"]


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def cases():
    def row(kind, text, partial=False, override=None):
        return dict(type=kind, source=text, partial=partial, override=override)

    yield row("Unknown", "{}")
    for kind in ("Health", "Halo", "Sprite"):
        for text in (None, "{}", "null", "[]"):
            yield row(kind, text)
            yield row(kind, text, True)
    for text in ('{"maxHp":1}', '{"maxHp":2147483648}', '{"maxHp":2147483647}', '{"maxHp":0}',
                 '{"maxHp":1.0}', '{"maxHp":1e0}', '{"maxHp":"5"}', '{"hp":3}', '{"MaxHp":3}',
                 '{"maxHp":true}', '{"maxHp":null}', '{"recoverySpeed":-0.00}', '{"other~/path":1}'):
        yield row("Health", text)
    for name in ("hp", "maxHp", "unknown"):
        yield row("Health", "15", override=name)
    for text in ('{"alpha":0.1}', '{"opacity":0.1,"alpha":0.1}', '{"2":1}',
                 '{"opacity":1,"\\u006fpacity":0}', '{"opacity":"0.1"}'):
        yield row("Sprite", text)
    for number in ("0", "-0", "1", "0.1", "1e-80", "1e400", "1.000000000000000000000000000001",
                   "-1e-80", "0.100000000000000000000000000000001", "0.100000000000000000000000000000002"):
        yield row("Sprite", '{"opacity":' + number + '}')
        yield row("Sprite", number, override="alpha")
        yield row("Sprite", number, override="opacity")
    for texture in ({"key": "art/sword"}, {"key": " "}, {"key": "a\n"}, {"key": "x", "path": "y"},
                    {"guid": "0000000000000000"}, {"guid": "abcd000000000001", "key": "x"}, None):
        yield row("Halo", json.dumps({"texture": texture}))
    for local in ("9007199254740992", "9007199254740993", "18446744073709551615",
                  "18446744073709551616", 1, "01", "0", "1\x00"):
        yield row("Halo", json.dumps({"guid": "abcd000000000001", "localId": local}), override="texture")
    yield row("Halo", "0.125", override="opacity")
    yield row("Health", "1.2500e+1", override="recoverySpeed")

    # Neighbours of zero, the normal/subnormal boundary, 0.1, 1, and max.
    edges = {2, 0x3dcccccc}
    for exponent in range(255):
        for fraction in (0, 1, 0x7ffffe, 0x7fffff):
            edges.add((exponent << 23) + fraction)
    edges.remove(0x7f7fffff)  # Overflow is checked separately below.
    for bits in sorted(edges):
        for token in midpoint_tokens(bits):
            for sign in ("", "-"):
                yield row("Health", sign + token, override="recoverySpeed")
    for delta in (-1, 0, 1):
        yield row("Health", str(2**128 - 2**103 + delta), override="recoverySpeed")


def expected(catalog, case):
    kind, name, raw = case["type"], case["override"], case["source"]
    try:
        if name:
            catalog.field(kind, name)
            raw = "{" + json.dumps(name) + ":" + raw + "}"
        values = catalog.read_fields(kind, (raw or "{}").encode(), partial=bool(name or case["partial"]))
    except CatalogError as error:
        if name:
            part = "field" if error.code in {"unknown_field", "permission_denied"} else "value"
            path = "/overrides/0/" + part
        else:
            path = "/fields"
            if error.path.startswith("fields."):
                path += "/" + error.path[7:].replace("~", "~0").replace("/", "~1")
        return {"Code": error.code, "Path": path}
    result = {}
    for fid, value in values.items():
        runtime = value.runtime
        if isinstance(runtime, float):
            runtime = struct.pack(">f", runtime).hex()
        result[fid] = dict(TypeGuid=catalog.describe(kind)["guid"], Name=value.name,
                           SourceName=value.source_name or value.name, Supplied=value.supplied,
                           source=value.value, runtime=runtime)
    return result


def midpoint_tokens(bits):
    def binary(value):
        return struct.unpack("<f", struct.pack("<I", value))[0]

    with localcontext() as ctx:
        ctx.prec = 230
        halfway = Decimal((binary(bits) + binary(bits + 1)) / 2)
        return [str(halfway + delta) for delta in (Decimal("-1e-160"), 0, Decimal("1e-160"))]


def layout_cases(samples):
    def row(name, token):
        measures = {} if token is None else {name: "@"}
        doc = dict(schemaVersion=1, guid=card_fixture.UI_GUID, type="UI",
                   children=[dict(localId="1", layout=measures)])
        return dict(measure=name, token=token, source=json.dumps(doc).replace('"@"', token or "0"))

    for name in ("x", "y", "width", "height"):
        for token in (None, "null", "false", '"1"', "-0", "0", "-0.00", "1e-80", "-1e-80",
                      "1e400", "-1e400", "80", "-80", "0.1"):
            yield row(name, token)
        for sign in ("", "-"):
            for delta in (-1, 0, 1):
                yield row(name, sign + str(2**128 - 2**103 + delta))
            for bits in (0, 0x7ffffe, 0x800000, 0xfffffe):
                for token in midpoint_tokens(bits):
                    yield row(name, sign + token)
    yield row("not~/aMeasure", "1")
    for case in samples:
        if case["override"] == "recoverySpeed":
            yield row("x", case["source"])


def layout_expected(catalog, case):
    name = case["measure"]
    try:
        asset = read_asset(case["source"].encode(), catalog)
    except SourceError as error:
        pointer = "".join("/" + str(t).replace("~", "~0").replace("/", "~1") for t in error.path)
        return dict(Code=error.code, Path=pointer)
    measures = asset.at(("children", 0, "layout"))
    if name not in measures:
        return dict(Code="missing_measure", Path="/children/0/layout/" + name)
    value = measures[name]
    if Decimal(value).copy_abs() <= 2**-150:
        # The layout grammar allows tiny coordinates, even negative x and y.
        return "80000000" if case["token"].startswith("-") else "00000000"
    return struct.pack(">f", _binary32(value)).hex()


def clicks(out, invoke, types, game_sdk, sdk_pin, sdk):
    # Compile the ordinary CPU host, including CardGame, against the installed
    # SDK. Only the isolated .NET 11 comparison adjusts the target framework.
    inputs = prepare._inputs(game_sdk, sdk_pin, types)
    project = out / "cpu"
    project.mkdir()
    for path, pin in inputs.items():
        copy = project / path.name
        shutil.copyfile(path, copy)
        if digest(copy) != pin:
            raise ValueError(f"changed CPU input {path}")
    csproj = project / "Host.csproj"
    framework = f'net{int(sdk.split(".")[0])}.0'
    if framework != "net10.0":
        csproj.write_bytes(csproj.read_bytes().replace(b"net10.0", framework.encode()))
    artifacts = out / "cpu-build"
    invoke("cpu-build", "build", csproj, "-c", "Release", "--artifacts-path", artifacts,
           "--disable-build-servers", "--source", out / "temp", "-p:NuGetAudit=false",
           "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false")
    host = artifacts / "bin/Host/release/Host.dll"
    request = b'{"op":"open"}\n{"op":"tap","x":0,"y":1}\n'
    (out / "tap.jsonl").write_bytes(request)
    result = []
    for label, width, bits, expected_id in zip(("below", "tie", "above"), midpoint_tokens(0x800000),
                                                ("00800000", "00800000", "00800001"), (0, 0, 17), strict=True):
        root = out / label
        card_fixture.make_project(root, types)
        panel = root / card_fixture.UI_PATH
        doc = json.loads(panel.read_bytes())
        doc["children"][1]["layout"] = dict(x=-1.17549435e-38, y=0, width="@", height=40)
        panel.write_bytes(json.dumps(doc).replace('"@"', width).encode())
        rows = invoke("tap-" + label, host, root, request=request).splitlines()
        hello, opened, tapped = map(json.loads, rows)
        if opened["error"] or tapped["error"] or hello["process"] != tapped["process"]:
            raise AssertionError((opened, tapped))
        bounds = opened["data"]["cards"][1]["bounds"]
        actual_bits = struct.pack(">f", bounds["width"]).hex()
        up = tapped["data"]["up"]
        if (actual_bits, up["clicked"], up["clicks"]) != (bits, expected_id, int(bool(expected_id))):
            raise AssertionError(f"{label}: {actual_bits} click={up['clicked']} count={up['clicks']}")
        result.append(dict(case=label, width=actual_bits, clicked=up["clicked"], source=digest(panel)))
    if inputs != prepare._inputs(game_sdk, sdk_pin, types):
        raise RuntimeError("CPU inputs changed during the run")
    return dict(sdk=sdk_pin, host=digest(host), runtime=hello["runtime"], framework=framework,
                project=digest(csproj), inputs={p.name: pin for p, pin in inputs.items()}, results=result)


def run(out, base, dotnet, game_sdk=None, sdk_pin=None):
    if out.is_relative_to(ROOT) or ROOT.is_relative_to(out) or out.is_relative_to(base):
        raise ValueError("choose a fresh output directory outside both source trees")
    out.mkdir(parents=True)
    home = out / "temp"
    home.mkdir()
    env = dict(os.environ, TMP=str(home), TEMP=str(home), TMPDIR=str(home),
               DOTNET_ROOT=str(dotnet.parent), DOTNET_CLI_HOME=str(home), DOTNET_NOLOGO="1",
               NUGET_PACKAGES=str(home / "packages"), NUGET_HTTP_CACHE_PATH=str(home / "http"),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true")

    def invoke(label, *argv, request=None):
        cmd = [str(dotnet), *map(str, argv)]
        with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(cmd), file=stream)
        result = subprocess.run(cmd, cwd=out, env=env, input=request, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=150)
        (out / (label + ".log")).write_bytes(result.stdout)
        result.check_returncode()
        return result.stdout.decode("utf-8").strip()

    def inputs():
        pins = {path.relative_to(ROOT).as_posix(): digest(path) for path in INPUTS}
        pins.update({name: digest(base / name) for name in ("types.json", "Nova.Types.g.cs")})
        return pins

    before = inputs()
    sdk = invoke("sdk", "--version")
    samples = list(cases())
    batch = out / "cases.jsonl"
    batch.write_text("".join(json.dumps(row) + "\n" for row in samples), encoding="utf-8")
    summary = dict(task="RFLOAD-02-LAYOUT", sdk=sdk, platform=platform.platform(), python=sys.version,
                   inputs=before, cases=digest(batch), profiles={})
    for profile in ("full", "variant"):
        project = out / profile
        project.mkdir()
        for src in SOURCES:
            shutil.copyfile(src, project / src.name)
        raw = (base / "types.json").read_bytes()
        generated = project / "Nova.Types.g.cs"
        if profile == "full":
            shutil.copyfile(base / generated.name, generated)
        else:
            # One separate compiled catalog exercises aliases and denied fields,
            # which are absent from the ordinary project's declaration snapshot.
            root = json.loads(raw)
            types = {entry["name"]: entry["fields"] for entry in root["types"]}
            types["Sprite"][0].update(aliases=["alpha"], stableId=str(2**64 - 1),
                                      defaultText="0.1", maximumText="0.100000000000000000000000000000001")
            types["Health"][0].update(aliases=["hp"], permissions=["create", "read", "update"])
            types["Health"][1].update(minimumText=None)
            raw = canonical(root).encode()
            text = bindings(root, sha256(raw).hexdigest())[generated.name]
            generated.write_bytes(text.encode())
        catalog = Catalog.from_bytes(raw, version=1, digest=sha256(raw).hexdigest())
        declarations = project / "types.json"
        declarations.write_bytes(raw)
        csproj = project / "Fields.csproj"
        csproj.write_text('<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><OutputType>Exe</OutputType>'
                          f'<TargetFramework>net{int(sdk.split(".")[0])}.0</TargetFramework>'
                          '<TreatWarningsAsErrors>true</TreatWarningsAsErrors><Nullable>enable</Nullable>'
                          '</PropertyGroup></Project>', encoding="utf-8")
        artifacts = out / (profile + "-build")
        invoke(profile + "-build", "build", csproj, "-c", "Release", "--artifacts-path", artifacts,
               "--disable-build-servers", "--source", home, "-p:NuGetAudit=false",
               "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false")
        host = artifacts / "bin/Fields/release/Fields.dll"
        rows = invoke(profile, host, declarations, batch).splitlines()
        accepted = 0
        for case, line in zip(samples, rows, strict=True):
            control = expected(catalog, case)
            actual = json.loads(line)
            if "Code" not in actual:
                accepted += 1
                for row in actual.values():
                    text = row["source"]
                    if row["Supplied"] and text not in case["source"]:
                        raise AssertionError(f"changed the source spelling in {case}: {text}")
                    row["source"] = json.loads(text, parse_float=Decimal)
            if actual != control:
                raise AssertionError(f"{profile} {case}\nexpected {control}\nobserved {actual}")
        summary["profiles"][profile] = dict(catalog=catalog.digest, host=digest(host), accepted=accepted,
                                             rejected=len(samples) - accepted, pinChecks=4)
        if profile == "full":
            layouts = list(layout_cases(samples))
            batch_ui = out / "layout.jsonl"
            batch_ui.write_text("".join(json.dumps(row) + "\n" for row in layouts), encoding="utf-8")
            replies = invoke("layout", host, declarations, batch_ui).splitlines()
            allowed = 0
            for case, line in zip(layouts, replies, strict=True):
                control = layout_expected(catalog, case)
                if json.loads(line) != control:
                    raise AssertionError(f"layout {case}\nexpected {control}\nobserved {line}")
                allowed += isinstance(control, str)
            summary["layout"] = dict(cases=digest(batch_ui), accepted=allowed, rejected=len(layouts) - allowed)
    if game_sdk:
        summary["cpu"] = clicks(out, invoke, base / "types.json", game_sdk, sdk_pin, sdk)
    if inputs() != before:
        raise RuntimeError("input changed, repeat with stable sources")
    report = out / "summary.json"
    report.write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(sdk, digest(report), summary["profiles"], summary["layout"], summary.get("cpu", {}).get("results"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--catalog-dir", type=Path, required=True, help="RFTYPE-03 full output")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dotnet", type=Path, default=shutil.which("dotnet"))
    parser.add_argument("--sdk", type=Path, help="installed SDK prefix for the additional CPU click test")
    parser.add_argument("--sdk-pin", help="SHA-256 of the selected sdk.json")
    args = parser.parse_args()
    if not args.dotnet:
        parser.error("requires .NET SDK 10 or later")
    if bool(args.sdk) != bool(args.sdk_pin):
        parser.error("supply both --sdk and --sdk-pin to exercise the CPU host")
    run(args.out.resolve(), args.catalog_dir.resolve(strict=True), args.dotnet.resolve(strict=True),
        args.sdk.resolve(strict=True) if args.sdk else None, args.sdk_pin)

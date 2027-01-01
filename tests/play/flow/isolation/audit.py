"""Independent Windows application audit. Read bytes and prior captures only."""
from __future__ import annotations

import argparse
from datetime import datetime
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path, PurePosixPath
import re
from runpy import run_path
import shutil
import stat
import subprocess
import sys
import zlib

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
HOST, MODULE, MANIFEST = "Nova.Desktop.dll", "business/Game.Business.dll", "business/manifest.json"
FX = "10.0.16"
SHARED = f"runtime/shared/Microsoft.NETCore.App/{FX}/"
FXR = f"runtime/host/fxr/{FX}/hostfxr.dll"
# Cross-check the 183 files of the frozen Windows JIT subset from PLFIRST-03.
RUNTIME_SET = "f3058c6778a25967f930a3b6f26508d984c47e1558665dd5a73b697a1850e2e5"
APPHOST = "ae8f9f4deaf8ccbcac32d7513062d3847d14a7b46cbd883bd2edd6afa5d49796"
GAMES = {"Starport", "Starfall"}
PROFILES = {"pack", "preview"}
CATALOG = {"Nova.Assets", "Nova.SceneAssets", "Nova.Ui", "Nova.Effects", "Nova.Composition"}
LIBS = CATALOG | {"Game.Factory", "Game.Types", "Nova.Scene", "Nova.Language", "SceneClient"}
VCRT = {"vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll"}
LOADED = {"nova.desktop.dll", "nova.language.dll", "nova.scene.dll", "nova.sceneassets.dll",
          "nova.assets.dll", "game.factory.dll", "game.types.dll", "sceneclient.dll"}
SYSTEM = {"gdi32.dll", "user32.dll", "kernel32.dll", "advapi32.dll", "shell32.dll",
          "d3d12.dll", "dxgi.dll", "ole32.dll", "mscoree.dll"}
OPTIONAL = {"novauibinding.dll": "Nova.Ui", "novaglyphs.dll": "Nova.Composition",
            "nova_web_bridge.dll": "Nova.Language"}
UPDATE = REPO / "tools/cli/verify/round/update.py"
BUSINESS = "Game.Business.dll"


def require(test, reason):
    if not test:
        raise ValueError(reason)


def digest(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def read(path, pin=None):
    def unique(pairs):
        obj = dict(pairs)
        require(len(obj) == len(pairs), f"duplicate JSON key in {path.name}")
        return obj

    raw = path.read_bytes()
    if pin is not None:
        require(sha256(raw).hexdigest() == pin, f"wrong SHA-256 for {path.name}")
    return json.loads(raw, object_pairs_hook=unique)


def write(path, value):
    with path.open("x", encoding="utf-8", newline="\n") as out:
        json.dump(value, out, indent=2, sort_keys=True, ensure_ascii=False, allow_nan=False)
        out.write("\n")


def inventory(root):
    pending, files, names = [root], {}, set()
    while pending:
        path = pending.pop()
        data = path.lstat()
        rel = path.relative_to(root).as_posix()
        require(not stat.S_ISLNK(data.st_mode) and
                not getattr(data, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT, f"link: {rel}")
        require(rel.casefold() not in names, f"duplicate path: {rel}")
        names.add(rel.casefold())
        if stat.S_ISDIR(data.st_mode):
            pending.extend(path.iterdir())
        else:
            require(stat.S_ISREG(data.st_mode) and data.st_nlink == 1, f"unexpected file: {rel}")
            files[rel] = digest(path)
    return files


def inspect_runtime(app, files):
    options = read(app / "Nova.Desktop.runtimeconfig.json")["runtimeOptions"]
    require(options["rollForward"] == "Disable" and
            options["framework"] == {"name": "Microsoft.NETCore.App", "version": FX} and
            options["configProperties"]["System.Reflection.Metadata.MetadataUpdater.IsSupported"] is False,
            "expected private .NET runtime with hot reload disabled")
    # Use the same subset as first/offline.py. Derive from the runtime's own
    # win-x64 graph and also compare the byte set with the prior offline player.
    deps = read(app / SHARED / "Microsoft.NETCore.App.deps.json")
    target = deps["targets"][".NETCoreApp,Version=v10.0/win-x64"][f"Microsoft.NETCore.App.Runtime.win-x64/{FX}"]
    omit = ("mscord", "clretwrc", "clrgcexp", "microsoft.diasymreader.native",
            "msquic.", "system.io.compression.native.")
    dlls = {name for name in target["runtime"].keys() | target["native"].keys()
            if re.fullmatch(r"[\w.+-]+\.dll", name) and not name.lower().startswith(omit)}
    fixed = {FXR, "runtime/LICENSE.txt", "runtime/ThirdPartyNotices.txt"}
    expected = fixed | {SHARED + name for name in dlls |
                        {".version", "Microsoft.NETCore.App.deps.json", "Microsoft.NETCore.App.runtimeconfig.json"}}
    actual = {name: pin for name, pin in files.items() if name.startswith("runtime/")}
    require(expected == actual.keys(), f"wrong runtime set: {sorted(expected ^ actual.keys())[:3]}")
    pins = {k[8:]: v for k, v in actual.items()}
    require(sha256(json.dumps(pins, sort_keys=True, separators=(",", ":")).encode()).hexdigest() == RUNTIME_SET,
            "runtime differs from PLFIRST-03")
    return expected


def layout(build, runtime):
    files = build["files"]
    expected = set(runtime) | {build["name"] + ".exe", HOST, "Nova.Desktop.deps.json",
        "Nova.Desktop.runtimeconfig.json", "NovaSurface.dll", "NovaEffects.dll", "application.json",
        "declarations/nova.project.json", "declarations/application.json", MODULE, MANIFEST, "business/manifest.sig",
        "licenses/LICENSE-Godot.txt", "licenses/THIRD_PARTY_NOTICES.md"} | {n + ".dll" for n in LIBS}
    if build["profile"] == "pack":
        expected |= {"delivery/catalog.json", "delivery/startup.pack",
                     "art/delivery.json", "art/catalog.json", "art/startup.pack", "art/onDemand.pack"}
    else:
        expected |= {"NovaDirectPreview.dll", "authoring.json", "project/types.json"}
        for path, pin in build["inputs"].items():
            if path.startswith("Application/Project/"):
                rel = path.removeprefix("Application/Project/")
                if re.fullmatch(r"(Types/[^/]+\.cs|Assets/[^/]+\.json|nova\.project\.json|assets\.ids\.json)", rel):
                    expected.add("project/" + rel)
            if re.fullmatch(r"Assets/p/[^/]+\.png", path):
                name = "art/" + path.split("/")[-1]
                require(files.get(name) == pin, f"unexpected source image: {name}")
                expected.add(name)
        require(sum(x.startswith("art/") for x in expected) == 16, "expected sixteen source images")
    require(expected == files.keys(), f"wrong {build['profile']} file set: {sorted(expected ^ files.keys())[:3]}")


def inspect_build(path, pin, app):
    build = read(path, pin)
    require(build["schema"] == "nova.application.build.v1" and build["profile"] in PROFILES
            and build["name"] in GAMES and build["project"] == build["name"].lower()
            and build["business"] == "A" and build["target"] == "windows-x64"
            and build["backend"] == "D3D12", "wrong build target")
    files = build["files"]
    require(inventory(app) == files, "installation differs from build")
    config = read(app / "application.json")
    require(build["configuration"] == config and config["project"] == build["project"]
            and config["profile"] == build["profile"] and config["sdkId"] == build["sdkPin"]
            and config["sourceRevision"] == build["sourceRevision"], "wrong configuration")
    manifest = read(app / MANIFEST, build["manifestPin"])
    base = manifest["baseline"]
    require(base["application"] == build["project"] and base["profile"] == build["profile"]
            and base["sdk"] == build["sdkPin"] and base["target"] == "win-x64"
            and base["backend"] == "CoreCLR" and base["runtime"] == FX
            and manifest["version"] == "A" and manifest["entry"] == "Project.Game"
            and manifest["moduleSha256"] == build["modulePin"] == files[MODULE]
            and manifest["baselineSha256"] == build["baselinePin"]
            and build["hostPin"] == files[HOST]
            and base["files"] == {k: v for k, v in files.items() if not k.startswith("business/")},
            "composition does not match installed application")
    runtime = inspect_runtime(app, files)
    layout(build, runtime)
    return build, runtime


def check_compiler(folder, build):
    preview = build["profile"] == "preview"
    inputs = {}
    for label in ("module", "host"):
        path = folder / "work" / (label + ".inputs.json")
        info = read(path)
        props = info["properties"]
        symbols = set(props["DefineConstants"].split(";"))
        require(props["NovaPackOnly"].casefold() == str(not preview).lower() and
                ("NOVA_PACK_ONLY" in symbols) == (not preview), "wrong pack defines")
        if label == "host":
            require(("NOVA_DEV_SESSION" in symbols) == preview and
                    ("NOVA_SHIPPING" in symbols) == (not preview), "host configuration mismatch")
            require(all(re.fullmatch(r"host/(?:(?:dev|window|boot)/)?[\w.]+\.cs", p) for p in info["sources"]) and
                    any(p.startswith("host/dev/") for p in info["sources"]) == preview, "unexpected host sources")
        else:
            require(all(p.startswith(("Scripts/", "Application/")) and p.endswith(".cs") and
                        not any(token in p for token in (":", "\\")) and ".." not in PurePosixPath(p).parts
                        for p in build["sources"]), "invalid business source")
            require(sorted("game/" + p for p in build["sources"]) == sorted(info["sources"]),
                    "unexpected compiled business sources")
            require(all(digest(folder / "work/game" / source) == build["inputs"][source]
                        for source in build["sources"]), "staged source differs from build input")
        inputs[label] = dict(pin=digest(path), **info)
    return inputs


def no_work_paths(raw, name, template=None):
    # The Microsoft apphost carries its own vendor CodeView path. Exempt only
    # this same byte string in the pinned original template. Never accept a
    # project path leaked by our compiler or a loose key in the file set.
    for pattern in (rb"(?<![a-zA-Z])[A-Za-z]:[\\/][^\x00\r\n]{2,256}",
                    rb"(?<![a-zA-Z]\x00)[A-Za-z]\x00:\x00[\\/]\x00(?:[^\x00][\x00-\xff]){2,128}"):
        for hit in re.findall(pattern, raw):
            require(template is not None and hit in template, f"absolute path in {name}")
    require(not re.search(rb"-----BEGIN [A-Z ]*PRIVATE KEY-----", raw.replace(b"\0", b"")),
            f"private key marker in {name}")


def check_embedded_paths(raw, name, block):
    # Use the PE debug directory, never a search for the MPDB byte sequence.
    # Compressed bytes can resemble "s:\" even when the symbols contain no path.
    offset, size, decoded = block["offset"], block["size"], block["decoded"]
    limit = 16 * 1024 * 1024  # Also checked before PEReader allocates the PDB.
    require(0 <= offset <= len(raw) - size and 8 < size <= limit and 4 <= decoded <= limit
            and raw[offset:offset+4] == b"MPDB" and int.from_bytes(raw[offset+4:offset+8], "little") == decoded,
            f"invalid embedded PDB block: {name}")
    stream = zlib.decompressobj(-zlib.MAX_WBITS)
    try:
        pdb = stream.decompress(raw[offset+8:offset+size], decoded + 1)
    except zlib.error as exc:
        raise ValueError(f"invalid embedded PDB stream: {name}") from exc
    require(stream.eof and not stream.unused_data and not stream.unconsumed_tail
            and len(pdb) == decoded and pdb.startswith(b"BSJB"), f"invalid embedded PDB payload: {name}")
    no_work_paths(raw[:offset], name)
    no_work_paths(pdb, name + " (embedded PDB)")
    no_work_paths(raw[offset+size:], name)


def apphost_bytes(raw, template):
    # The installed .NET 10.0.16 host pack reserves two independent slots.
    # Locate those slots from the original SDK template, not from the game.
    require(sha256(template).hexdigest() == APPHOST, "unexpected .NET apphost template")
    for marker, value in ((b"\x00\x0019ff3e9c3602ae8e841925bb461a0adb064a1f1903667a5e0d87e8f608f425ac",
                           b"\x02\x00runtime\x00"),
                          (b"c3ab8ff13720e8ad9047dd39466b3c8974e592c2fa383d4a3960714caef0c4f2",
                           b"Nova.Desktop.dll\x00")):
        require(template.count(marker) == 1, "apphost template changed")
        require(raw.startswith(value, template.index(marker)), "wrong apphost assembly or runtime search")
    no_work_paths(raw, "apphost", template)


def check_sources(name, included, source, candidate_roots=()):
    """A and host are exact. A signed B may add .cs files in the sealed business roots."""
    actual = [p for p in included if not p.startswith("obj/")]
    if name == BUSINESS and candidate_roots:
        require(len({p.casefold() for p in actual}) == len(actual), "duplicate B source")
        for path in set(actual) - set(source):
            parts = path.split("/")
            require(len(parts) >= 4 and parts[:2] == ["game", "Application"] and
                    parts[2] in candidate_roots and not {"", ".", ".."}.intersection(parts) and
                    ":" not in path and path.endswith(".cs"), "unexpected B source: " + path)
        actual = [p for p in actual if p in source]
    require(sorted(actual) == sorted(source), f"source list differs from embedded PDB: {name}")


def validate_pe_images(build, images, inputs, candidate_roots=()):
    preview = build["profile"] == "preview"
    a = {row["assembly"]["name"]: row["assembly"] for row in images.values() if row["assembly"]}
    require(a.keys() == LIBS | {"Nova.Desktop", "Game.Business"}, "wrong managed assembly set")
    for name, row in images.items():
        is_managed = row["assembly"] is not None
        if is_managed:
            require(name == row["assembly"]["name"] + ".dll" and row["machine"] in {"I386", "Amd64"},
                    f"assembly identity: {name}")
        else:
            require(row["machine"] == "Amd64", f"need x64 native image: {name}")
        require((row["embedded"] is not None) == (preview and name in (HOST, "Game.Business.dll")),
                f"incorrect embedded symbol set: {name}")
        if name.endswith(".exe"):
            continue  # Pinned vendor CodeView string checked against apphost template.
        if preview and name in (HOST, "Game.Business.dll"):
            require(len(row["debug"]) == 1 and row["documents"] and
                    all(p.replace("\\", "/").startswith("/_/") for p in row["documents"]),
                    f"missing or unmapped embedded symbols: {name}")
            source = inputs["host" if name == HOST else "module"]["sources"]
            included = [p.replace("\\", "/")[3:] for p in row["documents"]]
            check_sources(name, included, source, candidate_roots)
        else:
            require(not row["debug"] and not row["documents"], f"unexpected symbols: {name}")

    for name, assembly in a.items():
        for ref in assembly["refs"]:
            require(ref in a or SHARED + ref + ".dll" in build["files"], f"{name} needs {ref}.dll")
        meta = assembly["meta"]
        if name in CATALOG | {"Nova.Desktop", "Game.Business"}:
            require(meta.get("Nova.Profile") == build["profile"], f"wrong profile: {name}")
        if name in CATALOG:
            require(meta.get("Nova.Catalog") == build["typeDigest"], f"wrong declaration: {name}")
        if name in CATALOG - {"Nova.Assets", "Nova.SceneAssets"}:
            require(meta["Nova.Assets"] == build["files"]["Nova.Assets.dll"], f"wrong reader: {name}")
        if name in {"Game.Business", "Nova.Desktop"}:
            require(meta.get("Nova.Project") == build["project"] and not assembly["optional"],
                    f"project or optional direct reference mismatch: {name}")
        if not preview:
            require(not any(t.startswith("Nova.Development.") for t in assembly["types"]) and
                    not any(t.startswith(("Nova.Development", "System.IO.Pipes", "System.Net."))
                            for t in assembly["refs"]), f"unexpected control dependency in offline player: {name}")
    host, game = a["Nova.Desktop"], a["Game.Business"]
    require(host["signer"] and game["meta"]["Nova.HostPin"] == build["hostPin"] and
            "Nova.Desktop" in game["refs"] and "Game.Business" not in host["refs"],
            "wrong module-to-host binding")
    for typename in ("Nova.Application.ApplicationHistory", "Nova.Application.Observation",
                     "Nova.Application.SourceImages", "Nova.Application.Decision", "Nova.Application.Target"):
        require((typename in host["types"]) == preview, f"unexpected development type set: {typename}")
    for item, typename in ((host, "Nova.Application.IApplication"), (game, "Project.Game")):
        methods = item["methods"][typename]
        require({"Start", "Update", "Presented", "CancelInput"} <= set(methods) and
                all((m in methods) == preview for m in ("Inspect", "Reload")), f"wrong game interface: {typename}")
    require(("ReloadImages" in host["methods"]["Nova.Application.Surface"]) == preview, "source reload mismatch")
    reader = a["Nova.Assets"]
    store = reader["methods"]["Nova.Assets.SourceStore"]
    loader = reader["methods"]["Nova.Assets.PreviewLoader"]
    require(("Nova.Assets.PackReader" in reader["types"]) == (not preview), "wrong reader type")
    if preview:
        require(".ctor" in store and ".ctor" in loader, "missing project reader")
    else:
        require(loader == ["Decode"] and store == ["CheckName", "Parse", "ValidRect", "ValidateImage"],
                "unexpected project reader method in player")
    return a


def native_dependencies(preview, images, managed):
    native = {name.lower(): row for name, row in images.items() if not row["assembly"]}
    surface = native["novasurface.dll"]
    expected = {"LiveOpen", "ViewBlit", "ViewClose", "ViewDraw"} | ({"ViewImages"} if preview else set())
    require(set(surface["exports"]) == expected, "surface export profile mismatch")
    require(("NovaDirectPreview.dll" in surface["imports"]) == preview, "surface import profile mismatch")
    external, optional = set(), set()
    for name, row in native.items():
        for dll in row["imports"] + row["delayed"]:
            lib = dll.lower()
            if lib not in native:
                require(lib in SYSTEM | VCRT or lib.startswith("api-ms-win-crt-"),
                        f"unexpected native dependency: {name} -> {dll}")
                external.add(lib)
    require({"d3d12.dll", "dxgi.dll"} <= external, "missing hardware API imports")
    for owner, assembly in managed.items():
        for imp in assembly["imports"]:
            dll = imp["dll"].lower()
            if not dll.endswith(".dll"):
                dll += ".dll"
            if dll in native:
                require(imp["name"] in native[dll]["exports"], f"missing native entry: {dll}.{imp['name']}")
            elif dll in SYSTEM:
                external.add(dll)
            else:
                require(OPTIONAL.get(dll) == owner, f"undeployed interop target: {owner} -> {dll}")
                optional.add(dll)
    return dict(windows=sorted(external - VCRT), vcRuntime=sorted(external & VCRT),
                undeployedDeclarations=sorted(optional))


def control_entries(managed):
    """Report non-host executables and control implementations even in historical captures."""
    findings = {}
    for name, assembly in managed.items():
        entry = assembly["entryPoint"]
        controls = sorted(t for t in assembly["types"] if t in {
            "Nova.Authoring.Program", "Nova.Application.CaptureOptions", "Nova.Application.ApplicationHistory"
        } or t.startswith("Nova.Development."))
        if controls or (name != "Nova.Desktop" and (entry["token"] != 0 or entry["native"])):
            findings[name] = dict(entryPoint=entry, controlTypes=controls)
    return findings


def check_bytes(name, raw, profile, images):
    if name in (HOST, MODULE) and profile == "preview":
        check_embedded_paths(raw, name, images[Path(name).name]["embedded"])
    else:
        no_work_paths(raw, name)
    if profile == "pack" and name.endswith(".dll"):
        for flag in ("--session", "NovaDirectPreview", "ApplicationHistory", "NOVA_DEV_SESSION"):
            require(flag.encode() not in raw and flag.encode("utf-16le") not in raw,
                    f"developer marker: {name} {flag}")


def check_pe(app, build, runtime, probe, inputs):
    paths = sorted(f for f in build["files"] if f not in runtime)
    targets = [name for name in paths if name.endswith((".dll", ".exe"))]
    apphost_bytes((app / (build["name"] + ".exe")).read_bytes(), probe.template)
    rows = probe.inspect([app / name for name in targets])
    images = {row["file"]: row for row in rows}
    require(len(images) == len(targets) and all(images[Path(p).name]["pin"] == build["files"][p]
                                                  for p in targets), "PE set changed")
    managed = validate_pe_images(build, images, inputs)
    for name in paths:
        if name.endswith((".sig", ".exe", ".pack", ".png")):
            continue
        check_bytes(name, (app / name).read_bytes(), build["profile"], images)
    deps = read(app / "Nova.Desktop.deps.json")["targets"][".NETCoreApp,Version=v10.0"]
    deployed = {p for entry in deps.values() for p in entry.get("runtime", {})}
    require(deployed == {k + ".dll" for k in LIBS | {"Nova.Desktop"}}, "invalid desktop deps graph")
    return dict(images=images, signer=managed["Nova.Desktop"]["signer"], controls=control_entries(managed),
                **native_dependencies(build["profile"] == "preview", images, managed))


def check_candidate(folder, manifest_pin, app, build, pe, probe, inputs, verify):
    """B replaces one business module. Verify its signature and use the same installed host and libraries."""
    files = inventory(folder)
    require(files.get("manifest.json") == manifest_pin, "wrong B manifest pin")
    module_pin = files.get(BUSINESS)
    require(module_pin and module_pin != build["modulePin"], "missing B module or unchanged A")
    original = read(app / MANIFEST, build["manifestPin"])
    require(verify(folder, original, pe["signer"], "B", module_pin) == files, "changed B input")
    path = folder / BUSINESS
    image, = probe.inspect([path])
    require(image["file"] == BUSINESS and image["pin"] == module_pin, "B module changed")
    images = pe["images"] | {BUSINESS: image}
    declaration = "declarations/application.json"
    roots = read(app / declaration, build["files"][declaration])["sourceRoots"]
    managed = validate_pe_images(build, images, inputs, roots)
    check_bytes(MODULE, path.read_bytes(), build["profile"], images)
    dependencies = native_dependencies(build["profile"] == "preview", images, managed)
    require(inventory(folder) == files, "B changed during audit")
    return dict(files=files, image=image, controls=control_entries({"Game.Business": managed["Game.Business"]}),
                **dependencies)


def check_sample(app, build, sample, pid):
    require(type(pid) is int and pid > 0 and sample["pid"] == pid and
            sample["profile"] == build["profile"], "wrong child identity")
    modules = sample["modules"]
    preview = build["profile"] == "preview"
    required = {f"{build['project']}.exe", "hostfxr.dll", "hostpolicy.dll", "coreclr.dll",
                "clrjit.dll", "d3d12.dll", "dxgi.dll", "novasurface.dll"}
    require(required | LOADED <= modules.keys() and ("novadirectpreview.dll" in modules) == preview,
            "incomplete module observation")
    require(not modules.keys() & {"clr.dll", "nethost.dll", "novaissuer.dll", "nova.issuer.dll"},
            "unexpected runtime or issuer observed")
    pins, local, vc, driver, system = {}, [], [], [], []
    for name, source in modules.items():
        path = Path(source)
        require(path.is_absolute() and path.name.lower() == name, "ambiguous module path")
        if path.is_relative_to(app):
            rel = path.relative_to(app).as_posix()
            require(rel in build["files"] and rel not in ("dxgi.dll", "d3d12.dll"), "unexpected local module")
            pins[name] = build["files"][rel]
            local.append(rel)
        else:
            require(name not in (required | LOADED) - {"d3d12.dll", "dxgi.dll"} and
                    not name.startswith(("nova", "game.")), f"outside install: {name}")
            if name in VCRT:
                vc.append(name)
            elif "driverstore" in path.as_posix().casefold().split("/"):
                driver.append(name)
            else:
                system.append(name)
    require(pins == sample["modulePins"], "loaded module differs from installed bytes")
    ports = sample["ports"]
    require(ports.keys() == {"tcp4", "tcp6", "udp4", "udp6"} and
            all(type(n) is int and n >= 0 for n in ports.values()), "incomplete endpoint observation")
    if not preview:
        require(not any(ports.values()), "observed player endpoint")
    return dict(local=sorted(local), vcRuntime=sorted(vc), drivers=sorted(driver), system=sorted(system),
                ports=ports, utc=sample["utc"])


def check_live(app, build, path, pin):
    trace = read(path, pin)
    require(not any(key in trace for key in ("error", "closeError", "forcedStop")), "unsuccessful capture")
    if build["profile"] == "preview":
        samples = [trace["probe"]]
        if "probeEnd" in trace:
            samples.append(trace["probeEnd"])
        host = trace["start"]["host"]
        require(trace["closed"] is True and trace["returncode"] == 0
                and trace["start"]["pid"] == trace["pid"] and host["sha256"] == build["hostPin"]
                and host["moduleSha256"] == build["modulePin"] and host["manifestSha256"] == build["manifestPin"],
                "wrong preview session")
    else:
        samples = trace["observations"]
        require(trace["ok"] is True and trace["exitCode"] == 0 and
                len(trace["argv"]) == 1 and Path(trace["argv"][0]) == app / (build["name"] + ".exe") and
                trace["exePin"] == build["files"][build["name"] + ".exe"] and
                trace["modulePin"] == build["modulePin"] and trace["manifestPin"] == build["manifestPin"],
                "wrong player session")
    require(samples and trace["healthFile"] == "health.json" and Path(trace["app"]) == app
            and trace["exePin"] == build["files"][build["name"] + ".exe"], "wrong app, health or module evidence")
    health = read(path.parent / "health.json", trace["healthPin"])
    require(health == trace["health"] and health["schema"] == "nova.business.health.v1"
            and health["pid"] == trace["pid"] and health["application"] == build["project"]
            and health["profile"] == build["profile"] and health["entry"] == "Project.Game"
            and health["version"] == "A" and health["manifestSha256"] == build["manifestPin"]
            and health["moduleSha256"] == build["modulePin"] and health["baselineSha256"] == build["baselinePin"]
            and type(health["submission"]) is int and health["submission"] > 0,
            "business health receipt does not match the installation")
    times = [trace["startedUtc"], health["startUtc"], health["confirmUtc"],
             *(row["utc"] for row in samples), trace["endedUtc"]]
    ordered = [datetime.fromisoformat(t) for t in times]
    require(ordered == sorted(ordered), "capture or health outside process lifetime")
    if build["profile"] == "preview":
        first = trace["frames"][0]
        require(first["receipt"]["presented"] == 1 and first["receipt"]["completion"] == health["submission"],
                "wrong first display receipt")
    return dict(capture=pin, receipt=trace["healthPin"], pid=health["pid"], submission=health["submission"],
                observations=[check_sample(app, build, item, trace["pid"]) for item in samples])


class Probe:
    def __init__(self, dotnet, folder):
        self.dotnet, self.folder = dotnet, folder
        self.env = {k: os.environ[k] for k in ("SystemRoot", "SystemDrive", "ProgramFiles", "ProgramData",
                                                "ProgramFiles(x86)", "WINDIR", "ComSpec")
                    if k in os.environ}
        home = folder / "home"
        home.mkdir()
        self.env.update(DOTNET_CLI_HOME=str(home), USERPROFILE=str(home), HOME=str(home),
                        PATH=os.pathsep.join((str(dotnet.parent), os.defpath)), DOTNET_ROOT=str(dotnet.parent),
                        LOCALAPPDATA=str(home / "local"), APPDATA=str(home / "appdata"),
                        DOTNET_GENERATE_ASPNET_CERTIFICATE="false", NUGET_PACKAGES=str(folder / "cache"),
                        DOTNET_NOLOGO="1", DOTNET_SKIP_FIRST_TIME_EXPERIENCE="1", DOTNET_MULTILEVEL_LOOKUP="0",
                        DOTNET_CLI_TELEMETRY_OPTOUT="1", TMP=str(folder), TEMP=str(folder))
        template = dotnet.parent / f"packs/Microsoft.NETCore.App.Host.win-x64/{FX}/runtimes/win-x64/native/apphost.exe"
        self.template = template.read_bytes()
        for name in ("Inspector.cs", "Inspector.csproj"):
            shutil.copyfile(HERE / name, folder / name)
        (folder / "NuGet.Config").write_bytes(
            b"<configuration><packageSources><clear/></packageSources></configuration>")
        self.version = self.command("--version").decode().strip()
        (folder / "compile.log").write_bytes(self.command(
            "build", "Inspector.csproj", "-c", "Release", "-o", "out", "--configfile", "NuGet.Config",
            "--disable-build-servers", "-m:1", "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
            "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false"))

    def command(self, *args):
        run = subprocess.run([self.dotnet, *args], env=self.env, cwd=self.folder, stdin=subprocess.DEVNULL,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=180)
        require(run.returncode == 0, (run.stderr or run.stdout)[-1200:].decode("utf-8", errors="replace"))
        return run.stdout

    def inspect(self, paths):
        return json.loads(self.command(self.folder / "out/Inspector.dll", *paths))


def player_policy(cases, required):
    players = {label: case for label, case in cases.items() if case["profile"] == "pack"}
    require(not required or players, "--require-player-library needs at least one pack case")
    findings = {label: case["controls"] for label, case in players.items() if case["controls"]}
    return dict(required=required, players=len(players), findings=findings)


def audit(args):
    count = len(args.case)
    require(0 < count <= 4 and (not args.live or len(args.live) == count), "use one live capture per case")
    require(not args.candidate or len(args.candidate) == count, "use one signed B candidate per case")
    if args.require_four:
        require(count == 4 and len(args.live) == 4, "expected four independent installations and captures")
    out = args.out.resolve()
    require(not out.exists() and not out.is_relative_to(REPO), "use a fresh external output")
    for src, _, app in args.case:
        require(not any(out.is_relative_to(p.resolve()) for p in (Path(src).parent, Path(app))),
                "output must be outside build and installation")
    for candidate, _ in args.candidate:
        require(not out.is_relative_to(Path(candidate).resolve()), "output must be outside B candidate")
    verify = run_path(str(UPDATE))["validate_candidate"] if args.candidate else None
    out.mkdir(parents=True)
    probe = Probe(args.dotnet.resolve(strict=True), out)
    cases, sdks, signers, projects = {}, set(), set(), {}
    for index, (path, pin, folder) in enumerate(args.case):
        path = Path(path).resolve(strict=True)
        app = Path(os.path.abspath(folder))
        build, runtime = inspect_build(path, pin, app)
        game, profile = build["name"], build["profile"]
        label = game + "-" + profile
        require(label not in cases, "duplicate profile for project")
        sdks.add(build["sdkPin"])
        require(projects.setdefault(game, build["sourceRevision"]) == build["sourceRevision"],
                "two profiles compiled from different source")
        inputs = check_compiler(path.parent, build)
        pe = check_pe(app, build, runtime, probe, inputs)
        signers.add(pe["signer"])
        candidate = None
        controls = dict(pe["controls"])
        if args.candidate:
            folder, candidate_pin = args.candidate[index]
            candidate = check_candidate(Path(folder).absolute(), candidate_pin, app, build, pe, probe, inputs, verify)
            if candidate["controls"]:
                controls["B/Game.Business"] = candidate["controls"]["Game.Business"]
        live = None
        if args.live:
            capture, capture_pin = args.live[index]
            live = check_live(app, build, Path(capture), capture_pin)
        require(inventory(app) == build["files"] and digest(path) == pin, "application changed during audit")
        report = dict(build=pin, manifest=build["manifestPin"], module=build["modulePin"],
                      host=build["hostPin"], baseline=build["baselinePin"], source=build["sourceRevision"],
                      files=len(build["files"]), runtimeFiles=len(runtime), compiler=inputs, live=live,
                      candidate=candidate, **pe)
        detail = out / (label + ".json")
        write(detail, report)
        cases[label] = dict(detail=detail.name, sha256=digest(detail), build=pin, live=live is not None,
                            profile=profile, controls=controls, candidate=candidate["files"] if candidate else None,
                            files=report["files"], images=len(pe["images"]), signedBy=pe["signer"])
    require(len(sdks) == 1, "expected the same SDK")
    policy = player_policy(cases, args.require_player_library)
    ok = not (policy["required"] and policy["findings"])
    final = dict(ok=ok, schema="nova.application.isolation.v1", sdkPin=sdks.pop(), playerLibrary=policy,
                 netSdk=probe.version, runtime=FX, runtimeSet=RUNTIME_SET, issuers=len(signers),
                 fourLive=len(cases) == 4 and all(v["live"] for v in cases.values()), cases=cases,
                 tools={name: digest(HERE / name) for name in ("Inspector.cs", "Inspector.csproj", "audit.py")})
    if args.candidate:
        final["tools"]["update.py"] = digest(UPDATE)
    if not ok:
        final["reason"] = "player control entry found in " + ", ".join(sorted(policy["findings"]))
    write(out / "report.json", final)
    result = dict(ok=ok, cases=count, fourLive=final["fourLive"], sha256=digest(out / "report.json"),
                  playerLibrary=policy)
    if not ok:
        result["reason"] = final["reason"]
    return result


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    cli.add_argument("--case", nargs=3, action="append", metavar=("BUILD_JSON", "SHA256", "APP"), required=True)
    cli.add_argument("--candidate", nargs=2, action="append", metavar=("SIGNED_B", "MANIFEST_SHA256"), default=[])
    cli.add_argument("--require-player-library", action="store_true",
                     help="reject non-host CLR entry points and development control types in pack cases")
    cli.add_argument("--live", nargs=2, action="append", metavar=("CAPTURE_JSON", "SHA256"), default=[])
    cli.add_argument("--require-four", action="store_true")
    cli.add_argument("--dotnet", type=Path, required=True)
    cli.add_argument("--out", type=Path, required=True)
    try:
        result = audit(cli.parse_args())
        print(json.dumps(result), file=sys.stdout if result["ok"] else sys.stderr)
        if not result["ok"]:
            sys.exit(2)
    except (KeyError, IndexError, OSError, ValueError, TypeError, subprocess.TimeoutExpired) as exc:
        print(json.dumps(dict(ok=False, reason=str(exc)), ensure_ascii=False), file=sys.stderr)
        sys.exit(2)

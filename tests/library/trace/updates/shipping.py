"""Check installed update, fault and shipping profiles without launching a game.

Use the producer and application output roots and the output of updates/fixtures.py.
The linker MAP is build evidence. The separate source map belongs only to development.
"""

import argparse
import importlib.util
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys


def load_original():
    path = Path(__file__).resolve().parents[1] / "shipping.py"
    spec = importlib.util.spec_from_file_location("_nova_trace_original_shipping", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


base = load_original()
require = base.require
digest = base.digest
document = base.document
normalized = base.normalized
UPDATE_SYMBOLS = ("QueueUpdate", "CollectUpdate", "FieldExchange", "ExchangeProject")
PROJECT_HOOKS = ("CommandUpdate", "ObserveUpdate")
PROJECT_FIELDS = ("acceptedSession", "firstTexture", "hSiteCount", "siblingLease")
UPDATE_HEADERS = ("world_update.hpp", "world_update_bridge.hpp")
UPDATE_UNITS = ("game.cpp", "placement.cpp", "sprite.cpp", "observations.cpp", "proof.cpp")
COMMANDS = ("--trace", "--trace-read", "--update", "--update-read", "--trace-loss", "--play")
BRIDGE = ("NovaLocalBridge", "NovaReceive", "NovaReply")
LOSS = ("NovaPollRestore", "NovaRemoveListeners", "NovaRequestLoss")
SOURCE_PATHS = ("art/blade.png", "art/green.png", "prefabs/layout.json", "prefabs/preview.json",
                "prefabs/main.json")


def package_inputs(windows, tag):
    packages = base.package_inputs(windows, True)
    if tag == "fault":
        packages = {name.replace("/dev", "/fault"): files for name, files in packages.items()}
        packages["graphics/fault"].add("include/nova/graphics_test.hpp")
    for name, header in zip(("world", "resources"), UPDATE_HEADERS):
        files = packages.pop(name)
        files.add("include/nova/" + header)
        packages["updates/" + name] = files
    return packages


def config(prefix, name, **values):
    path = prefix / f"lib/cmake/{name}/{name}Config.cmake"
    lines = path.read_text(encoding="utf-8").replace('"', "").splitlines()
    for key, state in values.items():
        value = ("ON" if state else "OFF") if isinstance(state, bool) else state
        require(f"set({name}_{key} {value})" in lines, f"{prefix}: wrong {name}_{key}")


def installed_updates(root, windows, tool, enabled):
    proof = {}
    for package, library, methods in (("world", "world", ("FieldExchange",)),
                                      ("resources", "world_resources", ("QueueUpdate", "CollectUpdate"))):
        prefix = root / package
        config(prefix, "Nova" + package.title(), UPDATES=enabled)
        path = prefix / "lib" / base.archive(windows, library)
        names = base.symbols(tool, path, windows)
        proof[library] = [method for method in methods if method in names]
        require(proof[library] == (list(methods) if enabled else []), f"{path}: wrong update symbols")
    return proof


def compilation(root, windows, tag, receipt):
    build = root / ("build-" + tag)
    label = ("suite-" if windows else "") + tag

    def log(kind):
        path = root / "logs" / f"{label}-{kind}.log"
        require(digest(path) == receipt["logs"][path.name], f"log mismatch {path}")
        return path

    cc = document(build / "compile_commands.json")
    deps = root / f"{label}-includes.json" if windows else log("deps")
    units = document(deps) if windows else base.ninja_headers(deps)
    require(len(units) == len(cc) and {normalized(k) for k in units} == {normalized(u["file"]) for u in cc}
            and all(isinstance(v, list) and v for v in units.values()), f"{tag}: invalid header provenance")
    headers = {normalized(h) for files in units.values() for h in files}
    active = tag != "ship"
    sources = ["app.cpp", "frame.cpp", "hud.cpp", "scene.cpp", "io.cpp", "native.cpp" if windows else "browser.cpp"]
    if active:
        sources.extend(UPDATE_UNITS)
    require(sorted(Path(u["file"]).name for u in cc) == sorted(sources), f"{tag}: unexpected application units")
    origin = normalized(cc[0]["directory"])
    require(origin.endswith("/build-" + tag) and all(normalized(unit["directory"]) == origin for unit in cc),
            f"{tag}: mixed build roots")
    sdk = origin.rsplit("/", 1)[0] + "/sdk/"
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    flags = {"NOVA_SHIPPING": not active, "NOVA_GRAPHICS_TRACE": active, "NOVA_WORLD_UPDATES": active,
             "NOVA_GRAPHICS_TESTS": tag == "fault", "NOVA_TRACE_UPDATES": active}
    for key, enabled in flags.items():
        values = re.findall(rf"^{key}:\w+=(.*)$", cache, re.M)
        require(values == ["ON" if enabled else "OFF"], f"{tag}: wrong cache {key}")
    commands = log("commands").read_text(encoding="utf-8").strip()
    logged = commands.splitlines()[:-1]
    require(len(logged) == len(cc), f"{tag}: missing compile commands")
    for unit in cc:
        path = normalized(unit["file"])
        require(path.endswith("/updates/" + Path(path).name) == (Path(path).name in UPDATE_UNITS),
                f"{tag}: wrong source {path}")
        matches = [line for line in logged if path in normalized(line)]
        require(len(matches) == 1, f"{tag}: missing or duplicated command for {path}")
        for command in (unit["command"], matches[0]):
            definitions = re.findall(r"(?:^|\s)[-/]D(NOVA_\w+)(?:=(\S+))?", command)
            for key, enabled in flags.items():
                values = [v or "1" for k, v in definitions if k == key]
                expected = ["1"] if enabled else ["0"] if key == "NOVA_SHIPPING" else []
                require(values == expected, f"{tag}: wrong {key} for {path}")
    combined = normalized("\n".join([commands, *headers, *(u["command"] for u in cc)]))
    base.reject(combined, ("/engine/scene/", "/engine/asset/", "/engine/bridges/", "/engine/rendering/",
                           "/trace_internal.hpp", "/world_internal.hpp", "/graphics_internal.hpp", "/rhi.hpp"), tag)
    require(any(h.endswith("/updates/game.hpp") for h in headers) == active, f"{tag}: wrong game header")
    if not active:
        base.reject(combined, ("/sdk/updates/", "/updates/game.hpp", *UPDATE_HEADERS), tag)
    else:
        base.reject(combined, ("/sdk/world/", "/sdk/resources/", "/sdk/graphics/ship/",
                               "/sdk/trace/" + ("dev" if tag == "fault" else "fault") + "/",
                               "/sdk/graphics/" + ("dev" if tag == "fault" else "fault") + "/"), tag)
    return sdk, cache, headers, commands.splitlines()[-1], digest(deps), sorted(sources)


def update_links(root, windows, tag, receipt, manifest):
    sdk, cache, headers, command, deps, sources = compilation(root, windows, tag, receipt)
    linked = {}
    allowed = set()
    for prefix, files in package_inputs(windows, tag).items():
        actual = {p.removeprefix(prefix + "/") for p in manifest if p.startswith(prefix + "/")}
        require(actual == files, f"{prefix}: unexpected SDK layout {sorted(files ^ actual)}")
        name = "Nova" + prefix.removeprefix("updates/").split("/")[0].title()
        directories = re.findall(rf"^{name}_DIR:\w+=(.*)$", cache, re.M)
        location = f"{sdk}{prefix}/lib/cmake/{name}"
        require(len(directories) == 1 and normalized(directories[0]) == normalized(location),
                f"{tag}: wrong {name} location")
        for file in files:
            path = prefix + "/" + file
            if file.endswith(".hpp"):
                allowed.add(sdk + path)
            elif file.endswith((".lib", ".a")):
                linked[path] = manifest[path]
    used = {h for h in headers if "/include/nova/" in h}
    require(used == allowed, f"{tag}: SDK header mismatch {sorted(allowed ^ used)}")
    require(base.APP + (".exe" if windows else ".js") in command, f"{tag}: wrong final link target")
    base.check_archives(command, {sdk + path for path in linked})
    return {"sources": sources, "libraries": linked, "dependencyReport": deps,
            "headers": sorted(h.removeprefix(sdk) for h in used)}


def development(root, windows, tag, receipt, manifest, tool):
    result = update_links(root, windows, tag, receipt, manifest)
    fault = tag == "fault"
    graphics = root / "sdk/graphics" / tag
    trace = root / "sdk/trace" / tag
    config(graphics, "NovaGraphics", BACKEND="d3d12" if windows else "webgl2", SHIPPING=False, TRACE=True, TESTS=fault)
    config(trace, "NovaTrace", SHIPPING=False, TESTS=fault)
    gsymbols = base.symbols(tool, graphics / "lib" / base.archive(windows, "graphics"), windows)
    tsymbols = base.symbols(tool, trace / "lib" / base.archive(windows, "trace"), windows)
    require("DrawObserved" in gsymbols and all((k in gsymbols) == fault for k in base.FAULT[:3]),
            f"{tag}: wrong graphics symbols")
    build = root / ("build-" + tag)
    binary = build / (base.APP + (".exe" if windows else ".wasm"))
    link_map = binary.with_suffix(".map")
    data = binary.read_bytes()
    mapped = link_map.read_text(encoding="utf-8", errors="replace")
    for name in ("Start", "Exchange", "ExchangeProject", "Query", "Save", "Shutdown"):
        symbol = f"?{name}@trace@nova@@" if windows else f"nova::trace::{name}("
        require(symbol in tsymbols and symbol in mapped, f"{tag}: missing {name} in SDK or MAP")
    for name in ("graphics", "world", "resources", "world_resources", "trace", "runtime"):
        marker = f"nova_{name}:" if windows else f"libnova_{name}.a("
        require(marker in mapped, f"{tag}: missing MAP archive {marker}")
    for name in ("CreateRuntime", "DrawObserved", *UPDATE_SYMBOLS, *PROJECT_HOOKS):
        require(name in mapped, f"{tag}: missing MAP symbol {name}")
    fault_hooks = [name for name in ("LoseDevice", "RejectUpload") if name in mapped]
    require(fault_hooks == (["LoseDevice", "RejectUpload"] if fault else []),
            f"{tag}: wrong device-loss or upload controls")
    if not fault:
        base.reject(mapped, base.FAULT, tag)
    modes = [word for word in COMMANDS if (word + "\0").encode() in data]
    require(modes == list(COMMANDS[:5 if fault else 4]), f"{tag}: wrong launch modes {modes}")
    require(b"RHI.Copy" in data and b"project\0" in data, f"{tag}: missing project command or RHI diagnostics")
    for field in PROJECT_FIELDS:
        require((field + "\0").encode() in data, f"{tag}: missing project field {field}")
    files = receipt["apps" if windows else "applications"][tag]
    result.update(binary=digest(binary), map=digest(link_map), launchModes=modes,
                  linkedUpdates=list(UPDATE_SYMBOLS + PROJECT_HOOKS), projectFields=list(PROJECT_FIELDS),
                  drawObservedLinked=True, faultHooks=fault_hooks)
    if windows:
        require(data.startswith(b"MZ") and files == {"executable": result["binary"], "map": result["map"]},
                f"{tag}: PE or MAP receipt mismatch")
        api = base.output(tool, "/nologo", "/imports", "/exports", binary)
        controls = ["CancelSynchronousIo", "ReadFile", "WriteFile"]
        require(all(x in api for x in controls + ["D3D12SerializeRootSignature", "CreateDXGIFactory2"]),
                f"{tag}: missing PE imports")
        require(("RemoveLocal@test@graphics@nova" in mapped) == fault, f"{tag}: wrong reset entry")
        result["imports"] = sorted(re.findall(r"^\s*(\S+\.dll)\s*$", api, re.I | re.M))
    else:
        script = binary.with_suffix(".js")
        result.update(js=digest(script), exports=base.wasm_exports(data))
        require(files == {binary.name: result["binary"], script.name: result["js"]}
                and result["map"] == receipt["maps"][tag], f"{tag}: Web or MAP receipt mismatch")
        controls = ["novaReceive", "novaReply"]
        api = script.read_text(encoding="utf-8")
        require(all(c in api for c in controls) and "__main_argc_argv" in result["exports"],
                f"{tag}: missing Web control or main")
        for symbol in BRIDGE + LOSS:
            require(("__em_js__" + symbol in result["exports"]) == (symbol in BRIDGE or fault),
                    f"{tag}: wrong Web entry {symbol}")
    result["controls"] = controls
    return result


def shipping(root, windows, receipt, manifest, tool):
    compilation(root, windows, "ship", receipt)
    result = base.audit_application(tool, root, windows, "ship", receipt, manifest)
    build = root / "build-ship"
    files = [build / (base.APP + f) for f in ((".map", ".exe") if windows else (".map", ".js", ".wasm"))]
    files += [root / "sdk" / lib for lib in result["libraries"]]
    forbidden = (*UPDATE_SYMBOLS, *UPDATE_HEADERS, *PROJECT_HOOKS, *PROJECT_FIELDS, *LOSS,
                 "--update", "project\0", '"project":', "LoseDevice", *SOURCE_PATHS)
    for path in files:
        base.reject(path.read_bytes().decode("latin1"), forbidden, path)
    result.update(linkedUpdates=[], projectFields=[], faultHooks=[])
    return result


def source_map(folder, sample, delivery, hashes, inputs, project):
    sources = document(folder / "sources.json")
    require(delivery["sourceMap"] == {"file": "sources.json", "sha256": hashes["sources.json"]}
            and sources["buildId"] == delivery["buildId"]
            and sources["contentRevision"] == delivery["contentRevision"], f"{folder}: wrong source identity")
    assets = sources["assets"]
    catalog = document(folder / "catalog.json")
    expected = {"c300000000000012": "art/blade.png", "c300000000000021": "prefabs/main.json",
                "c300000000000022": "prefabs/preview.json"}
    if sample in ("P", "Q"):
        expected.update({"c300000000000013": "art/green.png", "c300000000000023": "prefabs/layout.json"})
    require(assets.keys() == expected.keys() == catalog["assets"].keys(), f"{folder}: wrong source assets")
    for guid, path in expected.items():
        row = assets[guid]
        declaration = path + ".meta" if path.endswith(".png") else path
        require(row["path"] == path and row["sha256"] == inputs[path]
                and row["declaredAt"] == declaration and row["declarationSha256"] == inputs[declaration],
                f"{folder}: wrong source or declaration {guid}")
    if sample in ("P", "Q"):
        root = "c300000000000023"
        refs = assets[root]["references"]
        textures = [r for r in refs if r["expectedType"] == "Texture"]
        parents = [(r["nodeLocalId"], r["target"]) for r in refs if r["expectedType"] == "Prefab"]
        texture, local = ("c300000000000012", "7") if sample == "P" else ("c300000000000013", "8")
        require(len(refs) == 3 and len(textures) == 1 and
                sorted(parents) == [(node, "c300000000000022") for node in ("10", "20")],
                f"{folder}: wrong prefab sites")
        ref = textures[0]
        require((ref["source"], ref["nodeLocalId"], ref["field"], ref["stableFieldId"], ref["target"], ref["localId"])
                == (root, "20", "nodes[1].image", "1", texture, local)
                and ref["original"] == {"guid": texture, "localId": local} and local in assets[texture]["localIds"],
                f"{folder}: wrong override mapping")
    for guid, row in assets.items():
        mapped = [{k: v for k, v in r.items() if k != "original"} for r in row["references"]]
        require(mapped == [e for e in catalog["graph"]["edges"] if e["source"] == guid],
                f"{folder}: mismatched catalog references {guid}")
        if row["references"]:
            authored = document(project / expected[guid])
            fields = {(node["localId"], f"nodes[{i}].{key}"): node[key]
                      for i, node in enumerate(authored["nodes"]) for key in ("image", "prefab") if key in node}
            reported = {(r["nodeLocalId"], r["field"]): r["original"] for r in row["references"]}
            require(authored["guid"] == guid and fields == reported and len(reported) == len(mapped),
                    f"{folder}: wrong authored field {guid}")


def content(root, target):
    summary = document(root / "summary.json")
    argv = document(root / "argv.json")
    inputs = document(root / "inputs.json")["hashes"]
    actual = {sample: base.inventory(root / "projects" / sample) for sample in "ABPQ"}
    require(actual == inputs == summary["inputs"], "project receipts differ")
    for a, b, changed in (("A", "B", "art/blade.png"), ("P", "Q", "prefabs/layout.json")):
        require(inputs[a].keys() == inputs[b].keys() and
                {k for k in inputs[a] if inputs[a][k] != inputs[b][k]} == {changed}, f"wrong {a}/{b} fixture delta")
    keys = {f"{mode}/{t}/{sample}" for t in ("windows", "web") for mode, cases in (("d", "ABPQ"), ("s", "A"))
            for sample in cases}
    files = base.inventory(root / "out")
    require(argv.keys() == keys == summary["byCase"].keys() and summary["cases"] == len(keys)
            and digest(root / "argv.json") == summary["argv"]
            and files == summary["files"] and {p.rsplit("/", 1)[0] for p in files} == keys,
            "unexpected fixture inventory or receipts")
    report = {}
    for key in sorted(keys):
        mode, platform, sample = key.split("/")
        if platform != target:
            continue
        folder = root / "out" / key
        dev = mode == "d"
        profile, abi = ("development", 1) if dev else ("shipping", 3)
        expected = {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"}
        if dev:
            expected.add("sources.json")
        hashes = base.inventory(folder)
        require(hashes.keys() == expected, f"{key}: unexpected content file set")
        data = document(folder / "delivery.json")
        receipt = summary["byCase"][key]
        require(receipt["delivery"] == hashes["delivery.json"] and receipt["sourceMap"] == hashes.get("sources.json")
                and receipt["buildId"] == data["buildId"] and receipt["revision"] == data["contentRevision"]
                and receipt["compatibility"] == data["compatibility"], f"{key}: wrong case receipt")
        require(argv[key] == [key, target, profile, str(abi), data["compatibility"], hashes["delivery.json"]]
                and (data["target"], data["profile"], data["abi"]) == (target, profile, abi)
                and data["catalog"] == {"file": "catalog.json", "sha256": hashes["catalog.json"]}
                and data["contentRevision"] == hashes["catalog.json"], f"{key}: wrong delivery identity")
        for group in ("startup", "onDemand"):
            pack = group + ".pack"
            require(data["packs"][group] == {"file": pack, "size": (folder / pack).stat().st_size,
                                            "sha256": hashes[pack]}, f"{key}: wrong {group} pack")
        if dev:
            source_map(folder, sample, data, hashes, inputs[sample], root / "projects" / sample)
        else:
            require("sourceMap" not in data, f"{key}: unexpected source map")
            for file in expected:
                base.reject((folder / file).read_bytes().decode("latin1"),
                            ("sources.json", "sourceMap", *SOURCE_PATHS), key)
        report[key] = hashes
    for pair in ("AB", "PQ"):
        a, b = (report[f"d/{target}/{sample}"] for sample in pair)
        require(a["catalog.json"] != b["catalog.json"] and a["sources.json"] != b["sources.json"],
                f"{target}: missing change {pair}")
    return report


def audit(args, tool):
    windows = args.target == "windows"
    _, produced = base.read_sdk(args.sdk, windows)
    receipt, installed = base.read_sdk(args.apps, windows)
    require(produced == installed, "consumer SDK differs from producer")
    root = args.apps / "sdk"
    profiles = {"ordinary": installed_updates(root, windows, tool, False),
                "updates": installed_updates(root / "updates", windows, tool, True)}
    results = {"ship": shipping(args.apps, windows, receipt, installed, tool)}
    for tag in ("dev", "fault"):
        results[tag] = development(args.apps, windows, tag, receipt, installed, tool)
    require(len({result["binary"] for result in results.values()}) == 3, "builds share an application")
    return {"target": args.target, "executed": False, "sdk": receipt["sdk"], "applications": results,
            "applicationReceipt": digest(args.apps / ("summary.json" if windows else "results.json")),
            "fixtures": digest(args.fixtures / "summary.json"), "content": content(args.fixtures, args.target),
            "installed": profiles, "tool": str(tool), "toolSha256": digest(tool),
            "script": digest(Path(__file__)), "originalScript": digest(Path(base.__file__))}


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--target", required=True, choices=("windows", "web"))
    parser.add_argument("--sdk", type=Path, required=True, help="producer output containing sdk/ and sdk.json")
    parser.add_argument("--apps", type=Path, required=True, help="consumer output containing all three profiles")
    parser.add_argument("--fixtures", type=Path, required=True, help="output of updates/fixtures.py")
    parser.add_argument("--tool", help="dumpbin for Windows, llvm-nm for Web (defaults to PATH)")
    parser.add_argument("--out", type=Path, required=True, help="new external directory")
    args = parser.parse_args()
    tool = shutil.which(args.tool or ("dumpbin" if args.target == "windows" else "llvm-nm"))
    if not tool:
        parser.error("pass --tool with the path to dumpbin or llvm-nm")
    destination = args.out.resolve()
    inputs = (Path(__file__).resolve().parents[4], args.sdk.resolve(), args.apps.resolve(), args.fixtures.resolve())
    if not args.out.is_absolute() or destination.exists() or any(destination.is_relative_to(p) for p in inputs):
        parser.error("--out must be a fresh absolute directory outside the checkout and inputs")
    try:
        result = audit(args, Path(tool).resolve())
        destination.mkdir(parents=True)
        report = destination / "isolation.json"
        report.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(f"offline_isolation=ok {report} {digest(report)}")
    except (OSError, ValueError, TypeError, KeyError, IndexError, subprocess.SubprocessError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()

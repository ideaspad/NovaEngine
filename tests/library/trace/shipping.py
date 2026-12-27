"""Offline dev/ship contrast for the V07 consumer. Never launches either application.

Pass the output roots of the SDK producer, the application builder and fixtures.py.
The linker MAP is build evidence. sources.json is a separate development-only payload.
"""

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys


APP = "nova_trace_app"
FAULT = ("QuarantineForStop", "RejectUpload", "RemoveLocal", "graphics_test.hpp")
TRACE = ("DrawObserved", "nova::trace::", "@trace@nova@@", "nova_trace:", "libnova_trace.a",
         "nova_trace.lib", "graphics_trace.hpp", "trace_session.hpp", "/nova/trace.hpp")
DEBUG = ("RHI.Copy", "surface is lost", "GetOrCreateWithForcedKeyForTest", "OutputDebugString",
         "novaReceive", "novaReply", "CancelSynchronousIo", "NovaLocalBridge", "NovaReceive", "NovaReply")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def document(path):
    def unique(pairs):
        parsed = dict(pairs)
        require(len(parsed) == len(pairs), f"duplicate key in {path}")
        return parsed

    return json.loads(path.read_text(encoding="utf-8-sig"), object_pairs_hook=unique)


def inventory(root):
    require(root.is_dir(), f"missing directory {root}")
    entries = {}
    for path in root.rglob("*"):
        require(not path.is_symlink() and path.resolve() == path.absolute(), f"linked input {path}")
        if not path.is_dir():
            require(path.is_file(), f"invalid input {path}")
            entries[path.relative_to(root).as_posix()] = digest(path)
    return entries


def read_sdk(root, windows):
    receipt = document(root / ("summary.json" if windows else "results.json"))
    require(receipt["mode"] == ("D3D12" if windows else "WebGL2"), f"{root}: backend mismatch")
    manifest = root / "sdk.json"
    require(receipt["sdk"] == digest(manifest), f"{root}: sdk.json receipt mismatch")
    expected = document(manifest)
    actual = inventory(root / "sdk")
    require(expected == actual and actual, f"{root}: SDK file set or digest mismatch")
    require(not any(p.lower().startswith("trace/ship/") for p in actual),
            f"{root}: unexpected shipping Trace package")
    return receipt, actual


def reject(text, markers, label):
    for marker in markers:
        require(marker not in text, f"{label}: unexpected {marker}")


def output(tool, *args):
    process = subprocess.run([tool, *args], capture_output=True, timeout=90, check=True)
    require(process.stdout, f"empty tool output for {args[-1]}")
    return process.stdout.decode("utf-8", errors="replace")


def archive(windows, name):
    return f"nova_{name}.lib" if windows else f"libnova_{name}.a"


def symbols(tool, path, windows):
    flags = ("/nologo", "/linkermember:1") if windows else ("--demangle", "--defined-only")
    return output(tool, *flags, path)


def graphics(tool, prefix, windows, dev):
    config = prefix / "lib/cmake/NovaGraphics/NovaGraphicsConfig.cmake"
    lines = config.read_text(encoding="utf-8").replace('"', "").splitlines()
    backend = "d3d12" if windows else "webgl2"
    shipping = "OFF" if dev else "ON"
    require(f"set(NovaGraphics_BACKEND {backend})" in lines and
            f"set(NovaGraphics_SHIPPING {shipping})" in lines and
            "set(NovaGraphics_TESTS OFF)" in lines, f"{prefix}: wrong graphics configuration")
    path = prefix / "lib" / archive(windows, "graphics")
    names = symbols(tool, path, windows)
    require(("?Open@graphics@nova" if windows else "nova::graphics::Open(") in names,
            f"{prefix}: missing Graphics entry")
    require(("GetOrCreateWithForcedKeyForTest" in names) == dev, f"{prefix}: wrong RHI profile")
    reject(names, FAULT, prefix)
    if not dev:
        reject(names + path.read_bytes().decode("latin1"), TRACE + DEBUG, prefix)
    return names


def ninja_headers(path):
    # One current Ninja dependency record per object, including the source itself.
    units = {}
    for block in re.split(r"\n\s*\n", path.read_text(encoding="utf-8-sig").strip()):
        first, *files = block.splitlines()
        entry = re.fullmatch(r".*\.cpp\.o: #deps (\d+), .* \(VALID\)", first)
        require(entry and len(files) == int(entry[1]) and files, f"{path}: invalid record {first}")
        source, *headers = [s.strip() for s in files]
        require(source.endswith(".cpp") and source not in units, f"{path}: duplicate/invalid unit {source}")
        units[source] = headers
    return units


def normalized(value):
    return str(value).replace("\\", "/").lower()


def dependencies(root, windows, tag, receipt):
    build = root / ("build-" + tag)
    cc = document(build / "compile_commands.json")
    label = ("suite-" if windows else "") + tag

    def log(kind):
        path = root / "logs" / f"{label}-{kind}.log"
        require(digest(path) == receipt["logs"][path.name], f"log mismatch {path}")
        return path

    commands = log("commands").read_text(encoding="utf-8").replace("\\", "/")
    units = document(root / f"{label}-includes.json") if windows else ninja_headers(log("deps"))
    sources = {normalized(x["file"]) for x in cc}
    require(cc and len(cc) == len(sources) == len(units) and sources == {normalized(x) for x in units},
            f"{label}: compile units and dependency report differ")
    require(all(isinstance(headers, list) and headers for headers in units.values()),
            f"{label}: missing dependencies")
    headers = {normalized(h) for files in units.values() for h in files}
    dev = tag == "dev"
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    require(re.search(r"^NOVA_SHIPPING:\w+=" + ("OFF" if dev else "ON") + "$", cache, re.M),
            f"{label}: invalid NOVA_SHIPPING")
    # Evidence may have moved since the build. The compile database records a single SDK origin.
    origin = normalized(cc[0]["directory"])
    require(origin.endswith("/build-" + tag) and all(normalized(x["directory"]) == origin for x in cc),
            f"{label}: mixed build roots")
    sdk = origin.rsplit("/", 1)[0] + "/sdk/"
    combined = normalized("\n".join([commands, *headers, *(x["command"] for x in cc)]))
    reject(combined, ("/graphics_internal.hpp", "/texture_port.hpp", "/rhi.hpp", "/trace_internal.hpp",
                      "/graphics/fault/", "/trace/fault/", "graphics_test.hpp", "/engine/bridges/",
                      "/engine/rendering/", "/graphics/" + ("ship" if dev else "dev") + "/"), label)
    if not dev:
        reject(combined, ("/sdk/trace/", "nova_trace.lib", "libnova_trace.a", "graphics_trace.hpp",
                          "/nova/trace.hpp", "trace_session.hpp", "nova_graphics_trace=1"), label)
    require(sdk + f"graphics/{tag}/include/nova/graphics.hpp" in headers, f"{label}: wrong Graphics headers")
    return sdk, headers, commands, cache, cc


def wasm_exports(data):
    """Read export names directly, even when no object-file symbol table survives."""
    require(data[:8] == b"\x00asm\x01\x00\x00\x00", "expected wasm v1")
    cursor = 8

    def take(size):
        nonlocal cursor
        cursor += size
        require(cursor <= len(data), "truncated wasm section")
        return data[cursor - size:cursor]

    def u32():
        value = 0
        for shift in range(0, 35, 7):
            byte = take(1)[0]
            value |= (byte & 127) << shift
            if byte < 128 and value < 2**32:
                return value
        raise ValueError("invalid wasm u32")

    exports = {}
    while cursor < len(data):
        section = take(1)[0]
        size = u32()
        if section != 7:
            take(size)
            continue
        require(not exports, "repeated wasm exports")
        end = cursor + size
        for _ in range(u32()):
            name = take(u32()).decode("utf-8")
            require(name not in exports, "duplicate wasm export")
            exports[name] = [take(1)[0], u32()]
        require(cursor == end and exports, "invalid wasm export section")
    require(any(kind == 0 for kind, _ in exports.values()), "wasm exports no functions")
    return exports


def check_app(tool, build, windows, tag, files, name):
    dev = tag == "dev"
    link_map = build / (name + ".map")
    binary = build / (name + (".exe" if windows else ".wasm"))
    data = binary.read_bytes()
    mapped = link_map.read_text(encoding="utf-8", errors="replace")
    entry = "?Open@graphics@nova" if windows else "nova::graphics::Open("
    require(entry in mapped and "CreateRuntime" in mapped, f"{tag}: missing linked engine entries")
    require((b"RHI.Copy" in data) == dev, f"{tag}: wrong binary RHI profile")
    evidence = {"map": digest(link_map), "binary": digest(binary)}
    if windows:
        require(data[:2] == b"MZ", f"{binary}: expected PE")
        api = output(tool, "/nologo", "/imports", "/exports", binary)
        # The runtime resolves D3D12CreateDevice dynamically.
        require("D3D12SerializeRootSignature" in api and "CreateDXGIFactory2" in api,
                f"{tag}: missing D3D12 imports")
        evidence["imports"] = sorted(re.findall(r"^\s*(\S+\.dll)\s*$", api, re.I | re.M))
        require(evidence["imports"], f"{tag}: missing PE import directory")
        require(files["executable"] == evidence["binary"], f"{tag}: PE receipt mismatch")
    else:
        script = binary.with_suffix(".js")
        api = script.read_text(encoding="utf-8")
        evidence["exports"] = wasm_exports(data)
        evidence["js"] = digest(script)
        require(files[binary.name] == evidence["binary"] and files[script.name] == evidence["js"],
                f"{tag}: Web receipt mismatch")
    reject(mapped, FAULT, link_map)
    if not dev:
        reject(mapped + "\n" + api + "\n" + data.decode("latin1"), TRACE + DEBUG + FAULT, binary)
    return evidence, mapped, api, data


def package_inputs(windows, dev):
    packages = {"graphics": ("graphics/dev" if dev else "graphics/ship",
                              ["graphics", "graphics_trace"] if dev else ["graphics"]),
                "runtime": ("runtime", ["runtime", "frame"]),
                "resources": ("resources", ["resources", "resources_change", "world_resources_bridge"]),
                "world": ("world", ["world", "world_draw", "world_prefab", "world_resources"])}
    if dev:
        packages["trace"] = ("trace/dev", ["trace", "trace_session"])
    inputs = {}
    for name, (prefix, headers) in packages.items():
        config = f"lib/cmake/Nova{name.title()}/Nova{name.title()}"
        files = {f"include/nova/{header}.hpp" for header in headers}
        files.add("lib/" + archive(windows, name))
        files.update(config + suffix + ".cmake" for suffix in ("Config", "ConfigVersion", "Targets", "Targets-release"))
        if name == "resources":
            files.add("lib/" + archive(windows, "world_resources"))
            files.update(f"lib/cmake/NovaResources/NovaWorldResourcesTargets{variant}.cmake"
                         for variant in ("", "-release"))
        inputs[prefix] = files
    return inputs


def check_archives(command, expected):
    # Remove every occurrence of each selected absolute path. A second, foreign
    # archive can inject code even when all the expected paths are also present.
    rest = normalized(command)
    for path in sorted(expected):
        token = re.escape(normalized(path))
        rest, count = re.subn(rf'''(?<!\S)(?:{token}|"{token}"|'{token}')(?=\s|$)''', " ", rest)
        require(count, f"missing final link input {path}")
    rest = re.sub(r"(?<!\S)/implib:nova_\w+\.lib(?=\s|$)", " ", rest)
    unexpected = re.search(r"(?<!\w)(?:lib)?nova_\w+\.(?:a|lib)\b", rest)
    if unexpected:
        raise ValueError(f"unselected Nova archive {unexpected[0]}")
    require(not re.search(r'''(?:^|\s)["']?(?:@|-l(?:nova_|:libnova_)|/defaultlib:nova_)''', rest),
            "indirect linker input cannot be verified")


def check_links(root, windows, tag, receipt, manifest):
    dev = tag == "dev"
    sdk, headers, commands, cache, cc = dependencies(root, windows, tag, receipt)
    expected = package_inputs(windows, dev)
    linked = {}
    for prefix, files in expected.items():
        actual = {p.removeprefix(prefix + "/") for p in manifest if p.startswith(prefix + "/")}
        require(actual == files, f"{prefix}: unexpected SDK layout {sorted(files ^ actual)}")
        name = "Nova" + prefix.split("/")[0].title()
        config = f"{sdk}{prefix}/lib/cmake/{name}"
        locations = re.findall(rf"^{name}_DIR:\w+=(.*)$", cache, re.M)
        require(len(locations) == 1 and normalized(locations[0]) == normalized(config),
                f"{tag}: wrong {name} location")
        for file in files:
            if file.endswith((".lib", ".a")):
                path = prefix + "/" + file
                linked[path] = manifest[path]
    command = commands.rstrip().splitlines()[-1]
    require(APP + (".exe" if windows else ".js") in command, f"{tag}: wrong final link target")
    check_archives(command, {sdk + path for path in linked})
    require(("NovaTrace_DIR:" in cache) == dev, f"{tag}: wrong Trace package selection")
    allowed = {sdk + prefix + "/" + file for prefix, files in expected.items()
               for file in files if file.endswith(".hpp")}
    leaked = {h for h in headers if "/include/nova/" in h} - allowed
    require(not leaked, f"{tag}: foreign SDK headers {sorted(leaked)}")
    for name in ("trace.hpp", "trace_session.hpp", "graphics_trace.hpp"):
        package = "graphics" if name.startswith("graphics") else "trace"
        require((sdk + f"{package}/dev/include/nova/{name}" in headers) == dev, f"{tag}: wrong {name}")
    sources = sorted(Path(unit["file"]).name for unit in cc)
    require(sources == sorted(["native.cpp" if windows else "browser.cpp", "io.cpp", "app.cpp",
                               "frame.cpp", "scene.cpp", "hud.cpp"]), f"{tag}: unexpected sources {sources}")
    expected_flags = [f"NOVA_SHIPPING={int(not dev)}"]
    if dev:
        expected_flags.append("NOVA_GRAPHICS_TRACE=1")
    for unit in cc:
        flags = re.findall(r"(?:^|\s)[-/]D(NOVA_(?:SHIPPING|GRAPHICS_TRACE|GRAPHICS_TESTS)(?:=\S+)?)\b",
                           unit["command"])
        require(sorted(flags) == sorted(expected_flags), f"{tag}: wrong flags {unit['file']}")
    record = root / (f"suite-{tag}-includes.json" if windows else f"logs/{tag}-deps.log")
    return {"sources": sources, "libraries": linked, "dependencyReport": digest(record),
            "headers": sorted(h.removeprefix(sdk) for h in headers if h.startswith(sdk))}


def audit_application(tool, root, windows, tag, receipt, manifest):
    dev = tag == "dev"
    build = root / ("build-" + tag)
    graph = check_links(root, windows, tag, receipt, manifest)
    files = receipt["apps" if windows else "applications"][tag]
    names = {"map", "executable"} if windows else {APP + ".js", APP + ".wasm"}
    require(files.keys() == names, f"{tag}: unexpected application manifest entries")
    evidence, mapped, api, binary = check_app(tool, build, windows, tag, files, APP)
    require(evidence["map"] == (files["map"] if windows else receipt["maps"][tag]),
            f"{tag}: MAP receipt mismatch")
    prefix = root / "sdk/graphics" / tag
    names = graphics(tool, prefix, windows, dev)
    config = (prefix / "lib/cmake/NovaGraphics/NovaGraphicsConfig.cmake").read_text(encoding="utf-8")
    require("set(NovaGraphics_TRACE " + ("ON)" if dev else "OFF)") in config.replace('"', "").splitlines(),
            f"{tag}: wrong Graphics trace setting")
    require(("DrawObserved" in names) == dev and ("DrawObserved" in mapped) == dev,
            f"{tag}: DrawObserved linkage mismatch")
    for archive_name in ("graphics", "world_resources", "resources", "world", "runtime", "trace"):
        marker = f"nova_{archive_name}:" if windows else f"libnova_{archive_name}.a("
        require((marker in mapped) == (dev or archive_name != "trace"), f"{tag}: MAP mismatch {marker}")
    modes = [arg for arg in ("--trace", "--trace-read", "--trace-loss", "--play")
             if (arg + "\0").encode("ascii") in binary]
    require(modes == (["--trace", "--trace-read"] if dev else ["--play"]),
            f"{tag}: wrong launch modes {modes}")
    if dev:
        path = root / "sdk/trace/dev/lib" / archive(windows, "trace")
        config = path.parent / "cmake/NovaTrace/NovaTraceConfig.cmake"
        lines = config.read_text(encoding="utf-8").replace('"', "").splitlines()
        require({"set(NovaTrace_TESTS OFF)", "set(NovaTrace_SHIPPING OFF)"}.issubset(lines),
                "wrong development Trace profile")
        installed = symbols(tool, path, windows)
        for method in ("Start", "Exchange", "Query", "Save", "Shutdown"):
            symbol = f"?{method}@trace@nova@@" if windows else f"nova::trace::{method}("
            require(symbol in installed and symbol in mapped, f"{tag}: missing {method} in SDK or MAP")
    else:
        reject(binary.decode("latin1"), ("--trace", "art/blade.png", "art/weapons/b.png"), tag)
        for path in graph["libraries"]:
            reject((root / "sdk" / path).read_bytes().decode("latin1"), TRACE + DEBUG + FAULT, path)
        for name in ("sources.json", APP + ".js.map", APP + ".wasm.map", APP + ".debug.wasm"):
            require(not (build / name).exists(), f"{tag}: unexpected development file {name}")
    controls = ("CancelSynchronousIo",) if windows else ("novaReceive", "novaReply")
    for marker in controls:
        require((marker in api) == dev, f"{tag}: platform control mismatch {marker}")
    if windows and dev:
        require("ReadFile" in api and "WriteFile" in api, "missing host pipe imports")
    if not windows:
        require("__main_argc_argv" in evidence["exports"], f"{tag}: missing game entry")
        for marker in ("__em_js__NovaLocalBridge", "__em_js__NovaReceive", "__em_js__NovaReply"):
            require((marker in evidence["exports"]) == dev, f"{tag}: wrong wasm export {marker}")
    evidence.update(graph, launchModes=modes, controls=list(controls) if dev else [],
                    drawObservedLinked="DrawObserved" in mapped)
    return evidence


def check_content(root, target):
    summary = document(root / "summary.json")
    argv = document(root / "argv.json")
    require(digest(root / "argv.json") == summary["argv"] and inventory(root / "out") == summary["files"],
            "fixture manifest or file mismatch")
    report = {}
    for mode, profile, abi in (("d", "development", 1), ("s", "shipping", 3)):
        dev = mode == "d"
        expected = {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"}
        if dev:
            expected.add("sources.json")
        for sample, texture in (("A", "art/blade.png"), ("M", "art/weapons/b.png")):
            key = f"{mode}/{target}/{sample}"
            folder = root / "out" / key
            hashes = inventory(folder)
            require(hashes.keys() == expected, f"{key}: unexpected content file set")
            data = document(folder / "delivery.json")
            require(argv[key] == [key, target, profile, str(abi), data["compatibility"], hashes["delivery.json"]]
                    and (data["target"], data["profile"], data["abi"]) == (target, profile, abi)
                    and data["contentRevision"] == data["catalog"]["sha256"] == hashes["catalog.json"],
                    f"{key}: wrong target, ABI or content identity")
            for group in ("startup", "onDemand"):
                pack = group + ".pack"
                require(data["packs"][group] == {"file": pack, "size": (folder / pack).stat().st_size,
                                                "sha256": hashes[pack]}, f"{key}: pack mismatch {group}")
            if dev:
                sources = document(folder / "sources.json")
                require(data["sourceMap"] == {"file": "sources.json", "sha256": hashes["sources.json"]}
                        and sources["buildId"] == data["buildId"]
                        and sources["contentRevision"] == data["contentRevision"]
                        and sources["assets"]["c300000000000012"]["path"] == texture,
                        f"{key}: wrong development sources")
            else:
                require("sourceMap" not in data, f"{key}: shipping source map")
                for file in expected:
                    reject((folder / file).read_bytes().decode("latin1"),
                           ("sources.json", "sourceMap", "art/blade.png", "art/weapons/b.png"), key)
            report[key] = hashes
        a, moved = (report[f"{mode}/{target}/{sample}"] for sample in ("A", "M"))
        changes = {name for name in a if a[name] != moved[name]}
        require(changes == ({"sources.json", "delivery.json"} if dev else set()),
                f"{profile}: move changed {changes}")
    return report


def audit(args, tool):
    windows = args.target == "windows"
    _, produced = read_sdk(args.sdk, windows)
    receipt, installed = read_sdk(args.apps, windows)
    require(produced == installed, "consumer SDK differs from producer")
    results = {tag: audit_application(tool, args.apps, windows, tag, receipt, installed)
               for tag in ("dev", "ship")}
    require(results["dev"]["sources"] == results["ship"]["sources"] and
            results["dev"]["binary"] != results["ship"]["binary"], "wrong dev/ship contrast")
    content = check_content(args.fixtures, args.target)
    return {"target": args.target, "executed": False, "sdk": receipt["sdk"], "applications": results,
            "applicationReceipt": digest(args.apps / ("summary.json" if windows else "results.json")),
            "fixtures": digest(args.fixtures / "summary.json"),
            "content": content, "tool": str(tool), "toolSha256": digest(tool), "script": digest(Path(__file__))}


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--target", required=True, choices=("windows", "web"))
    parser.add_argument("--sdk", type=Path, required=True, help="producer output containing sdk/ and sdk.json")
    parser.add_argument("--apps", type=Path, required=True, help="consumer output containing build-dev and build-ship")
    parser.add_argument("--fixtures", type=Path, required=True, help="output of fixtures.py")
    parser.add_argument("--tool", help="dumpbin for Windows, llvm-nm for Web (defaults to PATH)")
    parser.add_argument("--out", type=Path, required=True, help="new external directory")
    args = parser.parse_args()
    tool = shutil.which(args.tool or ("dumpbin" if args.target == "windows" else "llvm-nm"))
    if not tool:
        parser.error("pass --tool with the path to dumpbin or llvm-nm")
    destination = args.out.resolve()
    inputs = (Path(__file__).resolve().parents[3], args.sdk.resolve(), args.apps.resolve(), args.fixtures.resolve())
    if not args.out.is_absolute() or destination.exists() or any(destination.is_relative_to(p) for p in inputs):
        parser.error("--out must be a fresh absolute directory outside the checkout and inputs")
    try:
        result = audit(args, Path(tool).resolve())
        destination.mkdir(parents=True)
        report = destination / "isolation.json"
        report.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    except (OSError, ValueError, TypeError, KeyError, IndexError, subprocess.SubprocessError) as exc:
        parser.error(str(exc))
    print("offline_isolation=ok", report, digest(report))


if __name__ == "__main__":
    main()

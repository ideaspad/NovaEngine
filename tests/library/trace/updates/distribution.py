"""Audit a staged V07-A sample against a pinned updates/shipping.py isolation.json.

Read-only. No commands from logs are run. No game, device or network is used.
This supplements the build checks, and does not accept a platform release.
"""
import argparse
import ast
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import shlex
import stat


APP = "nova_trace_app"
ARTIFACTS = {"windows": {APP + ".exe": "binary"},
             "web": {APP + ".wasm": "binary", APP + ".js": "js"}}
SYSTEM_LIBS = {"user32.lib", "d3d12.lib", "dxgi.lib", "kernel32.lib", "gdi32.lib",
               "winspool.lib", "shell32.lib", "ole32.lib", "oleaut32.lib", "uuid.lib",
               "comdlg32.lib", "advapi32.lib"}
HOOKS = ("DrawObserved", "QueueUpdate", "CollectUpdate", "ExchangeProject",
         "FieldExchange", "CommandUpdate", "ObserveUpdate")
BRIDGES = {"windows": ("CancelSynchronousIo",),
           "web": ("NovaReceive", "NovaReply", "NovaLocalBridge")}
FORBIDDEN = (*HOOKS, *BRIDGES["windows"], *BRIDGES["web"], "nova::trace::", "@trace@nova@@",
             "RejectUpload", "RemoveLocal", "QuarantineForStop", "--trace", "--update",
             "world_update.hpp", "graphics_trace.hpp", "graphics_test.hpp",
             "world_update_bridge.hpp", "trace_session.hpp", "halo_dev.hpp")


def require(value, message):
    if not value:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def regular(path, directory=False):
    info = path.lstat()
    check = stat.S_ISDIR if directory else stat.S_ISREG
    require(check(info.st_mode) and not getattr(info, "st_file_attributes", 0) & 0x400
            and path.absolute() == path.resolve(strict=True), f"linked or invalid input {path}")


def read(path, pin=None):
    regular(path)
    data = path.read_bytes()
    require(pin is None or sha(data) == pin, f"digest mismatch {path}")
    return data


def parse(raw):
    def unique(pairs):
        obj = dict(pairs)
        require(len(obj) == len(pairs), "duplicate JSON key")
        return obj

    def invalid(value):
        raise ValueError(f"invalid JSON number {value}")

    return json.loads(raw.decode("utf-8-sig"), object_pairs_hook=unique, parse_constant=invalid)


def tree(folder):
    """No traversal through symlinks or Windows junctions, including empty directories."""
    result = {}

    def walk(here):
        regular(here, directory=True)
        for child in here.iterdir():
            if child.is_dir():
                walk(child)
            else:
                result[child.relative_to(folder).as_posix()] = sha(read(child))
    walk(folder)
    return result


def reject_controls(data, label):
    # A shared delivery reader knows the literal "sources.json". Its presence in the
    # executable is distinct from actually delivering a source map or control entry.
    lower = data.lower()
    for name in FORBIDDEN:
        for encoding in ("ascii", "utf-16le"):
            require(name.lower().encode(encoding) not in lower, f"{label}: development marker {name}")


def source_pair(root, receipt, windows, manifest):
    inputs = parse(read(root / "inputs.json", receipt["inputs"]))
    require(inputs["manifest"] == receipt["sdk"] and inputs["sdk"] == manifest,
            "input SDK differs from installation")

    def sources(name, folder):
        expected = parse(read(root / (name + ".json"), receipt[name])) if windows else inputs[name]
        actual = tree(root / folder)
        require(actual and actual == expected, f"{folder} source snapshot differs from receipt")
        return actual

    dev = sources("application", "app" if windows else "project")
    ship = sources("shipping", "shipping")
    shared = {p: h for p, h in dev.items() if not p.startswith("tests/library/trace/updates/")}
    require(ship == shared and len(dev) > len(shared), "different dev/ship source or update unit in ship")
    return {"dev": dev, "ship": ship}


def link_inputs(command, windows, expected_libraries, expected_objects):
    # V07 CMake/Ninja emits one cmd.exe wrapper, not a general shell program.
    text = command.replace("\\", "/").lower()
    if '/c "cd . && ' in text:
        text = text.split('/c "cd . && ', 1)[1]
        require(text.endswith(' && cd ."'), "unexpected linker wrapper")
        text = text.removesuffix(' && cd ."')
    args = shlex.split(text)
    libraries, objects = [], []
    for arg in args:
        if windows and arg == "/implib:nova_trace_app.lib":
            continue
        require(not ("@" in arg or arg.startswith(("-l", "/defaultlib:", "/wholearchive:",
                    "-xlinker", "-fplugin", "/linkrepro:", "/libpath:")) or
                    (arg.startswith("-wl,") and arg != "-wl,-map=nova_trace_app.map")),
                f"unresolved link input {arg}")
        if arg.endswith((".lib", ".a", ".dll", ".bc", ".so")):
            if not (windows and arg in SYSTEM_LIBS):
                libraries.append(arg)
        elif arg.endswith((".o", ".obj")):
            objects.append(arg)
    require(Counter(libraries) == Counter(expected_libraries), "unexpected linked library")
    require(Counter(objects) == Counter(expected_objects), "unexpected linked object")


def object_path(output, origin):
    # CMake can record either a path relative to the compilation directory or
    # the equivalent absolute path. Compare both against Ninja's link inputs.
    relative = output.replace("\\", "/").lower().removeprefix(origin + "/")
    require(relative.endswith((".obj", ".o")) and ":" not in relative
            and all(part not in ("", ".", "..") for part in relative.split("/")),
            "bad compilation output")
    return relative


def profile(root, receipt, proof, manifest, sources, target, tag):
    windows = target == "windows"
    ship = tag == "ship"
    sub = "shipping" if ship else ("app" if windows else "project")
    build = root / ("build-" + tag)
    evidence = proof["applications"][tag]
    commands = parse(read(build / "compile_commands.json"))
    origin = commands[0]["directory"].replace("\\", "/").lower()
    require(origin.endswith("/build-" + tag), "wrong build directory")
    base = origin.rsplit("/", 1)[0]
    src = {f"{base}/{sub}/{p.lower()}" for p in sources if p.endswith(".cpp")}
    objects = []
    got = set()
    for unit in commands:
        name = unit["file"].replace("\\", "/").lower()
        require(unit["directory"].replace("\\", "/").lower() == origin and
                name not in got and name in unit["command"].replace("\\", "/").lower(),
                "bad compilation provenance")
        got.add(name)
        objects.append(object_path(unit["output"], origin))
    require(got == src and len(set(objects)) == len(objects), "wrong compiled source set")
    log = ("suite-" if windows else "") + tag + "-commands.log"
    lines = read(root / "logs" / log, receipt["logs"][log]).decode("utf-8-sig").splitlines()
    require(len(lines) == len(commands) + 1, "missing compiler or linker command")
    libs = evidence["libraries"]
    link_inputs(lines[-1], windows, [base + "/sdk/" + p.lower() for p in libs], objects)
    for name, pin in libs.items():
        require(name in manifest and manifest[name] == pin,
                f"unselected SDK file {name}")
        if ship:
            reject_controls(read(root / "sdk" / name, pin), name)
    files = {name: evidence[key] for name, key in ARTIFACTS[target].items()}
    bodies = {name: read(build / name, pin) for name, pin in files.items()}
    mapped = read(build / (APP + ".map"), evidence["map"])
    if ship:
        for name, data in bodies.items():
            reject_controls(data, name)
        reject_controls(mapped, "shipping MAP")
        require(b"--play\0" in bodies[APP + (".exe" if windows else ".wasm")], "missing play mode")
    else:
        require(all(h.encode() in mapped for h in HOOKS), "missing development MAP control")
        data = bodies[APP + (".exe" if windows else ".js")]
        require(all(name.encode() in data for name in BRIDGES[target]), "missing development controls")
    return {"files": files, "compiled": len(got), "libraries": libs, "map": evidence["map"],
            "linkCommand": sha(lines[-1].encode()), "sources": sources}


def check_web(stage, runner, files, content, argv):
    source = read(runner)
    # Treat the trusted runner as text. Never import or start its browser code.
    pages = [ast.literal_eval(n.value) for n in ast.parse(source).body if isinstance(n, ast.Assign)
             and any(isinstance(k, ast.Name) and k.id == "PAGE" for k in n.targets)]
    require(len(pages) == 1 and pages[0].count("/*CONTROL*/") == 1, "missing PAGE control slot")
    page = read(stage / "index.html")
    expected = pages[0].replace("/*CONTROL*/", "").encode()
    require(page in (expected, expected.replace(b"\n", b"\r\n")), "different Web page or control")
    plan = read(stage / "plan.json")
    require(parse(plan) == {"artifacts": files, "files": content, "argv": argv}, "different Web plan")
    return {"index.html": sha(page), "plan.json": sha(plan)}


def check_content(folder, names, mapping):
    # Public keys and dependency fields in catalog.json are runtime data. Check the
    # authored paths from the paired dev map, even after JSON or slash escaping.
    paths = {row[k].casefold().replace("\\", "/") for row in mapping["assets"].values()
             for k in ("path", "declaredAt")}
    require(paths and all(paths), "missing development source paths")
    blocked = {"sourcemap", "sources.json", "declaredat", "declarationsha256", "sourcepath"}
    for name, pin in names.items():
        data = read(folder / name, pin)
        if name.endswith(".json"):
            data = json.dumps(parse(data), ensure_ascii=False).encode()
        text = data.decode("utf-8", errors="replace").replace("\\\\", "/").replace("\\", "/").casefold()
        require(not any(path in text for path in paths), f"{name}: authored path")
        require(not any('"' + word + '"' in text for word in blocked), f"{name}: source metadata")


def audit(root, isolation, pin, stage, dev_map, runner=None):
    require(re.fullmatch("[0-9a-f]{64}", pin), "pass an independent isolation SHA-256")
    proof = parse(read(isolation, pin))
    target = proof["target"]
    require(target in ARTIFACTS and proof["executed"] is False, "expected offline V07 proof")
    windows = target == "windows"
    receipt = parse(read(root / ("summary.json" if windows else "results.json"), proof["applicationReceipt"]))
    manifest = parse(read(root / "sdk.json", proof["sdk"]))
    require(receipt["sdk"] == proof["sdk"] and manifest == tree(root / "sdk"), "installed SDK drift")
    source = source_pair(root, receipt, windows, manifest)
    profiles = {tag: profile(root, receipt, proof, manifest, source[tag], target, tag)
                for tag in ("dev", "ship")}
    key = "s/" + target + "/A"
    names = proof["content"][key]
    require(set(names) == {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"},
            "unexpected shipping content")
    content = {key + "/" + name: value for name, value in names.items()}
    files = profiles["ship"]["files"]
    expected = {**files, **content}
    actual = tree(stage)
    map_pin = proof["content"]["d/" + target + "/A"]["sources.json"]
    check_content(stage / key, names, parse(read(dev_map, map_pin)))
    delivery = parse(read(stage / key / "delivery.json", names["delivery.json"]))
    require(delivery["profile"] == "shipping" and delivery["target"] == target
            and delivery["abi"] == 3 and "sourceMap" not in delivery, "wrong shipping delivery")
    argv = ["--play", key, target, "shipping", "3", delivery["compatibility"], names["delivery.json"]]
    if not windows:
        require(runner is not None, "Web requires trusted trace/browser.py")
        expected.update(check_web(stage, runner, files, content, argv))
    require(actual == expected, "stage differs from pinned V07 release selection")
    return {"target": target, "scope": "V07-A static selection", "executed": False,
            "isolation": pin, "profiles": profiles, "sdk": proof["sdk"], "sdkFiles": len(manifest),
            "stage": actual, "devMap": map_pin, "expectedArgs": argv,
            "runner": None if windows else sha(read(runner)),
            "script": sha(read(Path(__file__)))}


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--apps", type=Path, required=True)
    parser.add_argument("--isolation", type=Path, required=True)
    parser.add_argument("--sha256", required=True, help="trusted pin of updates/shipping.py isolation.json")
    parser.add_argument("--stage", type=Path, required=True, help="V07-A selected files or Web ship/site")
    parser.add_argument("--dev-map", type=Path, required=True, help="out/d/<target>/A/sources.json")
    parser.add_argument("--runner", type=Path, help="trusted trace/browser.py, required for Web")
    args = parser.parse_args()
    try:
        report = audit(args.apps, args.isolation, args.sha256, args.stage, args.dev_map, args.runner)
    except (OSError, ValueError, KeyError, IndexError, TypeError, AttributeError, SyntaxError, RecursionError) as exc:
        parser.error(str(exc))
    print(json.dumps(report, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()

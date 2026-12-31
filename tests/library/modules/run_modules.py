"""Run TEST-010-03 in a fresh external directory with an installed Runtime SDK."""

import argparse
from copy import deepcopy
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import sys


def require(condition, reason):
    if not condition:
        raise RuntimeError(reason)


def check_resolver(generator, manifest):
    def plan(value, target="game", platform="windows"):
        return generator.resolve(value, value["modules"], target, platform)

    game = plan(manifest)
    tool = plan(manifest, "tool")
    require(game["modules"] == ["RuntimeCore", "Glow"], game)
    require(tool["modules"] == ["RuntimeCore", "ImportHelpers", "Glow"], tool)
    require(game["types"][0]["guid"] == tool["types"][0]["guid"], "GUID mismatch")
    require(plan(manifest, platform="web")["sources"] == ["game.cpp"], "Web selection")
    reordered = deepcopy(manifest)
    reordered["definitions"].reverse()
    require(plan(reordered) == game, "unstable scan order")

    cases = {}

    def reject(name, mutate, *fragments, target="game"):
        data = deepcopy(manifest)
        mutate(data, data["definitions"][2])
        try:
            plan(data, target)
        except ValueError as exc:
            message = str(exc)
            require(all(fragment in message for fragment in fragments), message)
            cases[name] = {"input": data, "error": message}
        else:
            raise RuntimeError("accepted " + name)
        require(plan(manifest, target) == (tool if target == "tool" else game), "recovery failed")

    reject("missing", lambda d, m: m.update(private=["Missing"]), "Glow -> Missing")
    reject("cycle", lambda d, m: d["definitions"][0].update(private=["Glow"]),
           "Glow -> RuntimeCore -> Glow")
    reject("toolCycle", lambda d, m: d["definitions"][1].update(private=["Glow"]),
           "Glow -> ImportHelpers -> Glow", target="tool")
    reject("platform", lambda d, m: m.update(platforms=["web"]), "windows/game", "Glow")
    reject("missingProvider", lambda d, m: m["types"][0].pop("game"), "Glow", "game", "provider")
    reject("zero", lambda d, m: m["types"][0].update(guid="0" * 16), "zero TypeGUID")
    reject("overflow", lambda d, m: m["types"][0].update(guid="a" * 17), "invalid value")
    reject("source", lambda d, m: m["sources"].update(game=["../escape.cpp"]), "invalid value")
    reject("entry", lambda d, m: m["types"][0].update(game="Bad();"), "invalid value")
    for target, entry in (("game", "project::new"), ("tool", "class::provider"),
                          ("tool", "project::requires::provider"), ("game", "co_await"),
                          ("game", "project::or_eq"), ("tool", "project::impl__hidden")):
        reject(f"reserved-{entry}", lambda d, m: m["types"][0].update({target: entry}),
               f"Glow.types[0].{target}", "reserved C++ identifier", entry, target=target)
    near = deepcopy(manifest)
    near["definitions"][2]["types"][0].update(game="project::New::newFactory", tool="project::new")
    require("&::project::New::newFactory" in generator.render(plan(near)), "valid entry rejected")
    reject("removeReferenced", lambda d, m: d.update(modules=["RuntimeCore"]),
           "fx.json", "nodes[0].component", "Halo", "Glow")

    def malformed_optional(data, _):
        data.update(modules=["RuntimeCore"])
        data["definitions"][-1].update(types=None)

    reject("badOptional", malformed_optional, "windows/game fx.json/nodes[0].component",
           "missing provider for Halo a001002003004005, declared by ['Glow']")
    reject("badSelected", lambda d, m: m.update(types=None), "windows/game Glow.types: expected array")

    def duplicate(data, module):
        other = dict(module, name="Second")
        data["definitions"].append(other)
        data["modules"].append("Second")

    reject("duplicate", duplicate, "Glow", "Second", "duplicate TypeGUID")
    return cases


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path)
    args = parser.parse_args()
    source = Path(__file__).resolve().parent
    root = source.parents[2]
    out = args.out.resolve()
    sdk = out / "sdk"
    require(not out.is_relative_to(root), "use a directory outside the checkout")
    require(not out.is_relative_to(args.sdk.resolve()), "output is inside SDK")
    out.mkdir(parents=True, exist_ok=False)
    shutil.copytree(args.sdk, sdk)
    shutil.copy2(root / "engine/extension/public/nova/modules.hpp", sdk / "include/nova")
    script = out / "generate.py"
    shutil.copy2(root / "engine/bridges/registration/generate.py", script)
    spec = importlib.util.spec_from_file_location("registration", script)
    generator = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(generator)
    manifest = json.loads((source / "project.json").read_text(encoding="utf-8"))
    cases = check_resolver(generator, manifest)
    (out / "negative.json").write_text(json.dumps(cases, indent=2), encoding="utf-8")
    print(len(cases), "invalid plans rejected and recovered", flush=True)
    depth_spec = importlib.util.spec_from_file_location("depth", source / "depth.py")
    depth = importlib.util.module_from_spec(depth_spec)
    depth_spec.loader.exec_module(depth)
    chains = depth.check_depth(generator.resolve)
    (out / "depth.json").write_text(json.dumps(chains, indent=2), encoding="utf-8")

    # Reuse the full installed-consumer toolchain isolation, including the private temp directory.
    tools = importlib.util.spec_from_file_location("embed", source.parent / "embed/run_isolated.py")
    embed = importlib.util.module_from_spec(tools)
    tools.loader.exec_module(embed)
    env = embed.toolchain(out, args.vs_root)

    def run(label, *cmd, error=None):
        command = [str(arg) for arg in cmd]
        command[0] = shutil.which(command[0], path=env["PATH"]) or command[0]
        log = out / (label + ".log")
        print(label, flush=True)
        with log.open("wb") as handle, embed.command_work(out, command[0]) as cwd:
            handle.write((subprocess.list2cmdline(command) + "\n").encode())
            handle.write(f"cwd={cwd}\n".encode())
            handle.flush()
            result = subprocess.run(command, cwd=cwd, env=env, stdout=handle, stderr=subprocess.STDOUT)
        report = log.read_text(encoding="utf-8", errors="replace")
        if error is None:
            require(result.returncode == 0, report[-3000:])
        else:
            require(result.returncode != 0 and error in report, report[-3000:])
        return report

    def build(label, project, glow, missing=False):
        consumer = out / label
        build_dir = consumer / "build"
        consumer.mkdir()
        for name in ("CMakeLists.txt", "main.cpp", "halo.hpp", "tool.cpp", "game.cpp"):
            shutil.copy2(source / name, consumer)
        (consumer / "project.json").write_text(json.dumps(project, indent=2), encoding="utf-8")
        run(label + "-configure", "cmake", "-S", consumer, "-B", build_dir,
            "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", f"-DNOVA_GENERATOR={script}",
            f"-DPython3_EXECUTABLE={sys.executable}",
            f"-DNovaRuntime_DIR={sdk / 'lib/cmake/NovaRuntime'}",
            "-DNOVA_GLOW=" + ("ON" if glow else "OFF"))
        run(label + "-build", "cmake", "--build", build_dir, "--config", "Release",
            "--parallel", "2", "--verbose", error="kHaloFactory" if missing else None)
        if missing:
            return
        tests = run(label + "-ctest", "ctest", "--test-dir", build_dir, "-C", "Release",
                    "-V", "--no-tests=error")
        require("100% tests passed" in tests and "out of 2" in tests
                and "Test #1: project_tool" in tests and "Test #2: project_game" in tests,
                "discovery mismatch")
        require(tests.count("field=2 rejected=1.5 accepted=0.25") == (2 if glow else 0), "V03")
        for role in ("game", "tool"):
            symbols = (build_dir / role / "symbols.map").read_text(encoding="utf-8", errors="replace")
            imports = run(f"{label}-{role}-imports", "dumpbin", "/dependents", build_dir / f"project_{role}.exe")
            for item in ("D3D12", "OPENGL32", "VULKAN", "CORECLR", "HOSTFXR", "USER32"):
                require(item not in imports.upper(), f"{label}/{role}: {item}")
            require(("kHaloFactory" in symbols) == (glow and role == "game"), f"{label}/{role} factory")
            require(("kHaloImporter" in symbols) == (glow and role == "tool"), f"{label}/{role} importer")
            require(("CreateRuntime" in symbols) == (role == "game"), f"{label}/{role} Runtime")

    build("full", manifest, True)
    without = dict(manifest, modules=["RuntimeCore"], requires=[])
    build("removed", without, False)
    broken = deepcopy(manifest)
    broken["definitions"][2]["sources"]["game"] = []
    build("unresolved", broken, True, missing=True)
    build("restored", manifest, True)

    def sha(path):
        return hashlib.sha256(path.read_bytes()).hexdigest()

    inputs = [p for p in source.iterdir() if p.is_file()] + [source.parent / "embed/run_isolated.py"]
    inputs += [root / "engine/extension/public/nova/modules.hpp", root / "engine/bridges/registration/generate.py"]
    outputs = [p for p in out.rglob("*") if p.is_file() and
               (p.name in ("plan.json", "registry.cpp", "symbols.map", "nova_runtime.lib")
                or p.name in ("project_game.exe", "project_tool.exe"))]
    summary = {"rejected": list(cases), "depth": chains, "link_rejected": "kHaloFactory", "ctest": "6/6",
               "inputs": {str(p.relative_to(root)): sha(p) for p in sorted(inputs)},
               "outputs": {str(p.relative_to(out)): sha(p) for p in sorted(outputs)}}
    (out / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print("PASS full, removal, missing link, recovery, symbols and V03")


if __name__ == "__main__":
    main()

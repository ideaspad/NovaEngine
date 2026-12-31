"""TEST-010-09. Exercise a locally built, trusted SDK ZIP with Emscripten and Node.

Use a fresh --out outside the checkout. The .NET SDK layout is detected from
--toolchain. For standalone Emscripten, point EM_CACHE at a primed sysroot.
Only the published Web host is run. This test does not start a browser.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile


ROOT = next((p for p in Path(__file__).resolve().parents
             if (p / "AGENTS.md").is_file() and (p / "engine").is_dir()), None)
ARCHIVE = "runtime/web/lib/libnova_runtime.a"
MARKER = "external Web host"


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def inventory(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in root.rglob("*") if p.is_file()}


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def save(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, sort_keys=True, indent=2) + "\n", encoding="utf-8")


def environment(root, toolchain, node, cache_root):
    # Do not inherit project search paths, user CMake registries or compiler overrides.
    em = toolchain.parents[3]
    tools = em.parent
    env = {key: os.environ[key] for key in ("SystemRoot", "WINDIR", "COMSPEC", "PATHEXT")
           if key in os.environ}
    paths = [em, tools / "bin", node.parent, Path(sys.executable).parent]
    for name in ("cmake", "ninja"):
        executable = shutil.which(name)
        require(executable, f"Missing {name}")
        paths.append(Path(executable).parent)
    if os.name == "nt":
        paths.extend([Path(env["SystemRoot"]) / "System32", Path(env["SystemRoot"])])
    else:
        paths.extend(os.get_exec_path({}))
    temp, home = root / "temp", root / "home"
    temp.mkdir()
    home.mkdir()
    env.update(PATH=os.pathsep.join(map(str, paths)), HOME=str(home), USERPROFILE=str(home),
               APPDATA=str(home), LOCALAPPDATA=str(home), TMP=str(temp), TEMP=str(temp),
               TMPDIR=str(temp), PYTHONUTF8="1", EMCC_CORES="2", EMSDK_PYTHON=sys.executable,
               EM_CACHE=str(cache_root / "isolated-cache"), EM_CONFIG=str(em / ".emscripten"))
    pack = tools.parents[1]
    if ".Sdk.win-x64" in pack.name:
        cache_pack = pack.with_name(pack.name.replace(".Sdk.win-x64", ".Cache.win-x64"))
        cache = cache_pack / tools.parent.name / "tools/emscripten/cache"
        env.update(DOTNET_EMSCRIPTEN_LLVM_ROOT=str(tools / "bin"),
                   DOTNET_EMSCRIPTEN_BINARYEN_ROOT=str(tools), DOTNET_EMSCRIPTEN_NODE_JS=str(node))
    else:
        cache = Path(os.environ.get("EM_CACHE", em / "cache"))
        env["EM_CONFIG"] = os.environ.get("EM_CONFIG", env["EM_CONFIG"])
    require((cache / "sysroot").is_dir(), "Missing Emscripten sysroot")
    require(not any(p.is_relative_to(cache.resolve()) for p in (root, cache_root)),
            "Output must be outside the source sysroot")
    shutil.copytree(cache, env["EM_CACHE"])
    return env


def check_dependencies(sdk, work, source, toolchain, cache):
    build = work / "build"
    include = sdk / "runtime/web/include"
    archive = sdk / ARCHIVE
    require(digest(work / "source/game.cpp") == digest(source), "Wrong consumer source")
    require([Path(line) for line in (build / "runtime-inputs.txt").read_text(encoding="utf-8").splitlines()]
            == [include, archive], "CMake resolved a different SDK")
    units = {work / "source/game.cpp": "runtime"}
    for stem in ("runtime", "frame"):
        path = build / f"include_nova_{stem}_hpp.cpp"
        require(path.read_text(encoding="utf-8").strip() == f"#include <nova/{stem}.hpp>",
                f"Invalid standalone translation unit: {path}")
        units[path] = stem
    commands = read(build / "compile_commands.json")
    require(len(commands) == 3 and {Path(cmd["file"]) for cmd in commands} == set(units),
            "Expected host and two independent public-header compilations")
    deps = (work / "ninja-deps.log").read_text(encoding="utf-8").replace("\\", "/")
    sections = re.split(r"(?m)(?=^\S.*: #deps )", deps)
    for command in commands:
        unit = Path(command["file"])
        flags = command["command"]
        require(re.findall(r"(?:^|\s)-std=(\S+)", flags) == ["c++20"] and "-include" not in flags,
                f"Unexpected compilation flags: {unit}")
        section = [s for s in sections if f"/{unit.name}.o: #deps " in s.split("\n", 1)[0]]
        require(len(section) == 1 and "(VALID)" in section[0], f"Missing Ninja record: {unit}")
        files = {Path(line.strip()) for line in section[0].splitlines()[1:] if line.strip()}
        require(f": #deps {len(files)}," in section[0], f"Incomplete dependency list: {unit}")
        require(unit in files and include / f"nova/{units[unit]}.hpp" in files,
                f"Missing actual dependency: {unit}")
        declared = {unit, include / "nova/frame.hpp", include / "nova/runtime.hpp"}
        system = (cache / "sysroot", toolchain.parents[4] / "lib/clang")
        for dep in files - declared:
            require(any(dep.resolve().is_relative_to(prefix) for prefix in system),
                    f"Undeclared source dependency: {dep}")
    link_map = (build / "nova_host.map").read_text(encoding="utf-8").replace("\\", "/")
    link_log = (work / "build.log").read_text(encoding="utf-8").replace("\\", "/")
    require(any(archive.as_posix() in line and "-sENVIRONMENT=web,node " in line and
                "-sEXIT_RUNTIME=1 " in line and "-o nova_host.js " in line
                for line in link_log.splitlines()), "Missing Web and Node link configuration")
    for symbol in ("CreateRuntime", "Start", "Pump", "QueryRuntime", "RequestStop", "Release"):
        # wasm-ld lists the archive member and mangled symbol together.
        entry = re.escape(archive.as_posix()) + rf"\([^)]+\):\(_ZN4nova{len(symbol)}{symbol}E"
        require(re.search(entry, link_map),
                f"{symbol} not linked from SDK archive")
    logs = (work / "configure.log", work / "build.log", build / "CMakeCache.txt", build / "compile_commands.json")
    text = (deps + link_map + "".join(p.read_text(encoding="utf-8") for p in logs)).replace("\\", "/").lower()
    excluded = ["/engine/library/", "/supplier-src/", "/retired-src/"]
    if ROOT:
        excluded.append(ROOT.as_posix().lower() + "/")
    for path in excluded:
        require(path not in text, f"Unexpected source path: {path}")


def check_execution(output, edited):
    lines = output.splitlines()
    if edited:
        require(lines and lines.pop(0) == MARKER, "Manual source edit missing")
    require(len(lines) == 15 and lines.pop(4) == "A=1/3 B=2/1", "Wrong host or runtime identities")
    # V01 peaks for instances, subscriptions, requests and allocations.
    empty, live, pending = (0, 0, 0, 0), (1, 1, 0, 1), (1, 1, 1, 1)
    cases = [("bad-version", empty), ("version-retry", live), ("bad-size", empty),
             ("prefix-retry", live), ("V01", (2, 2, 1, 2)), ("startup-failure", live),
             ("retry", live), ("cancel-startup", pending), ("retry", pending),
             ("borrowed", live), ("retry", live), ("stop-inside", live),
             ("retry", live), ("capacity", (64, 0, 0, 0))]
    for (name, (instances, subscriptions, requests, allocations)), line in zip(cases, lines, strict=True):
        expected = (f"{name} host initial/peak/final instances=0/{instances}/0 "
                    f"subscriptions=0/{subscriptions}/0 requests=0/{requests}/0 allocations=0/{allocations}/0")
        require(line == expected, f"Failed lifecycle test: {line}")


def exercise(root, sdk, toolchain, node):
    # Keep an independent, known sysroot for the dependency audit. Emscripten
    # calls cmake_path(CONVERT) on it before configuring the installed project.
    if os.name == "nt" and not str(root).isascii():
        for base in dict.fromkeys((Path(tempfile.gettempdir()), *root.parents)):
            base = base.resolve()
            if not str(base).isascii():
                continue
            try:
                scratch = tempfile.TemporaryDirectory(prefix="nova-web-", dir=base)
            except OSError:
                continue
            with scratch as cache_root:
                return _exercise(root, sdk, toolchain, node, Path(cache_root))
        raise RuntimeError("No writable temporary directory usable by Emscripten")
    return _exercise(root, sdk, toolchain, node, root)


def _exercise(root, sdk, toolchain, node, cache_root):
    env = environment(root, toolchain, node, cache_root)
    logs = root / "logs"
    logs.mkdir()
    cwd = root / "empty"
    cwd.mkdir()
    records = []

    def execute(label, argv, expected=0, *, environment=None):
        print(label, flush=True)
        cmd = list(map(str, argv))
        proc = subprocess.run(cmd, capture_output=True, env=environment or env, cwd=cwd, timeout=600)
        output = proc.stdout.decode("utf-8", errors="replace")
        record = {"args": cmd, "code": proc.returncode, "stdout": output,
                  "stderr": proc.stderr.decode("utf-8", errors="replace")}
        path = logs / (label + ".json")
        save(path, record)
        require(proc.returncode == expected, f"{label}: expected exit {expected}, see {path}")
        return output

    def cli(label, stage, *args, reject=None):
        cmd = [sys.executable, "-I", "-B", "-S", sdk / "nova.py", stage, *args]
        response = json.loads(execute(label, cmd, 2 if reject else 0))
        require(response["requestId"] and response["ok"] is (not reject), f"Bad receipt: {label}")
        if reject:
            require(response["error"]["code"] == reject, f"{label}: {response['error']}")
        bootstrap = reject in ("sdk_missing", "sdk_hash_mismatch")
        require(response["stage"] == ("check-sdk" if bootstrap else stage),
                f"Bad stage: {response}")
        records.append({"label": label, "requestId": response["requestId"], "expectedError": reject})
        return response["error" if reject else "result"]

    full, host = root / "内容 工程", root / "自有 Host"
    app = root / "app"
    target = ("--target", "web")

    def link(label, project, reject=None, *, destination=app, profile="development"):
        work = root / ("work-" + label)
        result = cli(label, "link", project, *target, "--work", work, "--out", destination,
                     "--profile", profile, "--toolchain", toolchain, reject=reject)
        if reject:
            require(not destination.exists(), "Failed link published an application")
        return result

    manifest = cli("installed", "check-sdk")
    require(manifest == read(sdk / "distribution.json"), "Different package manifest")
    for variant, path in (("content", full), ("host", host)):
        created = cli("new-" + variant, "init", path, "--variant", variant)
        require(created["files"] == inventory(path), f"Incomplete {variant} template")
    missing = link("unavailable", full, "unavailable_modules")
    require(sorted(missing["modules"]) == ["Renderer2D", "Resources", "Scene"], "Missing full-project diagnostic")
    content = root / "content"
    cli("override", "build", full, *target, "--tools", cwd, "--out", content, reject="sdk_tools_override")
    require(not content.exists(), "External tool override created an output")
    receipt = cli("export", "build", full, *target, "--profile", "development", "--out", content)
    require(receipt["linked"] is False and receipt["target"] == "web", "Unexpected content receipt")
    delivery = cli("verify", "verify", content / receipt["directory"], *target,
                   "--sha256", receipt["delivery"]["sha256"], "--compatibility", receipt["compatibility"])
    require(delivery["contentRevision"] == receipt["contentRevision"], "Export identity mismatch")

    for index, name in enumerate(("runtime/web/include/nova/frame.hpp", "tools/share/NovaMetadata/library_metadata.py",
                                  "licenses/LICENSE-Godot.txt", ARCHIVE)):
        file = sdk / name
        saved = file.read_bytes()
        try:
            if name == ARCHIVE:
                file.write_bytes((sdk / "runtime/windows/lib/nova_runtime.lib").read_bytes())
            else:
                file.unlink()
            code = "sdk_hash_mismatch" if name == ARCHIVE else "sdk_missing"
            error = link(f"damaged-{index}", host, code)
            require(error["path"] == name, f"Wrong SDK diagnostic: {error}")
        finally:
            file.write_bytes(saved)
        cli(f"restored-{index}", "check-sdk")

    source = host / "src/game.cpp"
    require(digest(source) == digest(full / "src/game.cpp"), "Different starting games")

    # Detach only the declared pair. Neither build outputs nor the host
    # manifest are supplied as inputs to the deployed executable.
    node_env = {k: v for k, v in env.items() if not k.startswith(("DOTNET_", "EM"))}
    node_env["PATH"] = str(node.parent)
    version = execute("node-version", [node, "--version"], environment=node_env).strip()

    def publish(label, destination, *, edited, profile="development"):
        published = link(label, host, destination=destination, profile=profile)
        work = root / ("work-" + label)
        check_dependencies(sdk, work, source, toolchain, Path(env["EM_CACHE"]))
        actual = read(destination / "app.json")
        require(actual == published and actual["sdkSha256"] == digest(sdk / "distribution.json")
                and actual["host"] == "custom" and actual["abi"] == (3 if profile == "shipping" else 1)
                and actual["linked"] is True and actual["modules"] == ["RuntimeCore"]
                and actual["contentRevision"] is None and actual["target"] == "web"
                and actual["profile"] == profile, "Unexpected host metadata")
        checked = cli("inspect-" + label, "inspect-host", destination, *target, "--build-id", actual["buildId"])
        require(checked == actual, "Published manifest does not match inspector")
        standalone = root / ("独立 Web " + label)
        standalone.mkdir()
        for name in ("nova_host.js", "nova_host.wasm"):
            require(digest(destination / name) == actual["files"][name] == digest(work / "build" / name),
                    "Application was not published from this build")
            shutil.copyfile(destination / name, standalone / name)
        output = execute("run-" + label, [node, standalone / "nova_host.js"], environment=node_env)
        check_execution(output, edited)
        return {"receipt": actual, "source": digest(source), "output": output.splitlines(),
                "mapSha256": digest(work / "build/nova_host.map"), "depsSha256": digest(work / "ninja-deps.log")}

    baseline = root / "original"
    initial = publish("baseline", baseline, edited=False)
    before = inventory(baseline)
    original = source.read_text(encoding="utf-8")
    source.write_text(original + "\n#error NOVA_BROKEN_GAME\n", encoding="utf-8")
    failure = link("compile-error", host, "host_build")
    log = root / "work-compile-error/build.log"
    require(Path(failure["path"]) == log and "NOVA_BROKEN_GAME" in log.read_text(encoding="utf-8"),
            "Missing compiler diagnostic")
    require(original.count("int main() {") == 1, "Unexpected game template")
    source.write_text(original.replace("int main() {", 'int main() {\n    puts("' + MARKER + '");'),
                      encoding="utf-8")
    edited = publish("repaired", app, edited=True)
    actual = edited["receipt"]
    inspect = ("inspect-host", app, *target, "--build-id", actual["buildId"])
    cli("wrong-target", "inspect-host", app, "--target", "windows", reject="host_target")
    cli("wrong-id", "inspect-host", app, "--build-id", "0" * 64, reject="host_build_id")
    metadata = app / "app.json"
    original_receipt = metadata.read_bytes()
    try:
        metadata.write_bytes(original_receipt.replace(actual["buildId"].encode(), b"0" * 64))
        cli("damaged-receipt", "inspect-host", app, *target, reject="host_receipt")
    finally:
        metadata.write_bytes(original_receipt)
    require(cli("verified-receipt", *inspect) == actual, "Unrecoverable application receipt")
    for suffix in ("js", "wasm"):
        file = app / f"nova_host.{suffix}"
        data = file.read_bytes()
        try:
            file.write_bytes(data[:-1])
            cli(f"truncated-{suffix}", *inspect, reject="host_artifact")
        finally:
            file.write_bytes(data)
        require(cli(f"verified-{suffix}", *inspect) == actual, "Recovered host differs from manifest")
    recovered = execute("run-recovered", [node, app / "nova_host.js"], environment=node_env)
    require(recovered.splitlines() == edited["output"], "Changed behavior after recovery")
    shipping = publish("shipping", root / "shipping", edited=True, profile="shipping")
    builds = [initial, edited, shipping]
    require(len({b["receipt"]["planId"] for b in builds}) == 3 and
            len({receipt["buildId"], *(b["receipt"]["buildId"] for b in builds)}) == 4,
            "Content, code edit or profile identity conflated")
    require(initial["receipt"]["files"]["nova_host.wasm"] != actual["files"]["nova_host.wasm"] and
            edited["output"] == shipping["output"], "Host edits or profiles behaved unexpectedly")
    require(inventory(baseline) == before, "Original publication changed")
    require(not list(cwd.iterdir()), "Unexpected implicit working-directory files")
    return {"commands": records, "hosts": builds, "contentRevision": receipt["contentRevision"],
            "contentBuildId": receipt["buildId"], "node": version, "toolchainSha256": digest(toolchain)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("sdk", "out", "toolchain", "node"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--sdk-folder", default="重定位 SDK",
                        help="relocation test directory name with non-ASCII characters and a space")
    args = parser.parse_args()
    require(not args.sdk_folder.isascii() and re.fullmatch(r"\w+(?: \w+)+", args.sdk_folder),
            "Use a single Unicode folder name containing a space")
    root = args.out.resolve()
    require(not any((p / "AGENTS.md").exists() and (p / "engine").is_dir() for p in root.parents),
            "Use a new directory outside NovaEngine")
    root.mkdir(parents=True, exist_ok=False)
    runner = Path(__file__).resolve()
    shutil.copyfile(runner, root / "run_web.py")
    stage = root / "staging"
    sdk = root / args.sdk_folder
    before = digest(args.sdk)
    with zipfile.ZipFile(args.sdk) as archive:
        archive.extractall(stage)
    stage.rename(sdk)
    installed = inventory(sdk)
    report = exercise(root, sdk, args.toolchain.resolve(strict=True), args.node.resolve(strict=True))
    require(inventory(sdk) == installed and digest(args.sdk) == before, "Package changed during acceptance")
    require(digest(runner) == digest(root / "run_web.py"), "Runner changed during acceptance")
    report["zipSha256"] = before
    report["sdkFolder"] = args.sdk_folder
    report["runner"] = digest(runner)
    save(root / "report.json", report)
    print("Web host verified by Node:", digest(root / "report.json"))


if __name__ == "__main__":
    main()

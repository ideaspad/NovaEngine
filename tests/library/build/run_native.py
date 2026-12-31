"""LBCOOK-03 Windows x64 consumer. Run with Python 3.11+, VS 2022, CMake and Ninja.

python -I -B -S run_native.py --sdk <distribution.zip> --out <new external directory>

Only the runner and the ZIP are needed. Each tool runs from an empty external
working directory. The logs, bad inputs and repaired builds remain under --out.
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
import time
from zipfile import ZipFile


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def inventory(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in sorted(root.rglob("*")) if p.is_file()}


def write_json(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def read_json(path):
    return json.loads(path.read_bytes())


def toolchain(root, vs_root=None):
    """Retain only the system, selected tools and vcvars64's SDK search paths."""
    require(os.name == "nt", "Windows x64 required")
    if vs_root is None:
        locator = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
        vs = subprocess.check_output([
            locator, "-latest", "-products", "*", "-version", "[17,18)", "-utf8",
            "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath",
        ], cwd=root, encoding="utf-8").strip()
    else:
        require(vs_root.is_absolute(), "--vs-root must be an absolute installation path")
        vs = vs_root.resolve(strict=True)
    vcvars = Path(vs) / "VC/Auxiliary/Build/vcvars64.bat"
    require(vs and vcvars.is_file(), "VS 2022 x64 C++ tools unavailable")
    tools = [shutil.which(name) for name in ("cmake", "ninja")]
    require(all(tools), "cmake and ninja must be on PATH")
    env = {k: os.environ[k] for k in (
        "SYSTEMROOT", "COMSPEC", "WINDIR", "PROGRAMDATA", "PROGRAMFILES", "PROGRAMFILES(X86)",
        "PROGRAMW6432", "PATHEXT", "SYSTEMDRIVE", "PROCESSOR_ARCHITECTURE",
    ) if k in os.environ}
    system = Path(env["SYSTEMROOT"])
    paths = [Path(tool).parent for tool in tools] + [system / "System32", system, system / "System32/Wbem"]
    home = root / "temp"
    home.mkdir()
    env.update(PATH=os.pathsep.join(dict.fromkeys(map(str, paths))), TEMP=str(home), TMP=str(home),
               USERPROFILE=str(home), HOME=str(home), VSLANG="1033", NOVA_VCVARS=str(vcvars))
    setup = subprocess.check_output(
        f'"{env["COMSPEC"]}" /d /u /c call "%NOVA_VCVARS%" >nul && set',
        cwd=root, env=env, encoding="utf-16-le")
    for line in setup.splitlines():
        name, _, value = line.partition("=")
        if name.upper() in {"PATH", "INCLUDE", "LIB", "LIBPATH", "VCTOOLSVERSION", "WINDOWSSDKVERSION"}:
            env[name.upper()] = value
    require(env.get("INCLUDE") and env.get("LIB"), "vcvars64 did not initialize SDK paths")
    if vs_root is not None:
        require(env.get("VCTOOLSVERSION", "").startswith(("14.3", "14.4")),
                "expected a VS 2022 v143 toolset")
    write_json(root / "toolchain.json", {"python": sys.version, "environment": env})
    return env


class Run:
    def __init__(self, root, vs_root=None):
        self.root = root
        self.env = toolchain(root, vs_root)
        self.cwd = root / "cwd"
        self.cwd.mkdir()
        self.logs = root / "logs"
        self.logs.mkdir()
        self.sdk = root / "移动 SDK"
        self.runtime = self.sdk / "runtime/windows"
        self.archive = self.runtime / "lib/nova_runtime.lib"
        self.requests = {}

    def call(self, name, *args, expected=0, on_start=None):
        argv = list(map(str, args))
        argv[0] = shutil.which(argv[0], path=self.env["PATH"]) or argv[0]
        log = self.logs / (name + ".log")
        with log.open("xb") as output, subprocess.Popen(
                argv, env=self.env, cwd=self.cwd, stdout=output, stderr=subprocess.STDOUT) as process:
            if on_start:
                on_start(process)
            process.wait()
        with (self.root / "commands.jsonl").open("a", encoding="utf-8") as stream:
            row = {"argv": argv, "log": log.name, "sha256": digest(log),
                   "exit": process.returncode, "expected": expected}
            stream.write(json.dumps(row) + "\n")
        print(name, process.returncode, flush=True)
        require(process.returncode == expected, f"unexpected exit {process.returncode}, see {log}")
        return log.read_bytes()

    def cli(self, name, stage, *args, error=None, on_start=None):
        raw = self.call(name, sys.executable, "-I", "-B", "-S", self.sdk / "nova.py", stage, *args,
                        expected=2 if error else 0, on_start=on_start)
        reply = json.loads(raw)
        key = "error" if error else "result"
        # A pre-existing bad archive fails in the launcher. A change during
        # compilation must fail at the linker's final check, after it started.
        expected_stage = "check-sdk" if error and error.startswith("sdk_") and not on_start else stage
        require(set(reply) == {"requestId", "stage", "target", "ok", key} and
                reply["stage"] == expected_stage and reply["ok"] is (error is None), f"{name}: {reply}")
        if "--target" in args and expected_stage != "check-sdk":
            require(reply["target"] == args[args.index("--target") + 1], f"{name}: wrong target")
        request = reply["requestId"]
        require(request and request not in self.requests, f"{name}: missing or reused request ID")
        self.requests[request] = name
        if error:
            require(reply["error"]["code"] == error, f"{name}: {reply}")
        return reply[key]


def relocate(run, package):
    """Verify the copied ZIP, move the extracted tree, and pin its exact contents."""
    snapshot = run.root / "distribution.zip"
    shutil.copyfile(package, snapshot)
    require(digest(snapshot) == digest(package), "distribution changed during copy")
    unpacked = run.root / "unpacked"
    with ZipFile(snapshot) as archive:
        paths = set()
        for entry in archive.infolist():
            parts = entry.filename.rstrip("/").split("/")
            require(all(p not in {"", ".", ".."} and "\\" not in p and ":" not in p for p in parts),
                    f"non-relative ZIP member: {entry.filename}")
            candidate = unpacked.joinpath(*parts).resolve()
            require(candidate.is_relative_to(unpacked) and candidate not in paths, f"bad member: {entry.filename}")
            paths.add(candidate)
        archive.extractall(unpacked)
    unpacked.rename(run.sdk)
    manifest = read_json(run.sdk / "distribution.json")
    files = inventory(run.sdk)
    require(manifest["schema"] == "nova.library.sdk.v1" and manifest["targets"] == ["windows", "web"]
            and manifest["files"] == {k: v for k, v in files.items() if k != "distribution.json"},
            "distribution file list differs")
    write_json(run.root / "installed.json", files)
    return files


def run_game(run, name, directory, marker=False):
    """Require all the V01 checks, including cancellation and the successful retries."""
    lines = run.call(name, directory / "nova_host.exe").decode("ascii").splitlines()
    if marker:
        require(lines and lines.pop(0) == "edited-host", "edited game did not run")
    # (case, peak live instances, peak pending requests)
    rows = [
        ("bad-version", 0, 0), ("version-retry", 1, 0), ("bad-size", 0, 0), ("prefix-retry", 1, 0),
        ("V01", 2, 1), ("startup-failure", 1, 0), ("retry", 1, 0), ("cancel-startup", 1, 1),
        ("retry", 1, 1), ("borrowed", 1, 0), ("retry", 1, 0), ("stop-inside", 1, 0),
        ("retry", 1, 0), ("capacity", 64, 0),
    ]
    require(len(lines) == len(rows) + 1, f"{name}: incomplete host output")
    instances = re.fullmatch(r"A=(\d+)/(\d+) B=(\d+)/(\d+)", lines.pop(4))
    require(instances and all(map(int, instances.groups())) and instances[1] != instances[3],
            f"{name}: missing independent instances")
    for i, (label, peak, pending) in enumerate(rows):
        active = 0 if label == "capacity" else peak
        expected = (f"{label} host initial/peak/final instances=0/{peak}/0 subscriptions=0/{active}/0 "
                    f"requests=0/{pending}/0 allocations=0/{active}/0")
        require(lines[i] == expected, f"{name}: unexpected counters {lines[i]}")
    return digest(run.logs / (name + ".log"))


def normalized(text):
    return text.replace("\\", "/").casefold()


def check_includes(run, build, source, records):
    headers = run.runtime / "include"
    allowed = [Path(p).resolve() for p in run.env["INCLUDE"].split(os.pathsep) if p]
    units = {source / "game.cpp": headers / "nova/runtime.hpp"}
    for header in ("runtime", "frame"):
        path = build / f"include_nova_{header}_hpp.cpp"
        require(path.read_text(encoding="utf-8").strip() == f"#include <nova/{header}.hpp>",
                f"missing standalone header unit {path}")
        units[path] = headers / f"nova/{header}.hpp"
    database = read_json(build / "compile_commands.json")
    compiled = {(Path(row["directory"]) / row["file"]).resolve() for row in database}
    require(len(database) == 3 and compiled == set(units) == set(records), "wrong compiler inputs")
    public_headers = set(units.values())
    require(set(headers.rglob("*.hpp")) == public_headers, "the public header inventory changed")
    for unit, mandatory in units.items():
        require(mandatory in records[unit], f"{unit}: did not consume {mandatory}")
        for path in records[unit]:
            require(path in public_headers or any(path.is_relative_to(base) for base in allowed),
                    f"undeclared include: {path}")
    return {unit.name: len(inputs) for unit, inputs in records.items()}


def inspect_build(run, name, work, project):
    build, source = work / "build", work / "source"
    require(digest(source / "game.cpp") == digest(project / "src/game.cpp")
            and digest(source / "CMakeLists.txt") == digest(run.sdk / "templates/library/host/CMakeLists.txt"),
            f"{name}: generated consumer differs from installed inputs")
    locations = (build / "runtime-inputs.txt").read_text(encoding="utf-8").splitlines()
    require(list(map(Path, locations)) == [run.runtime / "include", run.archive], "wrong imported target")
    commands = run.call(name + "-commands", "ninja", "-C", build, "-t", "commands").decode("utf-8")
    require(normalized(str(run.archive)) in normalized(commands), "missing relocated archive in link")
    # Localized /showIncludes can produce a valid but empty Ninja dependency list.
    # Always check the compiler's machine-readable records from this actual build.
    reports = [read_json(p)["Data"] for p in build.glob("*.cpp.json")]
    require(len(reports) == 3, "MSVC should emit one report per translation unit")
    records = {Path(row["Source"]).resolve(): {Path(p).resolve() for p in row["Includes"]}
               for row in reports}
    counts = check_includes(run, build, source, records)
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    require("CMAKE_BUILD_TYPE:STRING=Release" in cache, "not a Release build")
    evidence = normalized(commands + cache + (build / "compile_commands.json").read_text(encoding="utf-8"))
    require("/engine/library/" not in evidence and "/tests/library/embed/" not in evidence,
            "source tree referenced by generated build")
    exe = build / "nova_host.exe"
    link_map = build / "nova_host.map"
    symbols = link_map.read_text(encoding="utf-8", errors="replace")
    for api in ("CreateRuntime", "Start", "Pump", "Release"):
        require(re.search(rf"\?{api}@nova@@.*nova_runtime:", symbols), f"missing Runtime symbol: {api}")
    imports = run.call(name + "-imports", "dumpbin", "/imports", exe).decode("utf-8", errors="replace")
    dlls = re.findall(r"^\s*([\w.-]+\.dll)\s*$", imports, re.M | re.I)
    require(dlls and all(re.fullmatch(
        r"(?:KERNEL32|VCRUNTIME[\d_]+|MSVCP[\d_]+|api-ms-win-crt-[\w-]+|ucrtbase)\.dll", dll, re.I)
                         for dll in dlls), f"unexpected runtime dependencies: {dlls}")
    require(not re.search(r"Runtime2D|Renderer2D|GameApplication|AI_?Probe|CoreCLR|daScript|RmlUi|"
                          r"(?:Scene|World)@nova|D3D12|vulkan|OpenGL32|hostfxr", symbols, re.I),
            f"{name}: unselected module linked")
    return {"includes": counts, "library": digest(run.archive), "exe": digest(exe),
            "map": digest(link_map), "imports": dlls}


def standalone(run, project):
    """Independently build the installed template with MSVC dependency reports."""
    work = run.root / "manual"
    build, source = work / "build", work / "source"
    source.mkdir(parents=True)
    shutil.copyfile(run.sdk / "templates/library/host/CMakeLists.txt", source / "CMakeLists.txt")
    shutil.copyfile(project / "src/game.cpp", source / "game.cpp")
    configure = ["cmake", "-S", source, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"]
    compiler = shutil.which("cl.exe", path=run.env["PATH"])
    require(compiler, "MSVC compiler unavailable")
    configure.append(f"-DCMAKE_CXX_COMPILER:FILEPATH={Path(compiler).as_posix()}")
    for target, sdk, reason in (("web", "web", b"Emscripten"), ("windows", "web", b"NovaRuntime"),
                                ("windows", "windows", None)):
        package = run.sdk / "runtime" / sdk / "lib/cmake/NovaRuntime"
        raw = run.call(f"configure-{target}-{sdk}", *configure, f"-DNOVA_TARGET={target}",
                       f"-DNovaRuntime_DIR={package.as_posix()}", expected=1 if reason else 0)
        if reason:
            require(reason in raw and not (build / "nova_host.exe").exists(), "incorrect target rejection")
    run.call("manual-compile", "cmake", "--build", build, "--parallel", "2", "--verbose")
    run.call("manual-deps", "ninja", "-C", build, "-t", "deps")
    result = inspect_build(run, "manual", work, project)
    result["output"] = run_game(run, "manual-run", build)
    return result


def link(run, name, project, profile="development", error=None, on_start=None):
    work = run.root / ("work-" + name)
    app = run.root / ("发布 " + name)
    result = run.cli(name, "link", project, "--target", "windows", "--profile", profile,
                     "--work", work, "--out", app, error=error, on_start=on_start)
    if error:
        require(not app.exists(), f"{name}: failed link published files")
    return work, app, result


def build_content(run, project):
    """V05 may export its content, but must never fall back to the minimal executable."""
    _, _, error = link(run, "full-host", project, error="unavailable_modules")
    require(sorted(error["modules"]) == ["Renderer2D", "Resources", "Scene"], "wrong missing module list")
    out = run.root / "content"
    data = run.cli("build-content", "build", project, "--out", out, "--target", "windows",
                   "--profile", "development", "--cache", run.root / "cache")
    require(data["target"] == "windows" and data["linked"] is False, "expected unlinked V05")
    catalog = run.cli("inspect-content", "inspect", out)
    require(catalog["target"] == "windows", "wrong catalog target")
    delivery = run.root / "交付 内容"
    shutil.copytree(out / data["directory"], delivery)
    verified = run.cli("detached-content", "verify", delivery, "--target", "windows",
                       "--compatibility", data["compatibility"], "--sha256", data["delivery"]["sha256"])
    identity = {k: data[k] for k in ("linked", "buildId", "contentRevision", "compatibility")}
    require(all(verified[k] == v for k, v in identity.items()), "detached content changed")
    return identity


def check_app(run, name, project, profile, edited):
    plan = run.cli(name + "-plan", "build", project, "--out", run.root / ("plan-" + name),
                   "--target", "windows", "--profile", profile)
    work, app, receipt = link(run, name, project, profile)
    build = inspect_build(run, name, work, project)
    require(receipt == read_json(app / "app.json"), "host receipt differs from CLI result")
    expected = {"schema": "nova.library.host.v1", "target": "windows", "linked": True, "profile": profile,
                "host": "custom", "modules": ["RuntimeCore"], "abi": 3 if profile == "shipping" else 1,
                "contentRevision": None,
                "files": {"nova_host.exe": build["exe"]}, "sdkSha256": digest(run.sdk / "distribution.json"),
                "toolchainSha256": digest(work / "toolchain.json")}
    require(plan["linked"] is False and receipt["planId"] == plan["buildId"]
            and receipt["buildId"] != receipt["planId"], f"{name}: wrong plan ID")
    require(receipt["linked"] is True and all(receipt[k] == v for k, v in expected.items()),
            f"{name}: wrong app identity")
    payload = {k: v for k, v in receipt.items() if k != "buildId"}
    raw = json.dumps(payload, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode("utf-8")
    require(hashlib.sha256(raw).hexdigest() == receipt["buildId"], "incorrect host build ID")
    require(set(inventory(app)) == {"app.json", "nova_host.exe"}
            and digest(app / "nova_host.exe") == build["exe"], "published files do not match link output")
    inspected = run.cli(name + "-inspect", "inspect-host", app, "--target", "windows",
                        "--build-id", receipt["buildId"])
    require(inspected == receipt, "published application failed readback")
    build["output"] = run_game(run, name + "-run", app, marker=edited)
    return app, {"receipt": receipt, **build}


def check_recovery(run, app, original):
    """Never execute a damaged program. Recheck a separately relocated, repaired copy."""
    moved = run.root / "二次 迁移"
    shutil.copytree(app, moved)
    pins = ["--target", "windows", "--build-id", original["receipt"]["buildId"]]
    run.cli("wrong-target", "inspect-host", moved, "--target", "web", error="host_target")
    run.cli("wrong-id", "inspect-host", moved, "--build-id", "0" * 64, error="host_build_id")
    require(run.cli("right-target", "inspect-host", moved, *pins) == original["receipt"],
            "correct target and identity rejected")
    exe = moved / "nova_host.exe"
    data = bytearray(exe.read_bytes())
    data[-1] ^= 1
    exe.write_bytes(data)
    shutil.copyfile(exe, run.root / "tampered.bin")
    failed = run.cli("tampered", "inspect-host", moved, *pins, error="host_artifact")
    require(failed["path"] == exe.name, "altered file not identified")
    shutil.copyfile(app / exe.name, exe)
    inspected = run.cli("repaired", "inspect-host", moved, *pins)
    require(inspected == original["receipt"] and digest(exe) == original["exe"], "repair differs")
    require(run_game(run, "repaired-run", moved) == original["output"], "repaired program output changed")


def replace_archive(run, project):
    relative = run.archive.relative_to(run.sdk).as_posix()
    windows = run.archive.read_bytes()
    wasm = run.sdk / "runtime/web/lib/libnova_runtime.a"
    try:
        shutil.copyfile(wasm, run.archive)
        shutil.copyfile(run.archive, run.root / "wrong-archive.lib")
        _, _, error = link(run, "wrong-archive", project, error="sdk_hash_mismatch")
        require(error["path"] == relative, "wrong archive not identified")
    finally:
        run.archive.write_bytes(windows)
    run.cli("repaired-sdk", "check-sdk")


def check_generator_change(run, project, app, original):
    """After initial planning, a modified generator must be rejected without importing it."""
    relative = "tools/share/NovaMetadata/library_metadata.py"
    generator = run.sdk / relative
    before = generator.read_bytes()
    published = inventory(app)
    name = "generator-change"

    def change_after_planning(process):
        log = run.root / ("work-" + name) / "configure.log"
        deadline = time.monotonic() + 180
        while not log.exists():
            require(process.poll() is None and time.monotonic() < deadline, "configuration did not start")
            time.sleep(0.025)
        require(process.poll() is None, "link finished before generator change")
        generator.write_bytes(before + b"\nraise AssertionError('should not execute')\n")
        shutil.copyfile(generator, run.root / "changed-generator.txt")
        write_json(run.root / "change.json", {"pid": process.pid, "trigger": str(log), "file": relative,
                                             "before": hashlib.sha256(before).hexdigest(), "after": digest(generator)})

    try:
        work, _, error = link(run, name, project, error="sdk_hash_mismatch", on_start=change_after_planning)
        require(error["path"] == relative, "wrong changed generator")
        require((work / "build/nova_host.exe").is_file() and
                [row["exit"] for row in read_json(work / "commands.json")] == [0, 0, 0],
                "expected successful compilation before final rejection")
    finally:
        generator.write_bytes(before)
    require(inventory(app) == published, "failed link changed the previous application")
    run.cli("generator-restored", "check-sdk")
    _, retry = check_app(run, "generator-retry", project, "development", False)
    require(retry["receipt"]["planId"] == original["receipt"]["planId"]
            and retry["output"] == original["output"], "repaired generator changed the build")
    require(inventory(app) == published and run_game(run, "original-again", app) == original["output"],
            "previous application changed after recovery")
    return retry


def exercise(run):
    run.cli("sdk", "check-sdk")
    full, project = run.root / "完整 工程", run.root / "原生 工程"
    for variant, destination in (("content", full), ("host", project)):
        result = run.cli("init-" + variant, "init", destination, "--variant", variant)
        require(result["variant"] == variant and result["files"] == inventory(destination),
                f"{variant}: edited or missing template inputs")
    game = project / "src/game.cpp"
    require(digest(game) == digest(full / "src/game.cpp"), "two variants should share editable code")
    content = build_content(run, full)
    manual = standalone(run, project)
    replace_archive(run, project)
    original, development = check_app(run, "development", project, "development", False)
    require(manual["output"] == development["output"], "CLI and independent builds disagree")
    check_recovery(run, original, development)
    before = inventory(original)
    retry = check_generator_change(run, project, original, development)
    entry = game.read_bytes()
    game.write_bytes(entry + b"\n#error NOVA_BAD_ENTRY\n")
    work, _, error = link(run, "bad-source", project, error="host_build")
    require(error["path"] and b"NOVA_BAD_ENTRY" in (work / "build.log").read_bytes()
            and digest(work / "source/game.cpp") == digest(game), "expected a real compile failure")
    require(entry.count(b"int main() {") == 1, "missing editable main")
    game.write_bytes(entry.replace(b"int main() {", b'int main() {\n    puts("edited-host");'))
    _, edited = check_app(run, "edited", project, "development", True)
    _, shipping = check_app(run, "shipping", project, "shipping", True)
    require(development["receipt"]["planId"] != edited["receipt"]["planId"]
            and development["exe"] != edited["exe"], "manual edit did not reach plan and executable")
    require(edited["output"] == shipping["output"] and edited["receipt"]["planId"] != shipping["receipt"]["planId"],
            "profile change must alter the plan and preserve the game's behavior")
    hosts = [development, edited, shipping]
    require(len({content["buildId"], *(h["receipt"]["buildId"] for h in hosts)}) == 4
            and all(h["receipt"]["planId"] != content["buildId"] for h in hosts),
            "content, code or profile identity conflated")
    require(inventory(original) == before, "later operations modified an earlier publication")
    return {"content": content, "manual": manual, "hosts": hosts, "generatorRetry": retry}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="standalone VS 2022 installation absent from vswhere")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    package, root = args.sdk.resolve(strict=True), args.out.resolve()
    require(args.out.is_absolute() and not any((p / "AGENTS.md").exists() and (p / "engine").is_dir()
            for p in root.parents), "use an absolute output directory outside the engine checkout")
    root.mkdir(parents=True, exist_ok=False)
    runner = Path(__file__).resolve()
    shutil.copyfile(runner, root / "run_native.py")
    run = Run(root, args.vs_root)
    run.call("cmake-version", "cmake", "--version")
    run.call("ninja-version", "ninja", "--version")
    run.call("compiler", "cl")
    installed = relocate(run, package)
    report = exercise(run)
    require(inventory(run.sdk) == installed and digest(package) == digest(root / "distribution.zip"),
            "SDK changed during execution")
    require(digest(runner) == digest(root / "run_native.py"), "runner changed during execution")
    report.update(archive=digest(package), runner=digest(runner), sdk=digest(run.sdk / "distribution.json"),
                  commands=digest(root / "commands.jsonl"), requests=len(run.requests), result="passed")
    write_json(root / "summary.json", report)
    print("passed", digest(root / "summary.json"))


if __name__ == "__main__":
    main()

"""TEST-010-06, LBLANG-02. Run the installed Windows x64 SDK and .NET 10 game.

Use a new external absolute --work directory and four installation prefixes:
--runtime <NovaRuntime> --halo <shipping NovaHalo> --language <NovaLanguage>
--clr <NovaCoreClr>. Each attempt launches a new process. No VM unload claim.
"""

import argparse
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
LIBRARY = HERE.parents[1]
sys.path.insert(0, str(LIBRARY))
from embed.run_isolated import Run, digest, inventory, normalized, require, write_json


GAME_OK = "GAME frame=1 vectors=22 utf8=9 opacity=0.25"
SDK_FILES = ("Nova.Language.g.cs", "Nova.Language.cs", "manifest.json")
APP_FILES = ("Game.dll", "Game.pdb", "Game.runtimeconfig.json", "Game.deps.json")


class HostBuild(Run):
    """Use vcvars' selected compiler even when VS is absent from the installer registry."""

    def __init__(self, work, *, vs_root=None):
        super().__init__(work, vs_root=vs_root)
        self.vs_root = vs_root
        # Both generators keep the Release subdirectory used by the link audits.
        self.generator = (("-G", "Ninja Multi-Config") if vs_root is not None
                          else ("-G", "Visual Studio 17 2022", "-A", "x64"))


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def stage(run, prefixes):
    work = run.work
    sdk = work / "relocated SDK"
    source = work / "project"
    immutable = {name: inventory(directory) for name, directory in prefixes.items()}
    for name, directory in prefixes.items():
        shutil.copytree(directory, sdk / name)
        require(inventory(sdk / name) == immutable[name], f"copy changed: {name}")
    require("share/NovaHalo/halo_dev.json" not in immutable["Halo"], "supply one shipping Halo package")
    write_json(work / "packages.json", immutable)
    source.mkdir()
    original = {HERE / name: source / name for name in ("CMakeLists.txt", "host.cpp", "Game.cs", "Game.csproj")}
    fixtures = work / "fixtures"
    fixtures.mkdir()
    original.update({LIBRARY / "embed/contract" / file: fixtures / file for file in ("vectors.h", "v04.h")})
    files = [*original, Path(__file__).resolve(), LIBRARY / "embed/run_isolated.py"]
    hashes = {p.relative_to(ROOT).as_posix(): digest(p) for p in files}
    for src, dst in original.items():
        shutil.copyfile(src, dst)
        require(digest(dst) == hashes[src.relative_to(ROOT).as_posix()], f"source drift: {src}")
    write_json(work / "inputs.json", hashes)
    return sdk, source, immutable, hashes


def dump_vectors(run):
    """Let the C compiler interpret padding, mutations, status enums and uint32 literals."""
    folder = run.work / "fixtures"
    unit = folder / "read_vectors.c"
    unit.write_text(r'''#include "vectors.h"
#include <stdio.h>

int main(void) {
    for (size_t i = 0; i < sizeof(kV04Vectors) / sizeof(kV04Vectors[0]); ++i) {
        const V04Vector* item = &kV04Vectors[i];
        printf("%u %u %u %u %u", item->count, item->stride, item->readable, item->capacity, item->mutation);
        for (size_t j = 0; j < 5; ++j) {
            printf(" %u", item->input[j]);
        }
        printf(" %u %u %u\n", item->expected.status, item->expected.requiredBytes, item->expected.writtenCount);
    }
    return ferror(stdout) ? 1 : 0;
}
''', encoding="utf-8", newline="\n")
    exe = folder / "read_vectors.exe"
    run("compile-vectors", "cl", "/nologo", "/W4", "/WX", "/std:c11", "/TC", unit,
        f"/Fo{folder / 'read_vectors.obj'}", f"/Fe{exe}")
    lines = run("read-vectors", exe).splitlines()
    require(len(lines) == 22 and all(re.fullmatch(r"[0-9]+(?: [0-9]+){12}", row) for row in lines),
            "expected 22 V04 vectors, 13 unsigned fields each")
    rows = [list(map(int, row.split())) for row in lines]
    require(all(0 <= n <= 0xffffffff for row in rows for n in row), "unrepresentable V04 value")
    require(rows[0] == [2, 8, 16, 16, 0, 7, 2, 9, 4, 0, 0, 16, 2] and rows[-1][-3:] == [6, 16, 0],
            "unexpected V04 order or endpoints")
    good = folder / "vectors.txt"
    bad = folder / "bad-last.txt"
    good.write_bytes(("\n".join(lines) + "\n").encode("ascii"))
    # Only the final expected count changes. The last vector must really be consumed.
    bad.write_bytes(good.read_bytes()[:-2] + b"1\n")
    return good, bad


def runtime(run):
    dotnet = Path(shutil.which("dotnet") or "dotnet.exe").resolve(strict=True)
    home = run.work / "dotnet-home"
    home.mkdir()
    run.env.update(DOTNET_ROOT=str(dotnet.parent), DOTNET_CLI_HOME=str(home),
                   DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1",
                   DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", MSBUILDDISABLENODEREUSE="1",
                   NUGET_PACKAGES=str(run.work / "packages"), NUGET_HTTP_CACHE_PATH=str(home / "http"),
                   APPDATA=str(home / "Roaming"), LOCALAPPDATA=str(home / "Local"))
    config = run.work / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>\n",
                      encoding="utf-8")
    sdk = run("dotnet-version", dotnet, "--version").strip()
    runtimes = run("dotnet-runtimes", dotnet, "--list-runtimes")
    versions = re.findall(r"^Microsoft\.NETCore\.App (10\.0\.\d+) ", runtimes, re.M)
    require(versions, "missing Windows .NET 10 runtime")
    version = max(versions, key=lambda s: int(s.rsplit(".", 1)[1]))
    fxr = dotnet.parent / f"host/fxr/{version}/hostfxr.dll"
    clr = dotnet.parent / f"shared/Microsoft.NETCore.App/{version}/coreclr.dll"
    details = {"dotnet": str(dotnet), "sdk": sdk, "version": version, "os": platform.platform(),
               "arch": platform.machine(), "hostfxr": str(fxr), "coreclr": str(clr),
               "hostfxrSha256": digest(fxr), "coreclrSha256": digest(clr)}
    write_json(run.work / "runtime.json", details)
    return details


def build_host(run, sdk, source, prefixes):
    build = run.work / "native"
    packages = ("CoreClr", "Language", "Runtime", "Halo")
    args = [f"-DNova{p}_DIR={sdk / p / 'lib/cmake' / ('Nova' + p)}" for p in packages]
    run("host-configure", "cmake", "-S", source, "-B", build, *run.generator,
        *args, f"--graphviz={run.work / 'links.dot'}")
    manifest = read(build / "sdk/manifest.json")
    build_id = manifest["buildId"]
    require(re.fullmatch("[0-9a-f]{64}", build_id) and manifest["platform"] == "windows" and
            manifest["callConvention"] == "cdecl", "invalid manifest identity")
    language = sdk / "Language"
    installed = language / "share/NovaLanguage"
    archives = [sdk / p / "lib" / f"nova_{p.lower()}.lib" for p in packages]
    expected = [*archives, language / "include", installed / "manifest.json",
                installed / SDK_FILES[0], installed / SDK_FILES[1]]
    actual = (build / "resolved-Release.txt").read_text(encoding="utf-8").splitlines()
    require([Path(p).resolve() for p in actual[:-2]] == expected and actual[-2:] == [build_id, digest(archives[-1])],
            "CMake selected unexpected package inputs")
    require(inventory(build / "sdk") == {name: digest(installed / name) for name in SDK_FILES},
            "managed SDK differs from installed package")
    generated = (build / "sdk" / SDK_FILES[0]).read_text(encoding="utf-8")
    require(f'public const string BuildId = "{build_id}";' in generated, "managed BuildId differs from manifest")
    require(manifest["haloDigest"] == digest(sdk / "Halo/share/NovaHalo/halo.json"), "Halo digest differs")
    header = build / "coreclr_header.cpp"
    require(header.read_text(encoding="utf-8").strip() == "#include <nova/coreclr.hpp>", "standalone header TU")
    commands = run("host-build", "cmake", "--build", build, "--config", "Release", "--parallel", "2", "--verbose")
    usage = normalized(commands + (build / "CMakeCache.txt").read_text(encoding="utf-8"))
    for path in (ROOT, *prefixes.values()):
        require(normalized(str(path)) + "/" not in usage, f"fallback to original input: {path}")
    require("coreclr_header.cpp" in usage and "host.cpp" in usage, "missing isolated source compilation")
    for path in archives:
        require(normalized(str(path)) in usage, f"linker omitted {path}")
    exe = build / "Release/nova_language_host.exe"
    link = exe.with_suffix(".map")
    mapping = link.read_text(encoding="utf-8", errors="replace")
    for marker in ("Load@coreclr@nova", "NovaLangBind", "CreateRuntime@nova", "Bind@halo@nova"):
        require(marker in mapping, f"missing linked API {marker}")
    imports = run("host-imports", "dumpbin", "/imports", exe)
    require(not re.search(r"V04RoundTrip|nova_transport|Probe\.dll|Runtime2D|daScript|Renderer2D|"
                          r"\b(?:coreclr|hostfxr)\.dll\b", mapping + imports, re.I),
            "unexpected probe, engine or directly imported VM DLL")
    return exe, build / "sdk", build_id


def build_game(run, engine, source, sdk, name):
    app = run.work / name
    run("build-" + name, engine["dotnet"], "build", source / "Game.csproj", "-c", "Release",
        f"-p:NovaSdkDir={sdk}", "--artifacts-path", run.work / ("obj-" + name), "--output", app,
        "--disable-build-servers", "-p:UseSharedCompilation=false", "-p:NuGetAudit=false",
        f"-p:RestoreConfigFile={run.work / 'NuGet.Config'}")
    require(all((app / file).is_file() for file in APP_FILES), f"missing game outputs in {app}")
    require(not any(path.name != "Game.dll" for path in app.rglob("*.dll")), "unexpected game dependency")
    cfg = read(app / "Game.runtimeconfig.json")["runtimeOptions"]
    require(cfg["tfm"] == "net10.0" and cfg["framework"]["name"] == "Microsoft.NETCore.App", "unexpected runtime")
    return app


def wrong_layout(run, engine, source, sdk):
    # Mutate only the first ABI negotiation word in a separate SDK copy.
    # All signatures, entry methods and the original game remain unchanged.
    copy = run.work / "mismatched-sdk"
    shutil.copytree(sdk, copy)
    generated = copy / "Nova.Language.g.cs"
    original = generated.read_text(encoding="utf-8")
    text, replacements = re.subn(r"(return new uint\[\]\s*\{\s*)Version,", r"\1Version ^ 1u,", original)
    require(replacements == 1, "did not find a unique layout version")
    generated.write_text(text, encoding="utf-8", newline="\n")
    return build_game(run, engine, source, copy, "bad-layout")


def one(lines, prefix, pattern):
    candidates = [line for line in lines if line.startswith(prefix)]
    require(len(candidates) == 1, f"expected one {prefix!r}: {candidates}")
    match = re.fullmatch(pattern, candidates[0])
    require(match, f"unexpected receipt {candidates[0]}")
    return tuple(map(int, match.groups()))


def validate_trace(trace, engine, args, stage):
    """Check the runtime, configuration and game observed by the .NET 10 loader."""
    if stage in (1, 2):
        require(not trace.exists(), "entered hostfxr before checking the build ID and library")
        return
    text = normalized(trace.read_text(encoding="utf-8-sig", errors="replace"))
    runtime = normalized(engine["coreclr"])
    config, assembly = map(normalized, args[2:4])
    loaded = re.findall(r"^loaded library from (.+/coreclr\.dll)$", text, re.M)
    if stage == 4:
        require(config in text and not loaded, "wrong missing configuration or unexpected VM load")
        return
    require(loaded == [runtime], f"unexpected CoreCLR library {loaded}")
    require(f"initialized context for config: {config}\n" in text, "wrong runtime configuration")
    require(f"component main assembly path: {assembly}\n" in text, "wrong game assembly")


def validate(lines, version, build_id, code, status, stage, context):
    """Require independent host and managed receipts, including failures after ownership transfer."""
    load = one(lines, "HOST load=", r"HOST load=(\d+) stage=(\d+) detail=(-?\d+)")
    counts = one(lines, "HOST start=", r"HOST start=(\d+) frame=(\d+) closed=(\d+) stop=(\d+) "
                 r"detached=(\d+) released=(\d+) first=(\d+)")
    require(load[:2] == (status, stage), f"wrong error stage/status {load}")
    require(len([s for s in lines if s.startswith("HOST ")]) == 2 and "Incomplete host cleanup" not in lines,
            "unexpected host event or cleanup failure")
    require(bool(load[2]) == (stage in (2, 4, 7)), f"unexpected native detail {load}")
    expected = {0: (1, 1, 1, 1, 1, 1, 0), 3: (0, 0, 0, 0, 0, 0, 0),
                5: (1, 0, 0, 1, 1, 1, 0), 6: (1, 1, 1, 1, 1, 1, 4)}
    require(counts == expected[code], f"wrong lifecycle counters or first error {counts}")
    game = [s for s in lines if s.startswith("GAME ")]
    engine = f"GAME runtime={version} arch=X64"
    if code == 3:
        expected_game = {8: ["GAME bind=1 badWord=0"], 9: [engine]}.get(stage, [])
        require(game == expected_game, f"unexpected callback or missing binding evidence {game}")
        require(not any(s.startswith("DETAIL ") for s in lines), "business side effect on load failure")
    else:
        started = one(lines, "DETAIL runtime=", r"DETAIL runtime=(\d+) generation=(\d+) registration=(\d+) "
                      r"startStatus=(\d+)")
        require(all(started[:3]) and started[3] == (13 if code == 5 else 0), f"invalid session {started}")
        if code == 5:
            require(not any(s.startswith("DETAIL frameId=") for s in lines), "frame after start rejection")
        else:
            frame = one(lines, "DETAIL frameId=", r"DETAIL frameId=(\d+) frameStatus=(\d+) leave=(\d+)")
            require(frame == (1, 13 if code == 6 else 0, 0), f"bad frame or missing leave {frame}")
        closed = one(lines, "DETAIL requestStop=", r"DETAIL requestStop=(\d+) pump=(\d+) query=(\d+) "
                     r"firstStatus=(\d+) failedFrame=(\d+) cancel=(\d+) drain=(\d+) cleanup=(\d+)")
        require(closed == (0, 0, 0, 9 if code == 6 else 0, int(code == 6), 0, 0, 0), f"cleanup {closed}")
        require(lines.count("DETAIL stopStatus=0 detachStatus=0") == 1, "bad game stop or detach")
        requests = ("GAME delivered=0 settled=1 cancelled=1" if code == 5 else
                    "GAME delivered=1 settled=1 cancelled=0")
        event = GAME_OK
        if code != 0:
            location = "start" if code == 5 else "frame"
            detail = (f"GAME exception={location} type=InvalidOperationException context={context} build={build_id} "
                      f"id={started[0]} generation={started[1]} registration={started[2]} frameId={int(code == 6)} ")
            line, = one(game, "GAME exception=", re.escape(detail) + r"line=([1-9]\d*)")
            event = f"{detail}line={line}"
        require(game == [engine, event, requests, "GAME stop=1"], f"incorrect game events {game}")
        # Native and managed writers both flush at the corresponding boundary.
        sequence = [engine, "HOST load="]
        sequence.extend([event, "DETAIL runtime="] if code == 5 else ["DETAIL runtime=", event, "DETAIL frameId="])
        sequence.extend([requests, "GAME stop=1", "DETAIL stopStatus=", "DETAIL requestStop=", "HOST start="])
        receipts = [row for row in lines if row.startswith(("HOST ", "GAME ", "DETAIL "))]
        require(len(receipts) == len(sequence) and all(row.startswith(prefix) for row, prefix in zip(receipts, sequence)),
                f"out-of-order host and game events {receipts}")
    return {"load": load, "counters": counts, "game": game}


def exercise(run, engine, host, app, bad_app, layout, vectors, artifacts):
    valid, invalid = vectors
    absent = run.work / "missing"
    require(not absent.exists(), "negative paths must be absent")
    attempts = []

    def launch(name, *, method="Enter", fxr=None, assembly=None, config=None, identity=layout,
               input_path=valid, code=0, status=0, stage=0, context=None):
        for path, expected in artifacts.items():
            require(digest(path) == expected, f"artifact changed before {name}: {path}")
        args = [str(item) for item in (host, fxr or engine["hostfxr"], config or app / "Game.runtimeconfig.json",
                                      assembly or app / "Game.dll", method, identity)]
        env = run.env.copy()
        env["NOVA_TEST_VECTORS"] = str(input_path)
        log = run.logs / (name + ".log")
        trace = run.logs / (name + ".trace")
        env.update(DOTNET_HOST_TRACE="1", DOTNET_HOST_TRACEFILE=str(trace))
        try:
            result = subprocess.run(args, cwd=run.work, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    timeout=180)
        except subprocess.TimeoutExpired as exc:
            log.write_bytes(exc.stdout or b"")
            raise RuntimeError(f"host timeout in {name}, see {log}") from exc
        log.write_bytes(result.stdout)
        record = {"name": name, "argv": args, "vectors": str(input_path), "exit": result.returncode,
                  "expectedExit": code, "expectedLoad": [status, stage], "log": log.name, "digest": digest(log),
                  "trace": digest(trace) if trace.is_file() else None}
        with (run.work / "attempts.jsonl").open("a", encoding="utf-8") as stream:
            stream.write(json.dumps(record) + "\n")
        print(name, result.returncode, flush=True)
        lines = result.stdout.decode("utf-8", errors="replace").splitlines()
        require(result.returncode == code, f"expected {code} for {name}, see {log}\n{lines[-10:]}")
        try:
            validate_trace(trace, engine, args, stage)
            record.update(validate(lines, engine["version"], layout, code, status, stage, context))
        except RuntimeError as exc:
            raise RuntimeError(f"{name}: {exc}, see {log}") from exc
        attempts.append(record)

    failures = {
        "missing-fxr": dict(fxr=absent / "hostfxr.dll", code=3, status=10, stage=2),
        "missing-config": dict(config=absent / "Game.runtimeconfig.json", code=3, status=10, stage=4),
        "missing-assembly": dict(assembly=absent / "Game.dll", code=3, status=10, stage=7),
        "missing-entry": dict(method="MissingEntry", code=3, status=10, stage=7),
        "bad-id": dict(identity=layout[:-1] + format(int(layout[-1], 16) ^ 1, "x"), code=3, status=1, stage=1),
        "bad-layout": dict(assembly=bad_app / "Game.dll", config=bad_app / "Game.runtimeconfig.json",
                           code=3, status=1, stage=8),
        "bad-table": dict(method="BadTable", code=3, status=1, stage=9),
        "throw-start": dict(method="ThrowStart", code=5, context="injected"),
        "throw-frame": dict(method="ThrowFrame", code=6, context="injected"),
        "bad-last-vector": dict(input_path=invalid, code=6, context="vector-22"),
    }
    launch("normal")
    for name, options in failures.items():
        launch(name, **options)
        launch("after-" + name)
    return attempts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("runtime", "halo", "language", "clr", "work"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="absolute VS 2022 installation root instead of vswhere")
    args = parser.parse_args()
    work = args.work.resolve()
    require(args.work.is_absolute() and not work.is_relative_to(ROOT), "use an absolute external path")
    prefixes = {name: path.resolve(strict=True) for name, path in
                (("Runtime", args.runtime), ("Halo", args.halo), ("Language", args.language), ("CoreClr", args.clr))}
    for name, prefix in prefixes.items():
        require((prefix / f"lib/cmake/Nova{name}/Nova{name}Config.cmake").is_file(), f"bad {name} prefix")
        require(not work.is_relative_to(prefix), f"output nested in {name} package")
    work.mkdir(parents=True, exist_ok=False)
    run = HostBuild(work, vs_root=args.vs_root)
    sdk, source, installed, sources = stage(run, prefixes)
    run("cmake-version", "cmake", "--version")
    run("cl-version", "cl")
    engine = runtime(run)
    vectors = dump_vectors(run)
    host, cs, build_id = build_host(run, sdk, source, prefixes)
    app = build_game(run, engine, source, cs, "app")
    wrong = wrong_layout(run, engine, source, cs)
    require(digest(app / "Game.dll") != digest(wrong / "Game.dll"), "layout mutation did not reach assembly")
    paths = [host, host.with_suffix(".map"), *vectors, *(folder / name for folder in (app, wrong) for name in APP_FILES)]
    artifacts = {path: digest(path) for path in paths}
    local = {path.relative_to(work).as_posix(): value for path, value in artifacts.items()}
    write_json(work / "artifacts.json", local)
    attempts = exercise(run, engine, host, app, wrong, build_id, vectors, artifacts)
    require(all(digest(path) == expected for path, expected in artifacts.items()), "game or host drift")
    require(all(digest(ROOT / name) == expected for name, expected in sources.items()), "source drift")
    require(all(inventory(prefix) == installed[name] == inventory(sdk / name)
                for name, prefix in prefixes.items()), "SDK drift")
    require(digest(Path(engine["hostfxr"])) == engine["hostfxrSha256"] and
            digest(Path(engine["coreclr"])) == engine["coreclrSha256"], "runtime drift")
    successes = sum(row["exit"] == 0 for row in attempts)
    report = {"buildId": build_id, "backend": engine, "inputs": sources, "artifacts": local,
              "packages": digest(work / "packages.json"), "processes": len(attempts),
              "successes": successes, "rejections": len(attempts) - successes, "attempts": attempts}
    write_json(work / "summary.json", report)
    print(f"LBLANG-02 CoreCLR {engine['version']} {build_id} launches={len(attempts)} "
          f"success={successes} rejected={report['rejections']}", digest(work / "summary.json"))


if __name__ == "__main__":
    main()

"""TEST-010-06. Regress the installed .NET 10 consumer, then test repeated Load,
four registrations, managed roots and native/managed V04 costs on Windows x64.

Pass the four installed prefixes used by run_coreclr.py and a fresh external
--work directory. Optional --prior-clr reproduces the retired adapter's second
initialization failure in a separate process before testing the current binary.
"""

import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time


HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from coreclr.run_coreclr import (APP_FILES, LIBRARY, ROOT, SDK_FILES, HostBuild, build_game, digest, inventory,
                                normalized, read, require, runtime, validate_trace, write_json)


SOURCES = ("CMakeLists.txt", "host.cpp", "native.cpp", "Game.cs", "Game.csproj", "check_cost.py")
PACKAGES = ("Runtime", "Halo", "Language", "CoreClr")
REGRESSION = HERE.parent / "coreclr/run_coreclr.py"
TRIALS = (1, 2, 3)
WARMUP = 2000
SAMPLES = 10000


def stage(run, prefixes):
    source = run.work / "project"
    source.mkdir()
    files = [HERE / name for name in SOURCES]
    files.extend([Path(__file__).resolve(), REGRESSION, LIBRARY / "embed/run_isolated.py"])
    inputs = {p.relative_to(ROOT).as_posix(): digest(p) for p in files}
    for name in SOURCES:
        shutil.copyfile(HERE / name, source / name)
    write_json(run.work / "inputs.json", inputs)
    packages = {name: inventory(prefix) for name, prefix in prefixes.items()}
    require("share/NovaHalo/halo_dev.json" not in packages["Halo"], "use the shipping Halo SDK")
    if "Prior" in packages:
        key = "lib/nova_coreclr.lib"
        require(packages["Prior"][key] != packages["CoreClr"][key], "identical control and current adapters")
    sdk = {}
    for name, prefix in prefixes.items():
        sdk[name] = run.work / "relocated SDK" / name
        shutil.copytree(prefix, sdk[name])
        require(inventory(sdk[name]) == packages[name], f"package copy drift: {name}")
    write_json(run.work / "packages.json", packages)
    return source, sdk, packages, inputs


def regression(run, prefixes, packages):
    """The previous consumer remains a real, independently built regression."""
    folder = run.work / "regression"
    args = [sys.executable, "-B", str(REGRESSION)]
    if run.vs_root is not None:
        args.extend(["--vs-root", str(run.vs_root)])
    for name in PACKAGES:
        args.extend(["--clr" if name == "CoreClr" else "--" + name.lower(), str(prefixes[name])])
    args.extend(["--work", str(folder)])
    write_json(run.work / "regression-argv.json", args)
    with (run.logs / "regression.log").open("wb") as log:
        result = subprocess.run(args, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT)
    require(result.returncode == 0, f"02 regression failed, see {run.logs / 'regression.log'}")
    previous = read(folder / "summary.json")
    require((previous["processes"], previous["successes"], previous["rejections"]) == (21, 11, 10),
            "incomplete 02 regression")
    require(read(folder / "packages.json") == {name: packages[name] for name in PACKAGES},
            "02 and 03 did not use the same four packages")
    print("LBLANG-02 regression", digest(folder / "summary.json"), flush=True)
    return previous


def configure(run, source, sdk, name, *, missing=False):
    build = run.work / name
    args = [f"-DNova{p}_DIR={sdk[p] / 'lib/cmake' / ('Nova' + p)}" for p in PACKAGES]
    if missing:
        run(name, "cmake", "-S", source, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
            *args, expected_error="nova_language.lib")
        return
    run(name + "-configure", "cmake", "-S", source, "-B", build, *run.generator,
        *args, f"--graphviz={build / 'links.dot'}")
    archives = {p: sdk[p] / "lib" / f"nova_{p.lower()}.lib" for p in PACKAGES}
    language = sdk["Language"]
    installed = language / "share/NovaLanguage"
    manifest = read(installed / "manifest.json")
    expected = [archives[p] for p in ("CoreClr", "Language", "Runtime", "Halo")]
    expected.extend([language / "include", installed / "manifest.json", *(installed / p for p in SDK_FILES[:2])])
    actual = (build / "resolved-Release.txt").read_text(encoding="utf-8-sig").splitlines()
    require([Path(p).resolve() for p in actual[:-2]] == expected and
            actual[-2:] == [manifest["buildId"], digest(archives["Halo"])], "unexpected SDK resolution")
    require(inventory(build / "sdk") == {p: digest(installed / p) for p in SDK_FILES},
            "wrong managed SDK export")
    return build, archives


def link_command(usage, target):
    # Ninja quotes an absolute link.exe path under Program Files.
    matches = [line for line in usage.splitlines()
               if target + ".exe" in line and re.search(r'(?:^|[\s/"])link\.exe"?\s', line)]
    require(len(matches) == 1, f"expected one link invocation for {target}")
    return matches[0]


def build_targets(run, source, sdk, prefixes, *, control=False):
    name = "prior" if control else "native"
    build, archives = configure(run, source, sdk, name)
    targets = ["nova_lifetime_host"] if control else ["nova_lifetime_host", "nova_lifetime_native"]
    commands = run(name + "-build", "cmake", "--build", build, "--config", "Release",
                   "--parallel", "2", "--verbose", "--target", *targets)
    usage = normalized(commands + (build / "CMakeCache.txt").read_text(encoding="utf-8"))
    for forbidden in (ROOT, *prefixes.values()):
        require(normalized(str(forbidden)) + "/" not in usage, f"non-relocated build input: {forbidden}")
    for target in targets:
        managed = target.endswith("_host")
        exe = build / "Release" / (target + ".exe")
        link = link_command(usage, target)
        for key, path in archives.items():
            required = managed or key != "CoreClr"
            require((normalized(str(path)) in link) == required, f"{target} linkage: {key}")
        mapping = exe.with_suffix(".map").read_text(encoding="utf-8", errors="replace")
        imports = run(name + "-" + target + "-imports", "dumpbin", "/imports", exe)
        require(("Load@coreclr@nova" in mapping) == managed, f"unexpected CoreClr path: {target}")
        for symbol in ("NovaLangBind", "CreateRuntime@nova", "Bind@halo@nova"):
            require(symbol in mapping, f"missing linked {symbol}: {target}")
        require(not re.search(r"V04RoundTrip|nova_transport|Probe\.dll|Runtime2D|daScript|Renderer2D|"
                              r"\b(?:coreclr|hostfxr|clr|mscoree)\.dll\b", mapping + imports, re.I),
                f"unexpected engine or VM dependency: {target}")
    return build


def build(run, source, sdk, prefixes, engine):
    missing = run.work / "incomplete language"
    shutil.copytree(sdk["Language"], missing, ignore=shutil.ignore_patterns("nova_language.lib"))
    configure(run, source, {**sdk, "Language": missing}, "missing-language", missing=True)
    current = build_targets(run, source, sdk, prefixes)
    app = build_game(run, engine, source, current / "sdk", "app")
    artifacts = [app / file for file in APP_FILES]
    programs = {"native": current / "Release/nova_lifetime_native.exe",
                "managed": current / "Release/nova_lifetime_host.exe"}
    if "Prior" in sdk:
        prior = build_targets(run, source, {**sdk, "CoreClr": sdk["Prior"]}, prefixes, control=True)
        programs["prior"] = prior / "Release/nova_lifetime_host.exe"
        require(digest(programs["prior"]) != digest(programs["managed"]), "adapter change missing from host")
    for exe in programs.values():
        artifacts.extend([exe, exe.with_suffix(".map")])
    hashes = {p.relative_to(run.work).as_posix(): digest(p) for p in artifacts}
    write_json(run.work / "artifacts.json", hashes)
    return programs, app, hashes


EVENTS = ("HLOAD", "HSTALE", "HFRAME", "HSESSION", "HFINAL", "HSTOP", "GVM", "GSESSION", "GLATE", "GGC",
          "GDELIVER", "GKEY", "GSTOP", "NFINAL", "NALLOC", "NBUFFERS", "V04")
LOAD_FIELDS = ("attempt", "name", "status", "stage", "detail", "empty", "ticks", "frequency")


def events(text):
    """Keep the sequence as evidence. Only these application records are structured."""
    rows = []
    for line in text.splitlines():
        parts = line.split()
        require(not line.lstrip().startswith(("GERROR", "HERROR", "NERROR")), f"application error: {line}")
        if not parts or parts[0] not in EVENTS:
            continue
        row = {"event": parts[0]}
        for part in parts[1:]:
            key, sep, value = part.partition("=")
            require(sep and key and value and key not in row, f"bad event field: {line}")
            row[key] = int(value) if re.fullmatch(r"-?\d+", value) and key not in ("build", "scope") else value
        rows.append(row)
    return rows


def select(rows, tag, count):
    found = [row for row in rows if row["event"] == tag]
    require(len(found) == count, f"expected {count} {tag} events, got {found}")
    return found


def expect(row, **values):
    for key, value in values.items():
        require(row.get(key) == value, f"expected {key}={value} in {row}")


def positive(row, *keys):
    for key in keys:
        require(type(row.get(key)) is int and row[key] > 0, f"expected positive {key} in {row}")


def check_load(row, attempt, *, prior=False):
    missing = attempt == 2
    expect(row, attempt=attempt, name="MissingEntry" if missing else "Enter", status=10 if missing else 0,
           stage=(4 if prior else 7) if missing else 0, empty=int(missing))
    positive(row, "frequency")
    require(type(row.get("ticks")) is int and row["ticks"] >= 0, f"bad load timing {row}")
    require(type(row.get("detail")) is int and bool(row["detail"]) == missing, f"wrong load detail {row}")
    if prior and missing:
        require(row["detail"] in (-2147450751, 0x80008081), f"unexpected control failure {row}")


def check_managed(rows, pid, trial, build_id, version):
    # Start and Frame print from managed code before returning to the host.
    # The fourth Enter observes the last root deletion before Load returns.
    order = ("GVM HLOAD HLOAD HLOAD GSESSION HSESSION "
             "HSTALE GGC GLATE GKEY GDELIVER V04 HFRAME GSESSION HSESSION "
             "HSTALE GGC GLATE GKEY GDELIVER HFRAME GSESSION HSESSION "
             "HSTALE GGC GLATE GKEY GDELIVER GSTOP HSTOP GSESSION HSESSION GGC HLOAD HFINAL")
    require(" ".join(r["event"] for r in rows) == order, f"wrong managed event sequence: {rows}")
    vm, = select(rows, "GVM", 1)
    expect(vm, version=version, arch="X64", build=build_id)
    loads = select(rows, "HLOAD", 4)
    for attempt, row in enumerate(loads, 1):
        check_load(row, attempt)
    host = select(rows, "HSESSION", 4)
    game = select(rows, "GSESSION", 4)
    gc = select(rows, "GGC", 4)
    late = select(rows, "GLATE", 3)
    keys = select(rows, "GKEY", 3)
    stale = select(rows, "HSTALE", 3)
    frames = select(rows, "HFRAME", 2)
    deliveries = select(rows, "GDELIVER", 3)
    # Only registrations two and three enter the game frame. Registration four
    # requests a stop during delivery, so its native frame closes before managed Frame.
    for index, (h, g, roots) in enumerate(zip(host, game, gc, strict=True)):
        first = index == 0
        slot = index + 1
        entered = int(slot in (2, 3))
        positive(h, "id", "generation", "registration")
        expect(h, slot=slot, starts=1, frames=entered, closed=int(not first), stops=1,
               detached=1, released=int(not first), first=0, errors=0)
        positive(g, "serial", "roots")
        expect(g, slot=slot, id=h["id"], generation=h["generation"], registration=h["registration"],
               posted=1, cancel=0 if first else -1, delivered=int(not first), settled=1, cancelled=int(first),
               reenter=14, freed=g["roots"], oldBusiness=0, frames=entered, errors=0,
               staleSession=-1 if first else 3, settleRepost=3)
        expect(roots, slot=slot, ownerBefore=1, delegateBefore=1, ownerAlive=0, delegateAlive=0)
        if not first:
            i = index - 1
            expect(late[i], slot=slot, source=1, post1=3, post2=3, oldBusiness=0)
            expect(keys[i], slot=slot, oldSerial=game[0]["serial"], currentSerial=g["serial"], mixedPost=3)
            expect(stale[i], slot=slot, quiesce=3)
            expect(deliveries[i], slot=slot, cancel=3, repost=3, ownerBefore=1, delegateBefore=1)
            if entered:
                expect(frames[i], slot=slot, frameId=1, repeated=14, status=0, leave=0)
    # Exercise real reuse, without assuming a particular first serial or slot.
    require(len({h["id"] for h in host}) == 1 and host[0]["generation"] == host[1]["generation"] and
            len({h["generation"] for h in host}) == 3 and len({h["registration"] for h in host}) == 4,
            f"missing slot reuse, reattach or restart: {host}")
    require(game[0]["serial"] != game[1]["serial"] and
            game[0]["serial"] == game[2]["serial"] == game[3]["serial"], "missing request serial reuse")
    requested, = select(rows, "GSTOP", 1)
    stopped, = select(rows, "HSTOP", 1)
    expect(requested, slot=4, request=0, begin=12, serial=0)
    expect(stopped, slot=4, result=8, frameStatus=8, entered=0, closed=1, submitted=0, requested=1, stopping=1)
    final, = select(rows, "HFINAL", 1)
    expect(final, pid=pid, round=trial, loads=4, sessions=4, releases=3, errors=0)
    return [dict(round=trial, **{key: row[key] for key in LOAD_FIELDS}) for row in loads]


def launch(run, lane, exe, app, engine, build_id, trial, hashes):
    prior = lane == "prior"
    managed = lane != "native"
    name = f"{lane}-{trial}"
    folder = run.work / "control" if prior else run.work / "cost" / name
    folder.mkdir(parents=True)
    for rel, sha in hashes.items():
        require(digest(run.work / rel) == sha, f"changed before {name}: {rel}")
    args = [str(exe)]
    trace = run.logs / (name + ".trace")
    log = run.logs / (name + ".log")
    options = {"NOVA_LIFETIME_DIR": str(folder), "NOVA_LIFETIME_ROUND": str(trial)}
    if managed:
        args.extend([engine["hostfxr"], str(app / "Game.runtimeconfig.json"), str(app / "Game.dll"), build_id])
        options.update(DOTNET_HOST_TRACE="1", DOTNET_HOST_TRACEFILE=str(trace))
    start = time.perf_counter_ns()
    with log.open("wb") as stream:
        with subprocess.Popen(args, cwd=run.work, env={**run.env, **options}, stdout=stream,
                              stderr=subprocess.STDOUT) as process:
            try:
                code = process.wait(timeout=600)
            except subprocess.TimeoutExpired as exc:
                process.kill()
                raise RuntimeError(f"{name} timeout, see {log}") from exc
    receipt = {"lane": lane, "round": trial, "argv": args, "env": options, "pid": process.pid, "exit": code,
               "processWallNs": time.perf_counter_ns() - start, "log": log.name, "logSha256": digest(log),
               "traceSha256": digest(trace) if trace.is_file() else None}
    with (run.work / "launches.jsonl").open("a", encoding="utf-8") as f:
        f.write(json.dumps(receipt) + "\n")
    print(name, code, process.pid, flush=True)
    text = log.read_text(encoding="utf-8-sig", errors="replace")
    rows = events(text)
    receipt["events"] = rows
    if prior:
        require(code == 3 and [r["event"] for r in rows] == ["GVM", "HLOAD", "HLOAD"],
                f"retired adapter did not fail before the first session: {log}")
        expect(rows[0], version=engine["version"], arch="X64", build=build_id)
        for attempt, row in enumerate(select(rows, "HLOAD", 2), 1):
            check_load(row, attempt, prior=True)
        return receipt
    require(code == 0, f"{name} failed, see {log}\n{text[-1200:]}")
    v04, = select(rows, "V04", 1)
    expect(v04, stale=3, capacity=6, required=16, written=2, bytes=16, guard=1)
    if managed:
        validate_trace(trace, engine, args, 0)
        receipt["loads"] = check_managed(rows, process.pid, trial, build_id, engine["version"])
    else:
        require(all(r["event"] in ("NALLOC", "NBUFFERS", "NFINAL", "V04") for r in rows) and not trace.exists(),
                "managed evidence on the native path")
        buffers, = select(rows, "NBUFFERS", 1)
        positive(buffers, "groupsBytes", "ioBytes")
        final, = select(rows, "NFINAL", 1)
        expect(final, pid=process.pid, round=trial, vmBefore=0, vmAfter=0, released=1, errors=0)
        allocation = [r for r in rows if r["event"] == "NALLOC"]
        require(len(allocation) <= 1, "ambiguous native allocation scope")
        receipt["allocationScope"] = allocation[0]["scope"] if allocation else None
    receipt["csv"] = {name + "/" + file: digest(folder / file) for file in ("samples.csv", "groups.csv")}
    return receipt


def measure(run, source, programs, app, engine, build_id, hashes):
    if "prior" in programs:
        control = launch(run, "prior", programs["prior"], app, engine, build_id, 1, hashes)
        write_json(run.work / "control.json", control)
    records = []
    for trial in TRIALS:
        lanes = ("native", "managed") if trial % 2 else ("managed", "native")
        for lane in lanes:
            records.append(launch(run, lane, programs[lane], app, engine, build_id, trial, hashes))
    scopes = {r["allocationScope"] for r in records if r["lane"] == "native"}
    require(len(scopes) == 1, "inconsistent native allocation scope")
    cost = run.work / "cost"
    files = {p: sha for r in records for p, sha in r["csv"].items()}
    loads = [row for record in records for row in record.get("loads", [])]
    capture = {"schema": "nova-lifetime-1", "source": "capture", "buildId": build_id,
               "runtime": engine["version"], "rounds": len(TRIALS), "warmup": WARMUP, "samples": SAMPLES,
               "nativeAllocationScope": scopes.pop(), "loads": loads, "files": files}
    require(len(files) == 12 and len(loads) == 12 and inventory(cost) == files, "incomplete or changed capture")
    write_json(cost / "capture.json", capture)
    report = run.work / "report.json"
    run("cost-check", sys.executable, "-B", source / "check_cost.py", "--input", cost,
        "--output", report, "--source", "capture")
    verified = read(report)
    require(verified["schema"] == "nova-lifetime-report-1" and len(verified["groups"]) == 54 and
            len(verified["comparisons"]) == 48, "incomplete cost check")
    for key in ("source", "buildId", "runtime", "rounds", "warmup", "samples"):
        require(verified[key] == capture[key], f"report drift: {key}")
    require(verified["manifestSha256"] == digest(cost / "capture.json") and verified["files"] == files and
            read(cost / "capture.json") == capture and all(digest(cost / p) == sha for p, sha in files.items()),
            "raw input changed after cost check")
    return records


def verify_outputs(run, source, sdk, prefixes, packages, inputs, hashes, engine, records):
    require(all(digest(ROOT / p) == sha for p, sha in inputs.items()), "source drift")
    for file in SOURCES:
        require(digest(source / file) == digest(HERE / file), f"copied source drift: {file}")
    for name, prefix in prefixes.items():
        require(inventory(prefix) == packages[name] == inventory(sdk[name]), f"{name} drift")
    for component in ("hostfxr", "coreclr"):
        require(digest(Path(engine[component])) == engine[component + "Sha256"], f"{component} drift")
    for rel, sha in hashes.items():
        require(digest(run.work / rel) == sha, f"artifact drift: {rel}")
    previous = run.work / "regression"
    checked = read(previous / "summary.json")
    for name, sha in checked["inputs"].items():
        require(digest(ROOT / name) == sha, f"02 regression source drift: {name}")
    for name, sha in checked["artifacts"].items():
        require(digest(previous / name) == sha, f"02 regression artifact drift: {name}")
    for row in checked["attempts"]:
        log = previous / "logs" / row["log"]
        require(digest(log) == row["digest"] and
                (not row["trace"] or digest(log.with_suffix(".trace")) == row["trace"]), f"02 record drift: {log}")
    all_records = ([read(run.work / "control.json")] if "Prior" in sdk else []) + records
    for row in all_records:
        log = run.logs / row["log"]
        require(digest(log) == row["logSha256"] and (not row["traceSha256"] or
                digest(log.with_suffix(".trace")) == row["traceSha256"]), f"03 record drift: {log}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("runtime", "halo", "language", "clr", "work"):
        parser.add_argument("--" + key, required=True, type=Path)
    parser.add_argument("--prior-clr", type=Path, help="optional control with the retired hostfxr adapter")
    parser.add_argument("--vs-root", type=Path, help="absolute VS 2022 installation root instead of vswhere")
    args = parser.parse_args()
    work = args.work.resolve()
    require(args.work.is_absolute() and not work.is_relative_to(ROOT), "expected an absolute external work directory")
    paths = {"Runtime": args.runtime, "Halo": args.halo, "Language": args.language, "CoreClr": args.clr}
    if args.prior_clr:
        paths["Prior"] = args.prior_clr
    prefixes = {name: path.resolve(strict=True) for name, path in paths.items()}
    for key, path in prefixes.items():
        name = "CoreClr" if key == "Prior" else key
        require((path / f"lib/cmake/Nova{name}/Nova{name}Config.cmake").is_file(), f"missing {key} package")
        require(not work.is_relative_to(path), f"output nested under {key}")
    work.mkdir(parents=True, exist_ok=False)
    run = HostBuild(work, vs_root=args.vs_root)
    source, sdk, packages, inputs = stage(run, prefixes)
    previous = regression(run, prefixes, packages)
    run("cmake-version", "cmake", "--version")
    run("cl-version", "cl")
    engine = runtime(run)
    build_id = read(sdk["Language"] / "share/NovaLanguage/manifest.json")["buildId"]
    require(previous["backend"] == engine and previous["buildId"] == build_id, "02/03 runtime or build mismatch")
    programs, app, hashes = build(run, source, sdk, prefixes, engine)
    records = measure(run, source, programs, app, engine, build_id, hashes)
    verify_outputs(run, source, sdk, prefixes, packages, inputs, hashes, engine, records)
    require(read(work / "regression/summary.json") == previous, "02 report drift")
    proof = ["inputs.json", "packages.json", "artifacts.json", "toolchain.json", "runtime.json",
             "regression/summary.json", "commands.jsonl", "launches.jsonl", "cost/capture.json", "report.json"]
    if args.prior_clr:
        proof.append("control.json")
    summary = {
        "buildId": build_id, "backend": engine, "runs": records,
        "evidence": {name: digest(work / name) for name in proof},
        "runtimeOverrides": {k: v for k, v in run.env.items() if k.upper().startswith(("COMPLUS_", "DOTNET_"))},
        "notes": [
            "Load timings include loader tracing. Attempt 1 includes first managed entry, 2 a missing method, "
            "3 recovery and 4 final managed collection. These are separate observations.",
            "V04 measures one logical operation in a real frame. Output bytes count verified payload only.",
            "Managed allocations are current-thread deltas. Null native allocation scope means unobserved.",
            "Wall-clock microbenchmarks have no release threshold or frame-rate interpretation.",
        ],
    }
    write_json(work / "summary.json", summary)
    print("LBLANG-03", build_id, "summary", digest(work / "summary.json"),
          "cost", summary["evidence"]["report.json"])


if __name__ == "__main__":
    main()

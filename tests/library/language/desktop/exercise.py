"""Exercise the packaged offline host and no-VM control. No desktop, GPU or port required."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

APP_FILES = ("Desktop.dll", "Desktop.runtimeconfig.json", "Desktop.deps.json")
ROW = re.compile(r"^(LOAD|OPEN|VIEW|STEP|RESUME|INJECT|EXCEPTION|DRAIN|END|TOTAL) (.*)$")


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def records(raw):
    items = []
    for line in raw.decode("utf-8", errors="replace").splitlines():
        match = ROW.fullmatch(line)
        if match:
            row = {}
            for field in match[2].split():
                key, sep, value = field.partition("=")
                require(sep and key and value and key not in row, f"malformed event {line}")
                row[key] = value if key == "build" or not value.isdecimal() else int(value)
            items.append((match[1], row))
    return items


def validate(events, build_id, managed, pid, modified=False):
    position = 0
    replay = []

    def expect(kind, **expected):
        nonlocal position
        require(position < len(events), f"missing {kind}")
        actual, row = events[position]
        position += 1
        require(kind == actual and all(row.get(k) == v for k, v in expected.items()),
                f"expected {kind} {expected} got {actual} {row}")
        return row

    if managed:
        expect("LOAD", status=0, stage=0)
    epochs = set()
    registrations = set()
    changed = 50 if modified else 25
    for mode, commands, views in (
        (0, [8, 9, 10], [(0, 100), (8, changed), (9, 75)]),
        (1, [63, 8], [(0, 100)]),
        (2, [9, 8, 10], [(0, 100), (9, 75), (8, changed)]),
    ):
        owner = expect("OPEN", mode=mode, start=0)
        epoch = owner["id"], owner["generation"]
        require(min(*epoch, owner["registration"]) > 0 and epoch not in epochs and
                owner["registration"] not in registrations, "reused application or registration")
        epochs.add(epoch)
        registrations.add(owner["registration"])
        for i, code in enumerate(commands):
            failed = i == 1 and mode == 1
            if i == 2:
                resume = expect("RESUME")
                require(resume["before"] > 0 and resume["after"] > resume["before"], "focus generation did not change")
            if failed:
                if managed:
                    expect("EXCEPTION", frame=2, generation=epoch[1], build=build_id,
                           type="InvalidOperationException", phase="after-stage")
                else:
                    expect("INJECT", frame=2, generation=epoch[1], phase="after-stage")
            else:
                view = expect("VIEW", frame=i + 1, command=views[i][0], opacity=views[i][1])
                replay.append(view)
            step = expect("STEP", frame=i + 1, code=code, elapsed=20 if i == 1 else 0,
                          status=9 if failed else 0, closed=1, submitted=0)
            replay.append(step)
        count = len(commands) - 1
        replay.append(expect("DRAIN", delivered=count, settled=count, cancelled=1))
        replay.append(expect("END", first=4 if mode == 1 else 0, status=9 if mode == 1 else 0,
                             frame=2 if mode == 1 else 0, released=1))
    expect("TOTAL", pid=pid, vm=int(managed), coreclr=int(managed), build=build_id, exit=0)
    require(position == len(events), "extra event")
    return replay


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    args = parser.parse_args()
    build = args.build.resolve(strict=True)
    work = args.work.resolve()
    require(args.work.is_absolute() and not work.is_relative_to(build), "use a fresh external path")
    work.mkdir(parents=True, exist_ok=False)
    summary = read(build / "summary.json")
    runtime = read(build / "runtime.json")
    require(digest(build / "runtime.json") == summary["runtime"] and
            digest(build / "artifacts.json") == summary["artifacts"], "build receipt changed")
    artifacts = read(build / "artifacts.json")
    require(all(digest(build / p) == sha for p, sha in artifacts.items()), "changed build artifact")
    staging = work / "应用 pack"
    staging.mkdir()
    targets = {"native/native.exe": "native.exe", "managed/managed.exe": "managed.exe",
               **{"app/" + name: name for name in APP_FILES}}
    for name, local in targets.items():
        shutil.copyfile(build / name, staging / local)
    fxr = Path(runtime["hostfxr"])
    clr = Path(runtime["coreclr"])
    env = {name: os.environ[name] for name in ("SystemRoot", "WINDIR", "COMSPEC")}
    env.update(PATH=str(Path(env["SystemRoot"]) / "System32"), TMP=str(work), TEMP=str(work), USERPROFILE=str(work),
               DOTNET_ROOT=str(Path(runtime["dotnet"]).parent), DOTNET_CLI_TELEMETRY_OPTOUT="1",
               DOTNET_NOLOGO="1", DOTNET_PROCESSOR_COUNT="2", DOTNET_HOST_TRACE="1")
    attempts = []

    def check():
        require(all(digest(staging / p) == artifacts[name] for name, p in targets.items()), "package changed")
        require(digest(fxr) == runtime["hostfxrSha256"] and digest(clr) == runtime["coreclrSha256"], "host drift")

    def launch(name, managed=True, missing=-1, expected_stage=0):
        check()
        argv = [staging / "native.exe"]
        if managed:
            argv = [staging / "managed.exe", fxr, staging / "Desktop.runtimeconfig.json", staging / "Desktop.dll", "Enter"]
            if missing >= 0:
                argv[missing] = "MissingEntry" if missing == 4 else work / "absent" / argv[missing].name
        log = work / (name + ".log")
        trace = work / (name + ".trace")
        with subprocess.Popen(argv, env={**env, "DOTNET_HOST_TRACEFILE": str(trace)}, cwd=work,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              creationflags=subprocess.CREATE_NO_WINDOW) as proc:
            try:
                output, _ = proc.communicate(timeout=120)
            except subprocess.TimeoutExpired:
                proc.kill()
                output, _ = proc.communicate()
                log.write_bytes(output)
                raise
        log.write_bytes(output)
        rows = records(output)
        record = {"name": name, "pid": proc.pid, "argv": [str(a) for a in argv],
                  "stage": expected_stage, "exit": proc.returncode, "digest": digest(log),
                  "trace": digest(trace) if trace.is_file() else None}
        attempts.append(record)
        with (work / "attempts.jsonl").open("a", encoding="utf-8") as file:
            file.write(json.dumps(record) + "\n")
        print(name, proc.returncode, flush=True)
        if missing >= 0:
            require(proc.returncode == 3 and len(rows) == 1 and rows[0][0] == "LOAD" and
                    rows[0][1]["status"] == 10 and rows[0][1]["stage"] == expected_stage, f"{name}: {rows}")
            return None
        require(proc.returncode == 0, f"see {log}: {output[-500:]!r}")
        if managed:
            require(trace.is_file() and "coreclr.dll" in trace.read_text("utf-8", errors="replace").casefold(),
                    "expected a real CoreCLR host trace")
        else:
            require(not trace.exists(), "native control loaded the managed host")
        return validate(rows, summary["buildId"], managed, proc.pid)

    control = launch("native", managed=False)
    require(launch("managed") == control, "native comparison failed")
    for i, name, stage in ((1, "missing-fxr", 2), (2, "missing-config", 4),
                           (3, "missing-assembly", 7), (4, "missing-entry", 7)):
        launch(name, missing=i, expected_stage=stage)
        require(launch("after-" + name) == control, f"incorrect recovery after {name}")
    check()
    result = {"build": digest(build / "summary.json"), "buildId": summary["buildId"],
              "exercise": digest(Path(__file__)), "control": control, "attempts": attempts}
    receipt = work / "summary.json"
    receipt.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print("Desktop offline", digest(receipt))


if __name__ == "__main__":
    main()

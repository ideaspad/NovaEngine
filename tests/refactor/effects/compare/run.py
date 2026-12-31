"""Install RFFX-03 once, then run a scheduled pilot or formal campaign.

Install with --prepare-only in the checkout. Run runner/run.py from the moved
installation for --prepared or --verify. Use the original SHA-256 of prepared.json
or summary.json, respectively. Acquire the exclusive device before live commands.
"""
import argparse
from hashlib import file_digest, sha256
import importlib.util
import json
import os
from pathlib import Path
import shutil
import sys


HERE = Path(__file__).resolve().parent
ROOT = next((p for p in HERE.parents if (p / "scripts/agent_claims.py").is_file()), None)
COMPOSE = HERE.parent / "compose"
TASK = "RFFX-03"
TARGETS = ("timed", "plain")
NATIVE = {"NovaGlyphs.dll", "NovaCompose.dll", "NovaFxLegacy.dll", "NovaUiBinding.dll", "NovaEffects.dll"}
GAME = {"Consumer.dll", "Consumer.runtimeconfig.json", "Consumer.deps.json", "Nova.Ui.dll",
        "Nova.Composition.dll", "Game.Types.dll", "Nova.Assets.dll", "Nova.Effects.dll"}
PACKS = {"data/catalog.json", "data/startup.pack", "data/onDemand.pack",
         "content/catalog.json", "content/startup.pack", "content/delivery.json"}
SCRIPTS = ("run", "protocol", "quality", "pixels", "monitor", "metrics")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def module(name, folder=HERE):
    spec = importlib.util.spec_from_file_location("fx03_" + name, folder / (name + ".py"))
    obj = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = obj
    spec.loader.exec_module(obj)
    return obj


def digest(path):
    # A formal run can contain multiple GB of fixed-size frame records.
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def inventory(folder):
    require(folder.is_dir(), f"missing {folder}")
    files = {}
    for path in sorted(folder.rglob("*")):
        require(not path.is_symlink() and path.resolve().is_relative_to(folder.resolve()), f"link: {path}")
        if path.is_file():
            files[path.relative_to(folder).as_posix()] = digest(path)
    return files


def encode(obj):
    return json.dumps(obj, ensure_ascii=False, sort_keys=True, allow_nan=False)


def write(path, obj):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        stream.write(encode(obj) + "\n")
    return digest(path)


def read(path, pin=None):
    raw = path.read_bytes()
    require(pin is None or sha256(raw).hexdigest() == pin, f"wrong pin: {path}")
    return json.loads(raw)


def reserve(path, *inputs):
    out = path.resolve()
    require(not os.path.lexists(path) and not out.exists() and
            not any(out.is_relative_to(p) for p in (ROOT, *inputs) if p), "expected a fresh isolated output")
    out.mkdir(parents=True)
    return out


def scripts():
    return {key + ".py": (COMPOSE if key == "pixels" and not (HERE / "pixels.py").is_file() else HERE)
            / (key + ".py") for key in SCRIPTS}


def check_install(manifest):
    apps = manifest["apps"]
    require(manifest["task"] == TASK and set(apps) == set(TARGETS), "wrong installation")
    for app in apps.values():
        require(set(app) == NATIVE | GAME | PACKS, "incomplete runtime or unexpected source files")
        require(app["Consumer.dll"] == manifest["buildId"] and app["data/catalog.json"] == manifest["contentRevision"]
                and app["content/catalog.json"] == manifest["gpu"]["contentRevision"]
                and app["content/delivery.json"] == manifest["gpu"]["delivery"], "wrong runtime identity")
    differences = {k for k, v in apps["plain"].items() if apps["timed"][k] != v}
    require(differences == {"NovaCompose.dll"}, "only the direct host may differ")
    require({name: digest(path) for name, path in scripts().items()} == manifest["runner"], "driver changed")


def prepare(out, args):
    require(ROOT is not None, "preparation requires the project checkout")
    runner = out / "runner"
    runner.mkdir()
    for key, path in scripts().items():
        shutil.copyfile(path, runner / key)
    types = args.types or module("prepare_cards", HERE.parents[1]).prepare(out / "cards", str(args.dotnet11))
    native = module("build").build(out / "native", args.vs_root, args.dxc, args.ui_root)
    managed = module("managed").build(out / "managed", args.dotnet, types, args.ui_root)
    fixture = module("fixture", COMPOSE).prepare(out / "fixture", types, managed["buildId"])
    apps = {}
    for target in TARGETS:
        app = out / "runtime" / target
        shutil.copytree(out / "managed/app", app)
        shutil.copytree(out / "native" / target / "bin", app, dirs_exist_ok=True)
        shutil.copytree(out / "fixture/bundle/delivery", app / "data")
        shutil.copytree(out / "fixture/gpu", app / "content")
        apps[target] = inventory(app)
        expected = dict(managed["files"], **native[target]["bin"])
        for folder, source in (("data", "files"), ("content", "textures")):
            expected.update({folder + "/" + k: v for k, v in fixture[source].items()})
        require(apps[target] == expected, "deployment does not match build outputs")
    reports = ["native/report.json", "managed/summary.json", "fixture/summary.json"]
    if not args.types:
        reports.append("cards/prepared.json")
    manifest = dict(task=TASK, apps=apps, runner=inventory(runner), dotnet=digest(args.dotnet),
                    buildId=managed["buildId"], contentRevision=fixture["contentRevision"], gpu=fixture["gpu"],
                    reports={key: digest(out / key) for key in reports})
    check_install(manifest)
    return write(out / "prepared.json", manifest)


def plan(protocol, profile):
    return dict(profile=profile, quality=protocol.quality_runs(), runs=protocol.schedule(profile))


def command(dotnet, app, destination, manifest, item):
    return [str(dotnet), "Consumer.dll", "--input", str(app / "data"), "--content", str(app / "content"),
            "--compatibility", manifest["gpu"]["compatibility"], "--delivery", manifest["gpu"]["delivery"],
            "--build-id", manifest["buildId"], "--revision", manifest["contentRevision"], "--out", str(destination),
            "--mode", item.get("mode", "cost"), "--variant", item["side"], "--timed", str(int(item["target"] == "timed")),
            "--warmup", str(item.get("warmup", 0)), "--seconds", str(item.get("seconds", 0))]


def observation(samples, item, log):
    timed = item["target"] == "timed"
    if "mode" in item:
        require(not samples, "unexpected quality monitor")
        return {}
    require(len(samples) >= 2 and samples[0]["point"] == "before" and samples[-1]["point"] == "after"
            and samples[0]["end"] <= log["begin"] <= log["end"] <= samples[-1]["start"], "bad monitor brackets")
    during = samples[1:-1]
    require(timed == bool(during), "expected polling only in timed runs")
    previous = log["begin"]
    errors = []
    for sample in during:
        point = sample["process"]
        require(sample["point"] == "during" and point["pid"] == log["pid"]
                and previous <= sample["start"] <= point["begin"] <= point["end"] <= sample["end"] <= log["end"],
                "wrong process or monitor interval")
        previous = sample["end"]
        for field in ("workingSet", "peakWorkingSet", "privateBytes", "handles"):
            value = point[field]
            failure = "GetProcessHandleCount" if field == "handles" else "GetProcessMemoryInfo"
            unavailable = failure in point["errors"] or "OpenProcess" in point["errors"]
            require((value is None) if unavailable else (type(value) is int and value >= 0), "bad process counter")
        if point["errors"]:
            errors.append(dict(qpc=point["begin"], errors=point["errors"]))
    cpu = [s["cpu100ns"] for s in samples]
    busy = []
    for x, y in zip(cpu, cpu[1:]):
        if x and y and y["total"] > x["total"]:
            busy.append(round(100 * (1 - (y["idle"] - x["idle"]) / (y["total"] - x["total"])), 3))
    return dict(during=len(during), processErrors=errors, systemBusyPercent=busy,
                gpuUnavailable=sum(not s["gpu"].get("devices") for s in samples))


def check_session(out, manifest, machine, section, item, previous):
    name = item["name"]
    folder = out / section / name
    logs = out / "logs" / name
    record = read(logs / "command.json")
    meta = read(folder / "evidence.json")
    cwd = Path(record["cwd"])
    expected = command(record["command"][0], cwd, cwd.parents[1] / section / name, manifest, item)
    require(cwd.name == item["target"] and record["command"] == expected and record["exit"] == 0,
            f"{name}: invocation mismatch")
    require(record["pid"] == meta["processId"] and machine["frequency"] == meta["frequency"]
            and previous <= record["begin"] <= meta["begin"] <= meta["end"] <= record["end"],
            f"{name}: process or clock mismatch")
    require(meta["buildId"] == manifest["buildId"] and meta["contentRevision"] == manifest["contentRevision"],
            f"{name}: wrong package")
    frames = meta["frames"] if section == "runs" else len(meta["frames"])
    console = dict(mode=item.get("mode", "cost"), variant=item["side"], timed=item["target"] == "timed",
                   closed=True, frames=frames)
    require(encode(read(logs / "stdout.log")) == encode(console), f"{name}: incomplete game")
    samples = [json.loads(row) for row in (logs / "system.jsonl").read_bytes().splitlines()]
    return record["end"], observation(samples, item, record)


def check_plan(out, protocol, profile):
    expected = plan(protocol, profile)
    require(encode(read(out / "schedule.json")) == encode(expected), "schedule changed")
    return expected


def compare(out, prepared_pin, profile, *, replay):
    manifest = read(out / "prepared.json", prepared_pin)
    check_install(manifest)
    protocol = module("protocol")
    schedule = check_plan(out, protocol, profile)
    machine = read(out / "machine.json")
    for key in TARGETS:
        require(inventory(out / "runtime" / key) == manifest["apps"][key], f"changed {key} app")
    end = 0
    observations = {}
    for section in ("quality", "runs"):
        require({p.name for p in (out / section).iterdir()} == {s["name"] for s in schedule[section]},
                f"unexpected {section} sessions")
        for item in schedule[section]:
            end, observations[item["name"]] = check_session(out, manifest, machine, section, item, end)

    verified = module("quality").verify(out)
    protocol.require_quality(verified)
    require(encode(verified) == encode(read(out / "quality.json")), "quality report changed")
    costs = module("metrics").verify(out)
    require(costs["profile"] == profile and costs["winner"] is None, "unexpected cost decision")
    if replay:
        require(encode(costs) == encode(read(out / "metrics.json")), "cost report changed")
    else:
        write(out / "metrics.json", costs)
    records = ("machine.json", "schedule.json", "quality.json", "metrics.json", "progress.jsonl")
    return dict(task=TASK, prepared=prepared_pin, profile=profile, observations=observations,
                reports={name: digest(out / name) for name in records}, logs=inventory(out / "logs"),
                quality=inventory(out / "quality"), matched=costs["workloadMatched"],
                gpuComplete=costs["gpuComplete"], fullComparison=costs["fullComparison"], winner=None)


def verify(out, pin):
    archived = read(out / "summary.json", pin)
    checked = compare(out, archived["prepared"], archived["profile"], replay=True)
    require(encode(checked) == encode(archived), "observations differ from archive")


def execute(out, prepared, pin, dotnet, profile):
    manifest = read(prepared / "prepared.json", pin)
    check_install(manifest)
    require(digest(dotnet) == manifest["dotnet"], "wrong dotnet executable")
    protocol = module("protocol")
    monitor = module("monitor")
    schedule = plan(protocol, profile)
    machine = monitor.machine(out)
    write(out / "machine.json", machine)
    write(out / "schedule.json", schedule)
    shutil.copyfile(prepared / "prepared.json", out / "prepared.json")
    for key in TARGETS:
        app = out / "runtime" / key
        shutil.copytree(prepared / "runtime" / key, app)
        require(inventory(app) == manifest["apps"][key], f"changed {key} app")
    root = str(dotnet.parent)
    windows = os.environ["SystemRoot"]
    env = dict(os.environ, DOTNET_ROOT=root, DOTNET_ROOT_X64=root, DOTNET_NOLOGO="1", DOTNET_CLI_TELEMETRY_OPTOUT="1",
               PATH=os.pathsep.join((root, str(Path(windows) / "System32"), windows)))

    def progress(event, name):
        row = encode(dict(utc=monitor.utc(), event=event, name=name, freeBytes=shutil.disk_usage(out).free))
        with (out / "progress.jsonl").open("a", encoding="utf-8") as stream:
            print(row, file=stream)
        print(row, flush=True)

    last = 0
    metrics = module("metrics")
    for section in ("quality", "runs"):
        (out / section).mkdir()
        for item in schedule[section]:
            name = item["name"]
            progress("start", name)
            tmp = out / "temp" / name
            tmp.mkdir(parents=True)
            env.update(TMP=str(tmp), TEMP=str(tmp), TMPDIR=str(tmp), DOTNET_CLI_HOME=str(tmp),
                       APPDATA=str(tmp / "Roaming"), LOCALAPPDATA=str(tmp / "Local"))
            app = out / "runtime" / item["target"]
            folder = out / section / name
            argv = command(dotnet, app, folder, manifest, item)
            monitor.execute(out / "logs" / name, argv, app, env, item, machine)
            last, _ = check_session(out, manifest, machine, section, item, last)
            if section == "runs":
                # During a formal campaign keep heavy analysis outside the measured sequence.
                if profile == "smoke":
                    metrics.measure(folder, item)
                else:
                    metrics.metadata(folder, item)
            progress("closed", name)
        if section == "quality":
            quality = module("quality").verify(out)
            write(out / "quality.json", quality)
            protocol.require_quality(quality)
            progress("accepted", "quality")
    progress("closed", "capture")
    return write(out / "summary.json", compare(out, pin, profile, replay=False))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--prepare-only", action="store_true")
    mode.add_argument("--prepared", type=Path)
    mode.add_argument("--verify", type=Path)
    plan_type = parser.add_mutually_exclusive_group()
    plan_type.add_argument("--pilot", action="store_true")
    plan_type.add_argument("--formal", action="store_true")
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--types", type=Path)
    source.add_argument("--dotnet11", type=Path)
    for name in ("out", "dotnet", "vs-root", "dxc", "ui-root"):
        parser.add_argument("--" + name, type=Path)
    parser.add_argument("--pin")
    args = parser.parse_args(argv)
    if bool(args.formal or args.pilot) != bool(args.prepared):
        parser.error("use --pilot or --formal with --prepared only")
    if args.prepare_only:
        if args.pin or not (args.vs_root and (args.types or args.dotnet11)):
            parser.error("--prepare-only needs --vs-root and either --types or --dotnet11, without --pin")
    elif not args.pin or any((args.vs_root, args.ui_root, args.dxc, args.types, args.dotnet11)):
        parser.error("provide an archive pin without any build options")
    if args.verify:
        if args.out or args.dotnet:
            parser.error("--verify is read-only, without --out and --dotnet")
        verify(args.verify.resolve(strict=True), args.pin)
        print("Verified", args.pin)
        return
    if not args.out or not args.dotnet:
        parser.error("--out and --dotnet are required")
    for name, value in vars(args).items():
        if name != "out" and isinstance(value, Path):
            setattr(args, name, value.resolve(strict=True))
    out = reserve(args.out, args.prepared, args.dotnet.parent, args.ui_root, args.vs_root,
                  args.types and args.types.parent, args.dotnet11 and args.dotnet11.parent)
    if args.prepare_only:
        print(out / "prepared.json", prepare(out, args))
    else:
        profile = "full" if args.formal else "smoke"
        print(out / "summary.json", execute(out, args.prepared, args.pin, args.dotnet, profile))


if __name__ == "__main__":
    main()

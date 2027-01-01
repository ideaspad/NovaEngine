"""PLTYPE-03 controlled comparison on the two installed-SDK pack builds."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import platform
import shutil
from statistics import median
import subprocess
import sys
from time import perf_counter_ns
from zipfile import ZipFile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
TOOLS = ROOT / "tools/binding_generator"
sys.path[:0] = [str(HERE), str(TOOLS), str(ROOT / "tools/asset_baker")]
import adapter
from nova_baker.ref_delivery import build_delivery
from nova_baker.source_json import parse
import project_build
import project_sdk


GAMES = ("Starfall", "Starport")
VALUES = {"Starfall": ("ship", "speed", 40, 64), "Starport": ("launch", "width", 378, 460)}
READERS = ("specialized", "generic")
LINKER_PIN = "134764dcc75bf66ab8e69ac8326eeb580df4ed6ac149a997db5e94bf38c38e45"
# Preserve the original failure on the first libraries-only installation. An
# updated SDK must start under ordinary ILLink settings, without exceptions.
BASELINE_PIN = "04ed3916f23ccf8ca9c98d442f975c0bf9ff58ecee19fe6f418652b1a0a121c9"
BIN = Path("bin/Release/net10.0")
READER = "Nova.Assets.dll"
PROVIDER = "Game.Types.dll"


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def save(path, value):
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False, default=str) + "\n", encoding="utf-8")


def inventory(directory):
    return {p.name: {"bytes": p.stat().st_size, "sha256": digest(p)} for p in sorted(directory.glob("*.dll"))}


def medians(rows, keys):
    return {key: median(row[key] for row in rows) for key in keys}


def check_reader(info, mode):
    """Apply the RFLOAD package contract to the measured assembly, including private methods."""
    require(info["loader"] == ["Decode"], f"Unexpected pack PreviewLoader methods {info['loader']}")
    require(set(info["store"]) == {"Parse", "CheckName", "ValidRect", "ValidateImage"}
            and "Snapshot" not in info["nested"], f"Project access in pack SourceStore {info}")
    require(("Game.Types" in info["references"]) == (mode == "specialized"), info["references"])


def new_output(path, *inputs):
    out = path.resolve()
    require(not any(out.is_relative_to(root.resolve()) for root in (ROOT, *inputs)),
            "Choose an output outside the checkout, inputs and SDK.")
    out.mkdir(parents=True, exist_ok=False)
    return out


class Run:
    def __init__(self, args):
        self.dotnet = args.dotnet.resolve(strict=True)
        self.sdk = args.sdk.resolve(strict=True)
        self.pin = project_sdk.verify(self.sdk)["installPin"]
        self.runtime = self.dotnet.parent / "shared/Microsoft.NETCore.App/10.0.16"
        require(self.runtime.is_dir() and digest(args.linker) == LINKER_PIN, "Expected pinned .NET/ILLink 10.0.16")
        self.builds = args.builds.resolve(strict=True)
        self.out = new_output(args.out, self.sdk, self.builds, self.dotnet.parent)
        self.env = project_build._environment(self.out, self.dotnet)
        (self.out / "logs").mkdir()
        (self.out / "offline").mkdir()
        save(self.out / "global.json", {"sdk": {"version": "10.0.405", "rollForward": "disable"}})
        with ZipFile(args.linker) as package:
            for item in package.namelist():
                if item.startswith("tools/net/") and not item.endswith("/"):
                    package.extract(item, self.out / "linker")
        self.linker = self.out / "linker/tools/net/illink.dll"
        self.info = {}
        self.packs = {}
        self.hosts = {}
        self.metadata = {}

    def execute(self, label, args, expected=(0,), *, diagnostics=False):
        cmd = list(map(str, args))
        start = perf_counter_ns()
        proc = subprocess.run(cmd, cwd=self.out, env=self.env, capture_output=True, timeout=300,
                              encoding="utf-8", errors="replace")
        ms = (perf_counter_ns() - start) / 1e6
        path = self.out / "logs" / (label + ".json")
        save(path, dict(argv=cmd, cwd=self.out, exit=proc.returncode, ms=ms, stdout=proc.stdout, stderr=proc.stderr))
        require(proc.returncode in expected, f"Unexpected exit {proc.returncode}. See {path}")
        return (proc.stdout + "\n" + proc.stderr if diagnostics else proc.stdout), ms

    def verify(self, game, folder, suffix, pin=None, broken=False):
        cmd = [sys.executable, "-I", "-B", "-S", "-X", "utf8", TOOLS / "project_types.py", "--verify", folder]
        if pin:
            cmd += ["--pin", pin]
        result = json.loads(self.execute(game + "-" + suffix, cmd, (2,) if broken else (0,))[0])
        if broken:
            error = result["error"]
            require(error["code"] == "file_mismatch" and "bin/Game.Types.dll" in error["reason"], error)
            return error
        require(result["namespace"] == game.lower() and result["profile"] == "pack"
                and result["sdkPin"] == self.pin and result["dotnet"] == "10.0.405", result)
        return result

    def prepare(self, game):
        build = self.builds / game
        info = self.verify(game, build, "verify")
        self.info[game] = info
        dest = self.out / game / "cook"
        dest.parent.mkdir()
        receipt = build_delivery(build / "project", dest, target="windows", abi=1,
                                 build_id=digest(build / "bin/Game.Factory.dll"), types_sha256=info["digest"])
        self.packs[game] = [dest / "delivery", receipt["contentRevision"], receipt["buildId"]]
        return dict(build=info, receipt=receipt, deliveryBytes=sum(p.stat().st_size for p in (dest / "delivery").iterdir()))

    def compile(self, label, project, cold=False):
        args = [self.dotnet, "build", project, "-c", "Release", "--disable-build-servers", "-m:1", "-v:q",
                "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
                "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false"]
        args += ["--source", self.out / "offline"] if cold else ["--no-restore"]
        return self.execute(label, args)[1]

    def build(self, game, mode, trial):
        generic = mode == "generic"
        directory = self.out / game / mode / str(trial)
        label = f"{game}-{mode}-{trial}"
        build = self.builds / game
        peer = self.builds / next(g for g in GAMES if g != game)
        project = adapter.reader_project(directory / "reader", self.sdk, build, generic)
        reader = project.parent / BIN / READER
        row = dict(coldMs=self.compile(label + "-cold", project, True))
        original = digest(reader)
        stamp = reader.stat().st_mtime_ns
        if not generic:
            require(original == digest(build / "bin" / READER), "Specialized build drifted from the production DLL")
        row["noopMs"] = self.compile(label + "-noop", project)
        require(reader.stat().st_mtime_ns == stamp and digest(reader) == original, "Unexpected no-op rebuild")
        for name, source in (("changed", peer), ("restored", build)):
            adapter.bind_types(project.parent, source, generic)
            row[name + "Ms"] = self.compile(label + "-" + name, project)
            expected = original if generic else digest(source / "bin" / READER)
            require(digest(reader) == expected, f"Unexpected {label} {name} result")
            require((reader.stat().st_mtime_ns == stamp) == generic, f"Unexpected {label} {name} write")
            row[name + "Sha256"] = digest(reader)
        if trial == 0:
            host = adapter.probe_project(directory / "host", build, reader, game, generic)
            self.compile(label + "-host", host, True)
            app = host.parent / BIN
            self.hosts[game, mode] = app
            for name in adapter.ASSEMBLIES:
                path = reader if name == "Nova.Assets" else build / "bin" / (name + ".dll")
                require(digest(app / path.name) == digest(path), f"Host copied a different {name}")
            self.metadata[game, mode] = self.inspect(label, app, mode)
        require(original == digest(self.hosts[game, mode] / READER), "Reader changed across trials")
        return row

    def inspect(self, label, app, mode):
        text, _ = self.execute(label + "-inspect", [self.dotnet, "--fx-version", self.runtime.name,
                                                    app / "Probe.dll", "--inspect", app / READER])
        info = json.loads(text)
        check_reader(info, mode)
        return info

    def launch(self, label, app, game, iterations=0, *, failure=None, omitted=None, pack=None, edited=False):
        args = [omitted] if omitted else [*(pack or self.packs[game]), iterations]
        text, ms = self.execute(label, [self.dotnet, "--fx-version", self.runtime.name, app / "Probe.dll", *args],
                                (2,) if failure else (0,))
        row = json.loads(text)
        if failure:
            require(row == dict(zip(("code", "file", "path"), failure, strict=True)), f"{label} reported {row}")
            return row
        require(row["digest"] == self.info[game]["digest"] and row["instances"] == 2
                and row["value"] == VALUES[game][3 if edited else 2], row)
        return dict(row, wallMs=ms)

    def value_change(self, game):
        # Repackage one value without touching any build inputs or invoking dotnet build.
        project = shutil.copytree(self.builds / game / "project", self.out / game / "edited")
        asset, field, old, new = VALUES[game]
        path = project / "Assets" / (asset + ".json")
        doc = parse(path.read_bytes())
        address = ("children", 0, "components", 0, "fields", field)
        path.write_bytes(doc.replace(address, str(new).encode("ascii")).raw)
        dest = self.out / game / "edited-pack"
        receipt = build_delivery(project, dest, target="windows", abi=1, build_id=self.packs[game][2],
                                 types_sha256=self.info[game]["digest"])
        require(receipt["contentRevision"] != self.packs[game][1], "Value edit did not change content")
        pack = [dest / "delivery", receipt["contentRevision"], receipt["buildId"]]
        results = {}
        for mode in READERS:
            app = self.hosts[game, mode]
            before = inventory(app)
            results[mode] = self.launch(f"{game}-{mode}-edit", app, game, pack=pack, edited=True)
            require(inventory(app) == before, "Value edit changed deployed code")
        return dict(address=address, before=old, after=new, receipt=receipt, observed=results)

    def link(self, label, app, dest, extra):
        cmd = [self.dotnet, self.linker, "-d", app, "-d", self.runtime, "--action", "skip",
               "--trim-mode", "skip", "--action", "link", "Game.Types", "--skip-unresolved", "false",
               "--deterministic", "-out", dest, *extra]
        warnings = self.execute(label, cmd, diagnostics=True)[0]
        require((dest / PROVIDER).is_file(), "ILLink did not emit Game.Types")
        return [line for line in warnings.splitlines() if "warning" in line.lower()]

    def omit_type(self, game):
        folder = self.out / game
        descriptor = folder / "omit.xml"
        descriptor.write_text('<linker><assembly fullname="Game.Types">'
                              '<type fullname="Nova.Declarations.Catalog" preserve="nothing">'
                              '<method name="get_Fields"/></type></assembly></linker>', encoding="utf-8")
        broken = folder / "omitted"
        build = self.builds / game
        self.link(game + "-omit", build / "bin", broken, ["-x", descriptor])
        candidate = shutil.copytree(build, folder / "broken-candidate")
        shutil.copyfile(broken / PROVIDER, candidate / "bin" / PROVIDER)
        pin = self.info[game]["pin"]
        error = self.verify(game, candidate, "reject-omission", pin, broken=True)
        shutil.copyfile(build / "bin" / PROVIDER, candidate / "bin" / PROVIDER)
        self.verify(game, candidate, "restored-provider", pin)
        return dict(rejected=error, omitted=inventory(broken), restoredPin=pin)

    def faults(self, game, mode):
        app = self.hosts[game, mode]
        peer = next(g for g in GAMES if g != game)
        label = f"{game}-{mode}"
        mismatch = ("incompatible_catalog", "catalog.json", "/declarations/sha256")
        foreign = self.launch(label + "-foreign-pack", app, peer, failure=mismatch)
        alternate = shutil.copytree(app, self.out / game / mode / "alternate")
        shutil.copyfile(self.hosts[peer, mode] / READER, alternate / READER)
        swap = self.launch(label + "-foreign-reader", alternate, game,
                           failure=mismatch if mode == "specialized" else None)
        omitted = shutil.copytree(app, self.out / game / mode / "missing")
        shutil.copyfile(self.out / game / "omitted" / PROVIDER, omitted / PROVIDER)
        table = json.loads((self.builds / game / "types.json").read_bytes())
        component, = [t["managedType"] for t in table["types"] if t["origin"] == "managed"]
        lost = self.launch(label + "-missing", omitted, game, omitted=component,
                           failure=("missing_type", PROVIDER, component))
        return dict(foreignPack=foreign, foreignReader=swap, omittedType=lost)

    def trim(self, game, mode, strategy):
        app = self.hosts[game, mode]
        folder = self.out / game / mode / strategy
        folder.mkdir()
        dest = folder / "app"
        label = f"{game}-{mode}-{strategy}"
        flags = ["-a", app / "Probe.dll", "all", "--action", "copy", "Probe",
                 "--action", "link", "Nova.Assets", "--action", "link", "Game.Factory",
                 "--action", "link", "Nova.SceneAssets"]
        if strategy != "plain":
            flags += ["--keep-metadata", "parametername"]
        if strategy == "preserve":
            descriptor = folder / "anonymous.xml"
            descriptor.write_text('<linker><assembly fullname="Nova.Assets">'
                                  '<type fullname="&lt;&gt;f__AnonymousType*" preserve="all"/>'
                                  '</assembly></linker>', encoding="utf-8")
            flags += ["-x", descriptor]
        warnings = self.link(label + "-link", app, dest, flags)
        for file in ("Probe.deps.json", "Probe.runtimeconfig.json", "Nova.Language.dll", "Nova.Scene.dll"):
            shutil.copyfile(app / file, dest / file)
        require(inventory(dest).keys() == inventory(app).keys(), "ILLink did not emit the whole measured set")
        metadata = self.inspect(label, dest, mode)
        receipt = build_delivery(self.builds / game / "project", folder / "cook", target="windows", abi=1,
                                 build_id=digest(dest / "Game.Factory.dll"), types_sha256=self.info[game]["digest"])
        # Keep the original serializer failure reproducible. This is a tested
        # limitation of this SDK, not an endorsement of a broken release.
        failure = None
        if self.pin == BASELINE_PIN:
            require(any("IL2026" in line and "PackReader.Materialize" in line for line in warnings),
                    "Expected the original serializer diagnostic")
            failure = {"plain": ("NotSupportedException", READER, "PackReader.Materialize"),
                       "parameterNames": ("invalid_declarations", "nova.project.json", "/declarations")}.get(strategy)
        else:
            require(not warnings, f"Unexpected ILLink warning in {label}: {warnings}")
        pack = [folder / "cook/delivery", receipt["contentRevision"], receipt["buildId"]]
        result = self.launch(label, dest, game, failure=failure, pack=pack)
        return dict(loaded=failure is None, result=result, warnings=warnings, binaries=inventory(dest), metadata=metadata,
                    contentRevision=receipt["contentRevision"], buildId=receipt["buildId"])


def order(index):
    # Alternate both readers within each game. Keep independent, fresh output
    # directories on each build trial and never run competing trials in parallel.
    for i, game in enumerate(GAMES):
        for mode in (READERS if (index + i) % 2 == 0 else reversed(READERS)):
            yield game, mode


def measure(args):
    require(min(args.trials, args.launches, args.iterations) > 0, "Sample counts must be positive")
    run = Run(args)
    sdk = run.execute("sdk", [run.dotnet, "--version"])[0].strip()
    require(sdk == "10.0.405", sdk)
    report = dict(schema="nova.play.reader-comparison.v1", sdkPin=run.pin, dotnet=sdk,
                  runtime=run.runtime.name, os=platform.platform(), machine=platform.machine(),
                  python=sys.version, linkerPackage=LINKER_PIN, linkerDll=digest(run.linker), args=vars(args),
                  harness={file: digest(HERE / file) for file in ("Probe.cs", "adapter.py", "run.py")},
                  games={game: run.prepare(game) for game in GAMES})
    games = report["games"]
    for game, mode in order(0):
        games[game][mode] = dict(builds=[], launches=[], parses=[])
    for trial in range(args.trials):
        for game, mode in order(trial):
            games[game][mode]["builds"].append(run.build(game, mode, trial))
            print(f"Built {game} {mode} {trial + 1}/{args.trials}", flush=True)
        save(run.out / "measurement.json", report)

    for mode in READERS:
        readers = {digest(run.hosts[game, mode] / READER) for game in GAMES}
        require(len(readers) == (1 if mode == "generic" else 2), "Cross-project reader identity mismatch")
    for sample in range(args.launches):
        for game, mode in order(sample):
            arm = games[game][mode]
            app = run.hosts[game, mode]
            label = f"{game}-{mode}-{sample}"
            arm["launches"].append(run.launch(label + "-launch", app, game))
            arm["parses"].append(run.launch(label + "-parse", app, game, args.iterations))
    save(run.out / "measurement.json", report)

    strategies = ("plain", "parameterNames", "preserve") if run.pin == BASELINE_PIN else ("plain",)
    summary = {}
    for game in GAMES:
        games[game]["valueChange"] = run.value_change(game)
        games[game]["omission"] = run.omit_type(game)
        for mode in READERS:
            arm = games[game][mode]
            app = run.hosts[game, mode]
            arm["metadata"] = run.metadata[game, mode]
            arm["binaries"] = inventory(app)
            arm["faults"] = run.faults(game, mode)
            arm["trim"] = {key: run.trim(game, mode, key) for key in strategies}
            arm["retry"] = run.launch(f"{game}-{mode}-retry", app, game)
            require(arm["binaries"] == inventory(app), "Last good deployment was modified")
            trimmed = arm["trim"]["plain"]
            summary[game + "/" + mode] = {
                **medians(arm["builds"], ["coldMs", "noopMs", "changedMs", "restoredMs"]),
                **medians(arm["launches"], ["wallMs", "startupMs", "startupBytes"]),
                **medians(arm["parses"], ["decodeUs", "bytesPerDecode"]),
                "readerBytes": arm["binaries"][READER]["bytes"],
                "sixDllBytes": sum(arm["binaries"][name + ".dll"]["bytes"] for name in adapter.ASSEMBLIES),
                "probeBytes": arm["binaries"]["Probe.dll"]["bytes"],
                "plainTrimLoads": trimmed["loaded"],
                "linkedReaderBytes": trimmed["binaries"][READER]["bytes"],
                "linkedSixDllBytes": sum(trimmed["binaries"][name + ".dll"]["bytes"] for name in adapter.ASSEMBLIES),
            }
            save(run.out / "measurement.json", report)
        run.verify(game, run.builds / game, "final", run.info[game]["pin"])
    project_sdk.verify(run.sdk, run.pin)
    save(run.out / "summary.json", summary)
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("sdk", "builds", "out", "dotnet", "linker"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--trials", type=int, default=3)
    parser.add_argument("--launches", type=int, default=7)
    parser.add_argument("--iterations", type=int, default=100)
    measure(parser.parse_args())

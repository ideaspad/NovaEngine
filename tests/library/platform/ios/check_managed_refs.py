"""Compile the iOS C# sources against local reference packs, without publishing or running iOS."""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET
import zipfile

ROOT = Path(__file__).resolve().parents[4]
# Exact reference packs used by this handoff. A coordinated upgrade can pass
# independent replacement pins without relying on an archive's own metadata.
NET_PIN = "a77bf9e3cd00f9872931e4bc510edf7130a9cbb9c1975cfadcd83c66c3d95819"
IOS_PIN = "d095de949ca69e9f4f8ce0bde469f4bcc8f8df7677f4b2662e9f449c1972369b"


def digest(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def unpack_refs(pack: Path, pin: str, target: Path, expected_id: str, major: int) -> dict:
    """Copy only reference DLLs from the supplied SDK package, never build targets or tools."""
    data = pack.read_bytes()
    if hashlib.sha256(data).hexdigest() != pin:
        raise ValueError(f"reference pack SHA-256 mismatch: {expected_id}")
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        spec, = [name for name in archive.namelist() if name.endswith(".nuspec")]
        metadata = ET.fromstring(archive.read(spec)).find("{*}metadata")
        if metadata is None:
            raise ValueError(f"missing package metadata: {expected_id}")
        name = metadata.findtext("{*}id", "")
        version = metadata.findtext("{*}version", "")
        if name.lower() != expected_id or not version.startswith(f"{major}."):
            raise ValueError(f"expected {expected_id} {major}.x, found {name} {version}")
        count = 0
        for entry in archive.infolist():
            match = re.fullmatch(r"ref/net10\.0/([A-Za-z0-9_.-]+\.dll)", entry.filename)
            if match:
                with (target / match[1]).open("xb") as stream:
                    stream.write(archive.read(entry))
                count += 1
        if not count:
            raise ValueError(f"no net10.0 references in {name}")
    return {"id": name, "version": version, "sha256": pin, "references": count}


def check(work: Path, net_pack: Path, ios_pack: Path, *, net_pin=NET_PIN, ios_pin=IOS_PIN) -> dict:
    work = work.resolve()
    if work.is_relative_to(ROOT):
        raise ValueError("use a new output directory outside the checkout")
    work.mkdir(parents=True, exist_ok=False)
    refs = work / "refs"
    refs.mkdir()
    packs = [
        unpack_refs(net_pack, net_pin, refs, "microsoft.netcore.app.ref", 10),
        unpack_refs(ios_pack, ios_pin, refs, "microsoft.ios.ref.net10.0_27.0", 27),
    ]
    env = dict(os.environ, DOTNET_CLI_HOME=str(work / "home"), DOTNET_CLI_TELEMETRY_OPTOUT="1",
               DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true")

    def run(label, *command, reject=None):
        proc = subprocess.run(command, cwd=work, env=env, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, timeout=120)
        log = work / f"{label}.log"
        log.write_bytes(proc.stdout)
        output = proc.stdout.decode("utf-8", errors="replace")
        if reject is None and proc.returncode != 0:
            raise RuntimeError(f"{label} failed, see {log}\n{output}")
        if reject and (proc.returncode == 0 or reject not in output):
            raise RuntimeError(f"expected {reject}, see {log}")
        return output.strip()

    version = run("version", "dotnet", "--version")
    sdks = run("sdks", "dotnet", "--list-sdks")
    installed = re.search(rf"^{re.escape(version)} \[(.+)\]\r?$", sdks, re.MULTILINE)
    if not installed:
        raise RuntimeError(f"cannot locate Roslyn for SDK {version}")
    compiler = Path(installed[1]) / version / "Roslyn/bincore/csc.dll"
    # A response file keeps the command below the Windows command line limit.
    (work / "refs.rsp").write_text("".join(f"/reference:refs/{p.name}\n" for p in sorted(refs.glob("*.dll"))),
                                   encoding="utf-8")
    project = ROOT / "tests/library/metadata"
    run("halo", sys.executable, "-I", "-B", ROOT / "tools/binding_generator/library_metadata.py",
        "--platform", "ios", "--project", project / "halo.json", "--history", project / "history.json",
        "--references", project / "references.json", "--out", "halo")
    sdk = ROOT / "sdk/csharp"
    description = work / "halo/description.json"
    # This identity is local to the type check. Only a built native SDK can issue its real build ID.
    identity = hashlib.sha256(b"host-only:" + description.read_bytes()).hexdigest()
    run("language", sys.executable, "-I", "-B", sdk / "generate.py", "--abi", sdk / "abi.json",
        "--description", description, "--digest", digest(description), "--platform", "ios",
        "--build-id", identity, "--out", "language")

    probe = ROOT / "probes/library_managed"
    app = ROOT / "engine/modules/managed/ios/AppDelegate.cs"
    game = [ROOT / "tests/library/platform/project/Game.cs", sdk / "Nova.Language.cs",
            work / "language/Nova.Language.g.cs"]
    command = ["dotnet", compiler, "/noconfig", "/nostdlib", "/unsafe", "/nullable:enable",
               "/warnaserror+", "/target:exe", "/optimize+", "/deterministic+", "@refs.rsp"]
    # Reproduce the historical binding failure outside the tree before compiling the real source.
    wrong = work / "BadDelegate.cs"
    wrong.write_text(app.read_text("utf-8").replace("void WillResignActive(", "void OnResignActive("),
                     encoding="utf-8")
    run("bad-override", *command, "/define:IOS", "/out:bad.dll", wrong, *game, reject="CS0115")
    outputs = {}
    for label, sources in (
        ("probe", [probe / "ios/Program.cs", probe / "shared/Transport.cs"]),
        ("development", [app, *game]),
        ("shipping", [app, *game]),
    ):
        defines = "IOS,NOVA_LIBRARY_DEVELOPMENT" if label == "development" else "IOS"
        run(label, *command, f"/define:{defines}", f"/out:{label}.dll", *sources)
        if label != "probe":
            assembly = (work / f"{label}.dll").read_bytes()
            for marker in (b"UILongPressGestureRecognizer", b"_finishSession", b"AddGestureRecognizer"):
                if (marker in assembly) != (label == "development"):
                    raise ValueError(f"{label}: invalid gesture metadata {marker!r}")
        outputs[label] = digest(work / f"{label}.dll")
    report = {"status": "PASSED_OFFLINE_ONLY", "deviceExecution": "not_run", "nativeAot": "not_run",
              "dotnetSdk": version, "packs": packs, "rejectedOverride": "CS0115", "sha256": outputs}
    (work / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--net-pack", required=True, type=Path, help="Microsoft.NETCore.App.Ref 10.x nupkg")
    parser.add_argument("--ios-pack", required=True, type=Path, help="Microsoft.iOS.Ref.net10.0_27.0 nupkg")
    parser.add_argument("--net-pin", default=NET_PIN, help="independent SHA-256 for an alternate .NET reference pack")
    parser.add_argument("--ios-pin", default=IOS_PIN, help="independent SHA-256 for an alternate iOS reference pack")
    parser.add_argument("--run", required=True, type=Path, help="New external evidence directory")
    args = parser.parse_args()
    try:
        report = check(args.run, args.net_pack, args.ios_pack, net_pin=args.net_pin, ios_pin=args.ios_pin)
    except (ValueError, OSError, ET.ParseError, RuntimeError, zipfile.BadZipFile, subprocess.TimeoutExpired) as exc:
        parser.exit(1, f"iOS reference check failed: {exc}\n")
    print(json.dumps(report, indent=2))

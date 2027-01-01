"""Replay the five-archive handoff on Windows without a checkout, gameplay or signing files."""
import argparse
from hashlib import sha256
from io import BytesIO
import json
from pathlib import Path
import re
import subprocess
import sys
from zipfile import ZipFile


GAMES = ("Starfall", "Starport")
HELPERS = {"Nova-Update-Tools/" + name for name in (
    "GUIDE.md", "kit.json", "receipt.json", "receive.py", "seal_archive.py", "signature.py",
    "issuer/Nova.Issuer.dll", "issuer/Nova.Issuer.deps.json", "issuer/Nova.Issuer.runtimeconfig.json",
    "issuer/System.Security.Cryptography.ProtectedData.dll")}
BUSINESS = {"Game.Business.dll", "manifest.json", "manifest.sig"}
LOCAL = re.compile(rb"[a-zA-Z]:[\\/][a-zA-Z0-9_-]{2,}[\\/]|[A-Za-z]\x00:\x00[\\/]\x00(?:[a-zA-Z0-9_-]\x00){3,}"
                   rb"|-----BEGIN [A-Z ]*PRIVATE KEY-----")


def need(ok, reason):
    if not ok:
        raise ValueError(reason)


def digest(data):
    return sha256(data).hexdigest()


def files(folder):
    return {f.relative_to(folder).as_posix() for f in folder.rglob("*") if f.is_file()}


def recheck(args):
    summary = args.pins.read_bytes()
    need(digest(summary) == args.pins_pin, "untrusted handoff")
    pins = json.loads(summary)
    expected = {"Nova-Update-Tools.zip"} | {f"A/{g}-pack-win-x64.zip" for g in GAMES} | {
        f"B/{g}-B.zip" for g in GAMES}
    need(not args.release.samefile(args.second), "provide two separate builds")
    need(expected == set(pins["files"]) == files(args.release) == files(args.second), "five archives required")
    contents, sizes = {}, {}
    for key in sorted(expected):
        data = (args.release / key).read_bytes()
        need(digest(data) == pins["files"][key] and data == (args.second / key).read_bytes(), key)
        with ZipFile(BytesIO(data)) as z:
            names = set(z.namelist())
            sizes[key] = len(names)
            need(len(names) == len(z.infolist()), "duplicate ZIP entry")
            for name in names:
                need(not LOCAL.search(z.read(name)), "machine path or private material in " + name)
            if key.startswith("B/"):
                game = Path(key).stem.split("-")[0]
                need(names == BUSINESS and digest(z.read("manifest.json")) == pins["manifestPins"][game], key)
            elif key.startswith("A/"):
                game = Path(key).stem.split("-")[0]
                need(all(n.startswith(game + "/") for n in names)
                     and {n for n in names if "/business/" in n} == {game + "/business/" + b for b in BUSINESS}, key)
            else:
                need(names == HELPERS and digest(z.read("Nova-Update-Tools/receipt.json")) == pins["receiptPin"], key)
        contents[key] = data

    out = args.out.resolve()
    need(not any((p / ".git").exists() for p in out.parents), "use a fresh directory outside any checkout")
    out.mkdir()
    with ZipFile(BytesIO(contents["Nova-Update-Tools.zip"])) as kit:
        kit.extractall(out)
    helper = out / "Nova-Update-Tools"
    records = []
    for game, other in (GAMES, GAMES[::-1]):
        archive, work = out / f"{game}-pack-win-x64.zip", out / (game + " 新安装")
        archive.write_bytes(contents["A/" + archive.name])
        manifest = pins["manifestPins"][game]
        common = ["--workspace", work, "--game", game, "--dotnet", args.dotnet.resolve()]

        def run(action, *options, error=None, receipt=pins["receiptPin"]):
            p = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", "receive.py", action, *common,
                                "--receipt-pin", receipt, *options], cwd=helper, capture_output=True, timeout=120)
            need(not p.stderr, p.stderr)
            row = json.loads(p.stdout)
            if error:
                need(p.returncode == 2 and row["ok"] is False and error in row["error"], row)
            else:
                need(p.returncode == 0 and row == dict(ok=True, game=game, installed="A",
                     **({"verifiedCandidate": manifest} if options and action == "check" else {})), row)
            records.append(dict(game=game, action=action, reply=row))
            (out / "checks.json").write_text(json.dumps(records, indent=2), encoding="utf8")

        run("install", "--archive", archive, error="changed: receipt.json", receipt="0" * 64)
        need(not work.exists(), "failed receipt created files")
        run("install", "--archive", archive)
        run("install", "--archive", archive, error="workspace already exists")
        run("check")
        run("check", "--manifest-pin", manifest, error="B has not been staged")
        candidate = out / f"{game}-B.zip"
        candidate.write_bytes(contents[f"B/{other}-B.zip"])
        run("check", "--candidate", candidate, "--manifest-pin", pins["manifestPins"][other], error="this exact A")
        candidate.write_bytes(contents["B/" + candidate.name])
        run("check", "--candidate", candidate, "--manifest-pin", "0" * 64, error="B manifest mismatch")
        update = ["--candidate", candidate, "--manifest-pin", manifest]
        run("check", *update)
        run("stage", *update, error="play A first")
        with ZipFile(archive) as z:
            need(set(work.iterdir()) == {work / game} and files(work) == set(z.namelist())
                 and all((work / n).read_bytes() == z.read(n) for n in z.namelist()), "installed A changed")
    return dict(ok=True, handoff=args.pins_pin, members=sizes, identicalArchives=5, cases=len(records),
                accepted=sum(item["reply"]["ok"] for item in records), windowsLaunched=0)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for option in ("release", "second", "pins", "out", "dotnet"):
        cli.add_argument("--" + option, type=Path, required=True)
    cli.add_argument("--pins-pin", required=True)
    print(json.dumps(recheck(cli.parse_args()), indent=2))

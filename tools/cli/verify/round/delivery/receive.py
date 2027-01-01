"""Install and rehearse a single sealed player in a separate Windows user-data tree."""
import argparse
import ctypes
from ctypes import wintypes
from datetime import datetime, timedelta, timezone
from io import BytesIO
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
from tempfile import TemporaryDirectory
import time
from uuid import UUID
from zipfile import BadZipFile, ZipFile


HERE = Path(__file__).resolve().parent
# The distributed copy carries the same offline archive reader as the producer.
sys.path.insert(0, str(HERE if (HERE / "seal_archive.py").is_file() else HERE.parents[1] / "seal"))
from seal_archive import canonical, inventory, package, parse, pin, plain, read, require, sha
from signature import verify_signature

ISSUER = ("Nova.Issuer.dll", "Nova.Issuer.deps.json", "Nova.Issuer.runtimeconfig.json",
          "System.Security.Cryptography.ProtectedData.dll")
BUSINESS = ("Game.Business.dll", "manifest.json", "manifest.sig")


def player(receipt, name):
    entries = [row["package"] for row in receipt["entries"]
               if row["package"]["name"] == name and row["package"]["profile"] == "pack"]
    require(receipt["schema"] == "nova.application.installed.v1" and len(entries) == 1, "player not sealed")
    game = entries[0]
    require(game["project"] == name.lower() and game["sdkPin"] == receipt["sdkPin"]
            and game["version"] == "A" and game["entry"] == "Project.Game", "wrong installation identity")
    return game


def original(archive, game, trust_pin):
    info = game["archive"]
    result, files, _, _ = package(archive, info, game["name"], "pack", game["sdkPin"], trust_pin)
    require(result == game, "wrong archive")
    # Extract from the checked bytes, never by reopening an unchecked path.
    data = read(archive, info["pin"], info["bytes"])
    with ZipFile(BytesIO(data)) as source:
        prefix = game["name"] + "/"
        require({prefix + name for name in files} == set(source.namelist()), "archive changed")
        manifest = parse(source.read(prefix + "business/manifest.json"))
    return data, manifest


def candidate(files, baseline, manifest_pin, trust_pin):
    require(set(files) == set(BUSINESS), "expected three business files")
    raw = files["manifest.json"]
    require(sha(raw) == pin(manifest_pin), "B manifest mismatch")
    verify_signature(trust_pin, baseline["baseline"]["trust"], raw, files["manifest.sig"])
    module_pin = sha(files["Game.Business.dll"])
    require(module_pin != baseline["moduleSha256"] and
            parse(raw) == dict(baseline, version="B", moduleSha256=module_pin),
            "B must replace the module of this exact A")
    return module_pin


def incoming(path):
    with ZipFile(BytesIO(read(path, limit=20 << 20))) as source:
        items = source.infolist()
        require(len(items) == 3 and {z.filename for z in items} == set(BUSINESS)
                and all(z.orig_filename == z.filename and not stat.S_ISLNK(z.external_attr >> 16)
                        and 0 < z.file_size <= 16 << 20 for z in items), "unexpected update archive")
        return {z.filename: source.read(z) for z in items}


def workspace(path, *, fresh):
    path = Path(os.path.abspath(path))
    local = Path(os.environ["LOCALAPPDATA"]).resolve()
    plain(path.parent if fresh else path)
    require(not path.is_relative_to(local) and not path.is_relative_to(HERE)
            and not HERE.is_relative_to(path) and not any((part / ".git").exists() for part in path.parents),
            "choose a separate workspace outside the checkout, tools and LOCALAPPDATA")
    if fresh:
        require(not os.path.lexists(path), "workspace already exists")
    else:
        require(path.is_dir() and not (path / ".git").exists(), "missing workspace")
    return path


def observed(game, item, version, expected, pid, birth):
    manifest_pin, module_pin = expected
    require(item["schema"] == "nova.business.health.v1" and item["entry"] == game["entry"]
            and item["application"] == game["project"] and item["profile"] == "pack"
            and item["baselineSha256"] == game["baselinePin"] and item["version"] == version
            and item["manifestSha256"] == manifest_pin and item["moduleSha256"] == module_pin
            and type(item["submission"]) is int and item["submission"] > 0
            and type(item["pid"]) is int and type(pid) is int and item["pid"] == pid > 0
            and datetime.fromisoformat(item["startUtc"]) == birth
            and datetime.fromisoformat(item["confirmUtc"]) >= birth and item["recovery"] is None,
            "unexpected health receipt")
    generation = item["generation"]
    require(type(generation) is int and generation in ((0,) if version == "A" else (2, 3))
            and (UUID(item["attempt"]).int > 0 if generation == 2 else item["attempt"] is None),
            "unexpected business generation")


def birth_time(handle):
    stamp = wintypes.FILETIME()
    times = ctypes.WinDLL("kernel32", use_last_error=True).GetProcessTimes
    rest = [wintypes.FILETIME() for _ in range(3)]
    if not times(wintypes.HANDLE(int(handle)), ctypes.byref(stamp), *(ctypes.byref(v) for v in rest)):
        raise ctypes.WinError(ctypes.get_last_error())
    ticks = (stamp.dwHighDateTime << 32) | stamp.dwLowDateTime
    return datetime(1601, 1, 1, tzinfo=timezone.utc) + timedelta(microseconds=ticks // 10)


def running(pid, birth, exe):
    """Do not accept a previous process, a reused PID or a different installation."""
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    handle = kernel.OpenProcess(0x101000, False, pid)  # SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION
    if not handle:
        return False
    native = wintypes.HANDLE(handle)
    try:
        buf = ctypes.create_unicode_buffer(32768)
        length = wintypes.DWORD(len(buf))
        return (kernel.QueryFullProcessImageNameW(native, 0, buf, ctypes.byref(length))
                and Path(buf.value).samefile(exe) and birth_time(handle) == birth
                and kernel.WaitForSingleObject(native, 0) == 258)  # WAIT_TIMEOUT
    finally:
        kernel.CloseHandle(native)


def launch(app, work, store, game, version, expected):
    local = work / "local"
    local.mkdir(exist_ok=True)
    plain(local)
    process = subprocess.Popen([app / (game["name"] + ".exe")], cwd=app,
                               env=dict(os.environ, LOCALAPPDATA=str(local)),
                               stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    birth = birth_time(process._handle)
    deadline = time.monotonic() + 60
    while process.poll() is None and time.monotonic() < deadline:
        for file in store.glob("health-[0-9][0-9].json"):
            raw = read(file, limit=8192)
            item = parse(raw)
            if item["pid"] != process.pid or datetime.fromisoformat(item["startUtc"]) != birth:
                continue
            observed(game, item, version, expected, process.pid, birth)
            require(process.poll() is None, "player already exited")
            if version == "A":
                with TemporaryDirectory(dir=work) as temp:
                    proof = Path(temp) / "first.json"
                    proof.write_bytes(canonical(dict(pid=process.pid, start=birth.isoformat(), pin=sha(raw))))
                    proof.replace(work / "first.json")
            return dict(running=version, pid=process.pid, generation=item["generation"], healthPin=sha(raw))
        time.sleep(0.15)
    raise ValueError("no healthy player frame observed; keep this workspace for diagnosis")


def require_first(work, store, game):
    require((work / "first.json").is_file(), "play A first and keep its window open")
    proof = parse(read(work / "first.json", limit=2048))
    matches = [data for path in store.glob("health-[0-9][0-9].json")
               if sha(data := read(path, limit=8192)) == pin(proof["pin"])]
    require(len(matches) == 1, "original A session not found")
    birth = datetime.fromisoformat(proof["start"])
    observed(game, parse(matches[0]), "A", (game["manifestPin"], game["modulePin"]), proof["pid"], birth)
    return proof["pid"], birth


def check_selected(root, manifest_pin, manifest, trust_pin):
    status = parse(read(root / "selection.json", limit=1 << 20))
    num = status["Generation"]
    require(type(num) is int and num in (1, 3) and status["Attempt"] is None and status["Quarantined"] == []
            and status["Previous"] is None and status["Current" if num == 1 else "Ready"] is None,
            "unexpected selection, preserve this workspace")
    slot = status["Ready" if num == 1 else "Current"]
    require(slot["Manifest"] == manifest_pin, "different staged update")
    identity = UUID(slot["Id"])
    require(identity.int and str(identity) == slot["Id"], "invalid slot")
    if num == 1:
        require(read(root / "writer.lock", limit=16) == identity.bytes_le, "missing stage permit")
    folder = root / identity.hex
    require(set(inventory(folder)) == set(BUSINESS), "unexpected stored files")
    module = candidate({name: read(folder / name) for name in BUSINESS}, manifest, manifest_pin, trust_pin)
    return num, module


def command(args):
    receipt = parse(read(HERE / "receipt.json", args.receipt_pin))
    game = player(receipt, args.game)
    trust_pin = pin(receipt["trustPin"])
    meta = parse(read(HERE / "kit.json"))
    require(meta["receiptPin"] == args.receipt_pin and set(meta["issuer"]) == set(ISSUER)
            and meta["issuer"] == inventory(HERE / "issuer"), "wrong helper files")
    work = workspace(args.workspace, fresh=args.action == "install")
    app = work / args.game
    if args.action == "install":
        data, _ = original(args.archive, game, trust_pin)
        work.mkdir()
        with ZipFile(BytesIO(data)) as archive:
            archive.extractall(work)
    else:
        plain(app)
    # The trust root and the manifest come from independent sealed receipt pins.
    manifest = parse(read(app / "business/manifest.json", game["manifestPin"]))
    trust = manifest["baseline"]["trust"]
    verify_signature(trust_pin, trust, read(app / "business/manifest.json", game["manifestPin"]),
                     read(app / "business/manifest.sig", game["signaturePin"]))

    def issuer(mode, *options):
        tool = HERE / "issuer/Nova.Issuer.dll"
        result = subprocess.run([plain(args.dotnet.absolute()), "exec", "--fx-version", game["runtime"],
                                 tool, mode, "--app", app, "--trust", trust, "--sdk", game["sdkPin"], *options],
                                cwd=tool.parent, capture_output=True, timeout=90)
        require(result.returncode == 0, f"{mode} failed: {result.stderr[-512:]!r}")
        row = parse(result.stdout)
        require(row["ok"] is True, "missing issuer confirmation")
        return row

    checked = issuer("verify")
    require(checked["version"] == "A" and checked["moduleSha256"] == game["modulePin"]
            and checked["baselineSha256"] == game["baselinePin"]
            and checked["manifestSha256"] == game["manifestPin"], "unexpected A")
    store = work / "local/Nova" / game["project"] / "pack/business"
    selection = store / game["baselinePin"]
    for path in (store, *store.parents):
        if path == work:
            break
        if os.path.lexists(path):
            plain(path)
    if args.action == "stage" or args.candidate:
        files = incoming(args.candidate)
        candidate(files, manifest, args.manifest_pin, trust_pin)
        if args.action == "stage":
            pid, birth = require_first(work, store, game)
            exe = app / (game["name"] + ".exe")
            require(running(pid, birth, exe), "A must still be running during staging")
            require(not (selection / "selection.json").exists(), "already staged or attempted")
            with TemporaryDirectory(dir=work) as temp:
                for name, data in files.items():
                    with (Path(temp) / name).open("xb") as stream:
                        stream.write(data)
                result = issuer("stage", "--save", store.parent, "--candidate", temp)
                require(result["ready"] == args.manifest_pin, "unexpected stage result")
                require(running(pid, birth, exe), "A exited during staging; preserve this workspace")
    selected = (selection / "selection.json").exists()
    version, wanted = "A", (game["manifestPin"], game["modulePin"])
    output = dict(installed="A")
    if args.candidate:
        output["verifiedCandidate"] = args.manifest_pin
    if selected:
        generation, module = check_selected(selection, pin(args.manifest_pin), manifest, trust_pin)
        output["selected"] = "ready" if generation == 1 else "confirmed"
        version, wanted = "B", (args.manifest_pin, module)
    if args.action == "stage":
        require(output.get("selected") == "ready", "stage was not committed")
    if args.action == "check" and args.manifest_pin and not args.candidate:
        require(selected, "B has not been staged")
    if args.action == "play":
        require((args.manifest_pin is not None) == selected, "wrong expected version")
        if selected and generation == 1:
            pid, birth = require_first(work, store, game)
            require(not running(pid, birth, app / (game["name"] + ".exe")), "close A before starting B")
        output.update(launch(app, work, store, game, version, wanted))
        if version == "B":
            require(check_selected(selection, args.manifest_pin, manifest, trust_pin)[0] == 3, "unconfirmed B")
            output["selected"] = "confirmed"
    return dict(ok=True, game=args.game, **output)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("action", choices=("install", "play", "stage", "check"))
    parser.add_argument("--game", choices=("Starfall", "Starport"), required=True)
    for flag in ("workspace", "dotnet", "archive", "candidate"):
        parser.add_argument("--" + flag, type=Path, required=flag in ("workspace", "dotnet"))
    parser.add_argument("--receipt-pin", required=True)
    parser.add_argument("--manifest-pin")
    args = parser.parse_args(argv)
    if ((args.action == "install") != bool(args.archive)
            or (args.action == "stage" and not args.candidate)
            or (args.candidate and (not args.manifest_pin or args.action not in ("check", "stage")))
            or (args.action == "install" and args.manifest_pin)):
        parser.error("install requires --archive; stage requires --candidate and --manifest-pin")
    try:
        print(json.dumps(command(args)))
    except (ValueError, OSError, KeyError, AttributeError, TypeError, BadZipFile, subprocess.SubprocessError) as e:
        print(json.dumps(dict(ok=False, error=str(e))))
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())

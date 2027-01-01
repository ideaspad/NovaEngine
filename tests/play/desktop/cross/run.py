"""PLROUND-02. Cross four signed B updates without launching games or issuing signatures."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from uuid import UUID


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SPEC = importlib.util.spec_from_file_location("nova_round_rejection", HERE.parent / "rejection/run.py")
base = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = base
SPEC.loader.exec_module(base)
digest, inventory, require, save = base.digest, base.inventory, base.require, base.save
KEYS = base.APP_KEYS
MODULE, SIGNATURE, MANIFEST = "Game.Business.dll", "manifest.sig", "manifest.json"
SCHEMA = "nova.desktop.cross.v1"
FACTORY = "Game.Factory.dll"


def unique(items):
    result = dict(items)
    require(len(result) == len(items), "duplicate JSON key")
    return result


def read(path):
    return json.loads(path.read_bytes(), object_pairs_hook=unique)


@dataclass(frozen=True)
class Pair:
    app: base.App
    update: Path
    files: dict[str, str]
    baseline: str
    save: Path | None
    history: dict[str, str]


def history(key, root, manifest, pin):
    """Accept only the game records of a prior A session, with a claimed badge for Starfall."""
    files = inventory(root)
    lock = f"business/{manifest['baselineSha256']}/writer.lock"
    allowed = {lock, "business/health.lock", *(f"business/health-{i:02}.json" for i in range(32))}
    if key.startswith("fall-"):
        allowed.update(("badge/.writer", "badge/client/credential.json",
                        "badge/client/progress.json", "badge/ledger/ledger.json"))
    require(files.get(lock) == sha256(b"").hexdigest() and files.keys() <= allowed, "not fresh A storage")
    require("business/health-00.json" in files, "missing A receipt")
    for name in files:
        if not name.startswith("business/health-"):
            continue
        health = read(root / name)
        require(health["schema"] == "nova.business.health.v1" and health["version"] == "A"
                and health["application"] == manifest["baseline"]["application"]
                and health["profile"] == manifest["baseline"]["profile"]
                and health["manifestSha256"] == pin and health["moduleSha256"] == manifest["moduleSha256"]
                and health["baselineSha256"] == manifest["baselineSha256"] and health["entry"] == manifest["entry"]
                and type(health["submission"]) is int and health["submission"] > 0
                and health["generation"] == 0 and health["attempt"] is None, "wrong historical receipt")
    if key.startswith("fall-"):
        docs = []
        for kind in ("credential", "progress", "ledger"):
            sub = "ledger" if kind == "ledger" else "client"
            document = read(root / "badge" / sub / (kind + ".json"))
            checksum = document["checksum"]
            document["checksum"] = ""
            require(document["app"] == "starfall" and document["kind"] == kind and
                    sha256(json.dumps(document, separators=(",", ":")).encode()).hexdigest() == checksum,
                    "invalid badge history")
            docs.append(document["data"])
        ticket, progress, ledger = docs
        require(ticket == progress and ticket["state"] == "claimed" and ticket["minimum"] == 6
                and ticket["won"] is True and 6 <= ticket["crystals"] <= 8
                and ledger["balance"] == 1 and ticket in ledger["requests"], "missing historical reward")
    return files


def pair(key, entry, sdk, trust):
    app = base.inspect(key, Path(entry["app"]).resolve(strict=True), entry["aManifestPin"])
    require(app.sdk == sdk and app.trust == trust, "wrong SDK or issuer")
    a = read(app.root / base.MANIFEST)
    update = Path(entry["candidate"]).resolve(strict=True)
    files = inventory(update)
    require(set(files) == {MANIFEST, SIGNATURE, MODULE} and files[MANIFEST] == entry["manifestPin"]
            and (update / SIGNATURE).stat().st_size == 64, f"wrong candidate: {key}")
    b = read(update / MANIFEST)
    require(b["version"] == "B" and b["moduleSha256"] == files[MODULE] != a["moduleSha256"] and
            all(a[name] == b[name] for name in ("schema", "entry", "baseline", "baselineSha256")),
            f"candidate identity: {key}")
    records = Path(entry["save"]).resolve(strict=True) if "save" in entry else None
    old = history(key, records, a, entry["aManifestPin"]) if records else {}
    return Pair(app, update, files, a["baselineSha256"], records, old)


def inputs(matrix, sdk, trust):
    data = read(matrix)
    require(set(data) == set(base.GAMES.values()), "expected both games")
    pairs = {}
    for game, name in base.GAMES.items():
        require(set(data[name]) == {"preview", "pack"}, "expected both profiles")
        for profile, entry in data[name].items():
            key = f"{game}-{profile}"
            pairs[key] = pair(key, entry, sdk, trust)
    require(len({p.baseline for p in pairs.values()}) == 4 and
            len({p.files[MANIFEST] for p in pairs.values()}) == 4, "reused identity")
    return pairs


def cases(key):
    game, profile = key.split("-")
    other = ("port" if game == "fall" else "fall") + "-" + profile
    for source in KEYS:
        if key != source:
            yield "foreign-" + source, "baseline_mismatch", source, ""
    yield "wrong-module", "module_digest", other, MODULE
    yield "missing-module", "module_missing", "remove", MODULE
    yield "wrong-signature", "manifest_signature", other, SIGNATURE
    yield "torn-manifest", "manifest_signature", "truncate", MANIFEST
    yield "wrong-factory", "file_changed:" + FACTORY, other, FACTORY
    yield "missing-factory", "file_missing:" + FACTORY, "remove", FACTORY
    yield "bundled-a", "update_ineligible", "A", ""


def candidate(pairs, key, source, name, folder):
    if source == "A":
        return pairs[key].app.root / "business"
    if not name:
        return pairs[source].update
    if name == FACTORY:
        return pairs[key].update
    path = folder / "fault"
    shutil.copytree(pairs[key].update, path, copy_function=shutil.copyfile)
    item = path / name
    if source == "remove":
        item.unlink()
    elif source == "truncate":
        item.write_bytes(item.read_bytes()[:-1])
    else:
        shutil.copyfile(pairs[source].update / name, item)
    require(inventory(path) != pairs[key].files, "fault did not change candidate")
    return path


def execute(folder, cmd, env, *, error=None):
    folder.mkdir(parents=True)
    result = subprocess.run(cmd, cwd=folder, env=env, capture_output=True, stdin=subprocess.DEVNULL,
                            creationflags=subprocess.CREATE_NO_WINDOW, timeout=120)
    (folder / "stdout.log").write_bytes(result.stdout)
    (folder / "stderr.log").write_bytes(result.stderr)
    save(folder / "exit.json", {"code": result.returncode, "args": [str(x) for x in cmd]})
    return reply(folder, error)


def reply(folder, error):
    process = read(folder / "exit.json")
    require(process["code"] == (2 if error else 0), f"wrong exit: {folder}")
    response, silent = ("stderr", "stdout") if error else ("stdout", "stderr")
    require(not (folder / (silent + ".log")).read_bytes(), f"extra process output: {folder}")
    data = read(folder / (response + ".log"))
    if error:
        require(data == {"ok": False, "error": error} and data["ok"] is False,
                f"wrong denial: {folder}, {data}")
    return data


def check_slot(root, p, previous, *, quarantine=False):
    prefix = "business/" + p.baseline + "/"
    state = read(root / prefix / "selection.json")
    expected = dict(Generation=3 if quarantine else 1, Current=None, Previous=None, Attempt=None,
                    Quarantined=[p.files[MANIFEST]] if quarantine else [], Ready=None)
    if quarantine:
        slot, = [f.name for f in (root / prefix).iterdir() if f.is_dir()]
        permit = bytes(16)
    else:
        identity = UUID(state["Ready"]["Id"])
        require(identity.int != 0, "empty slot")
        slot, permit = identity.hex, identity.bytes_le
        expected["Ready"] = {"Id": str(identity), "Manifest": p.files[MANIFEST]}
    require(state == expected, "invalid activation journal")
    files = dict(previous)
    files[prefix + "writer.lock"] = sha256(permit).hexdigest()
    files[prefix + "selection.json"] = digest(root / prefix / "selection.json")
    files.update({prefix + slot + "/" + name: value for name, value in p.files.items()})
    require(inventory(root) == files, "save, permit or candidate changed")
    return files


def build_probe(net, out, env):
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
    cmd = [net, "build", HERE / "Attempts.csproj", "-c", "Release", "--artifacts-path", out / "obj",
           "-o", out / "bin", "--configfile", config, "--disable-build-servers", "-p:UseSharedCompilation=false",
           "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
           "-p:ImportDirectoryPackagesProps=false"]
    with (out / "build.log").open("xb") as log:
        subprocess.run(cmd, cwd=out, env=env, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=180)
    return out / "bin/Attempts.dll"


def prepare(root, p, key):
    app, update, saved = root / "app", root / "candidate", root / "save"
    shutil.copytree(p.app.root, app, copy_function=shutil.copyfile)
    shutil.copytree(p.update, update, copy_function=shutil.copyfile)
    if p.save:
        shutil.copytree(p.save, saved, copy_function=shutil.copyfile)
    else:
        lock = saved / "business" / p.baseline / "writer.lock"
        lock.parent.mkdir(parents=True)
        lock.touch()
        (saved / "marker").write_text(key, encoding="utf-8")
    old = inventory(saved)
    require(inventory(app) == p.app.files and inventory(update) == p.files and
            (not p.save or old == p.history), "copy mismatch")
    return Pair(base.App(app, p.app.files, p.app.sdk, p.app.trust, p.app.exe), update, p.files,
                p.baseline, saved, old)


def exercise(out, pairs, issuer, env):
    apps = {k: p.app for k, p in pairs.items()}
    for key in KEYS:
        p = pairs[key]
        options = ["--app", p.app.root, "--trust", p.app.trust, "--sdk", p.app.sdk]
        row = out / "runs" / key
        installed = execute(row / "verify", [*issuer, "verify", *options], env)
        require(installed["ok"] is True and installed["manifestSha256"] == p.app.files[base.MANIFEST],
                "issuer did not verify the original app")
        for label, error, source, name in cases(key):
            folder = row / label
            users = folder / "users"
            for peer, info in pairs.items():
                shutil.copytree(info.save, users / peer, copy_function=shutil.copyfile)
            damaged = candidate(pairs, key, source, name, folder)
            stage = [*issuer, "stage", *options, "--save", users / key, "--candidate"]
            if name == FACTORY:
                fault = base.Case(label, error, (name,), source)
                with base.damage(apps, key, fault, p.app.root, folder) as delta:
                    save(folder / "delta.json", delta)
                    execute(folder / "reject", [*stage, damaged], env, error=error)
            else:
                execute(folder / "reject", [*stage, damaged], env, error=error)
            require(inventory(p.app.root) == p.app.files, f"installation changed at {label}")
            before = inventory(users)
            require(before == {k + "/" + n: h for k, q in pairs.items() for n, h in q.history.items()},
                    f"failure modified user data at {label}")
            save(folder / "rejected-state.json", before)
            execute(folder / "recover", [*stage, p.update], env)
            check_slot(users / key, p, p.history)
            for peer, info in pairs.items():
                if peer != key:
                    require(inventory(users / peer) == info.history, "cross-project write")
        require(inventory(p.app.root) == p.app.files, f"installation changed after {key}")


def attempts(out, pairs, net, probe, trust, env):
    for key in KEYS:
        target = out / "pending" / key
        shutil.copytree(out / "runs" / key / "wrong-module/users" / key, target, copy_function=shutil.copyfile)
    execute(out / "confirm", [net, probe, trust, *(pairs[k].files[MANIFEST] for k in KEYS)], env)


def review(out, info):
    pairs = {}
    for key in KEYS:
        record = info["inputs"][key]
        folder = out / "copies" / key
        entry = dict(app=folder / "app", candidate=folder / "candidate",
                     manifestPin=record["b"], aManifestPin=record["a"])
        if record["realSave"]:
            entry["save"] = folder / "save"
        p = pair(key, entry, info["sdk"], info["trust"])
        require(inventory(folder / "save") == record["history"], "changed historical data")
        pairs[key] = p
    count = 0
    histories = {k + "/" + n: h for k in KEYS for n, h in info["inputs"][k]["history"].items()}
    for key in KEYS:
        p = pairs[key]
        row = out / "runs" / key
        verified = reply(row / "verify", None)
        require(verified == dict(ok=True, version="A", trust=info["trust"], baselineSha256=p.baseline,
                                 manifestSha256=p.app.files[base.MANIFEST], moduleSha256=p.app.files[base.MODULE]),
                "different verification")
        for label, error, source, name in cases(key):
            folder = row / label
            if name == FACTORY:
                case = base.Case(label, error, (name,), source)
                require(read(folder / "delta.json") == base.changes({k: a.app for k, a in pairs.items()}, key, case),
                        "different dependency")
            elif name:
                expected = dict(p.files)
                if source == "remove":
                    del expected[name]
                elif source == "truncate":
                    expected[name] = sha256((p.update / name).read_bytes()[:-1]).hexdigest()
                else:
                    expected[name] = pairs[source].files[name]
                require(inventory(folder / "fault") == expected, "different fault")
            reply(folder / "reject", error)
            require(read(folder / "rejected-state.json") == histories, "changed rejection snapshot")
            result = reply(folder / "recover", None)
            require(result == dict(ok=True, ready=p.files[MANIFEST]) and result["ok"] is True, "wrong ready")
            check_slot(folder / "users" / key, p, info["inputs"][key]["history"])
            for peer in KEYS:
                if peer != key:
                    require(inventory(folder / "users" / peer) == info["inputs"][peer]["history"], "peer changed")
            count += 1
    checks = reply(out / "confirm", None)
    require(len(checks) == len(KEYS) and len({UUID(c["attempt"]) for c in checks}) == len(KEYS), "wrong attempts")
    for key, result in zip(KEYS, checks):
        require(result == dict(ready=pairs[key].files[MANIFEST], attempt=result["attempt"],
                               foreignRejected=3, imageRejected=3, lateRejected=True, fallback="A"),
                "wrong confirmation handling")
        first = out / "runs" / key / "wrong-module/users" / key / "business" / pairs[key].baseline
        ready = read(first / "selection.json")
        pending = read(out / "confirm" / (key + ".json"))
        require(pending == {**ready, "Generation": 2, "Attempt": result["attempt"]}, "wrong pending slot")
        check_slot(out / "pending" / key, pairs[key], info["inputs"][key]["history"], quarantine=True)
    return dict(rejected=count, recovered=count, foreignRejected=len(checks) * 3,
                imageRejected=len(checks) * 3, lateRejected=len(checks),
                historicalSaves=sum(r["realSave"] for r in info["inputs"].values()))


def evidence(out):
    return {part: inventory(out / part) for part in ("runs", "pending", "confirm", "copies")}


def verify(out, pin):
    path = out / "report.json"
    require(digest(path) == pin, "report mismatch")
    data = read(path)
    require(data["schema"] == SCHEMA and set(data["inputs"]) == set(KEYS), "invalid report")
    require(evidence(out) == data["evidence"], "changed evidence")
    result = review(out, data)
    require(result == data["result"], "incomplete results")
    return dict(ok=True, pin=pin, **result)


def run(out, args):
    require(sys.platform == "win32" and not out.exists() and not out.is_relative_to(ROOT),
            "new external Windows output required")
    matrix = args.matrix.resolve(strict=True)
    original = inputs(matrix, args.sdk_pin, args.trust)
    require(all(not out.is_relative_to(path) for p in original.values() for path in (p.app.root, p.update, p.save)
                if path), "output overlaps an input")
    net, issuer = args.dotnet.resolve(strict=True), args.issuer.resolve(strict=True)
    require(net.name.lower() == "dotnet.exe" and issuer.name == "Nova.Issuer.dll", "wrong issuer tools")
    out.mkdir(parents=True)
    scratch = out / "scratch"
    scratch.mkdir()
    env = dict(os.environ, DOTNET_CLI_HOME=str(scratch), DOTNET_NOLOGO="1", TEMP=str(scratch), TMP=str(scratch),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", NUGET_PACKAGES=str(scratch / "nuget"))
    probe = build_probe(net, out, env)
    pairs = {k: prepare(out / "copies" / k, original[k], k) for k in KEYS}
    info = dict(schema=SCHEMA, sdk=args.sdk_pin, trust=args.trust, matrixPin=digest(matrix),
                tools={t.name: digest(t) for t in (net, issuer, probe)},
                inputs={k: dict(a=p.app.files[base.MANIFEST], b=p.files[MANIFEST], history=p.history,
                                realSave=original[k].save is not None) for k, p in pairs.items()})
    save(out / "inputs.json", info)
    exercise(out, pairs, [net, issuer], env)
    attempts(out, pairs, net, probe, args.trust, env)
    require(digest(matrix) == info["matrixPin"] and inputs(matrix, args.sdk_pin, args.trust) == original,
            "changed originals")
    info["result"] = review(out, info)
    info["evidence"] = evidence(out)
    save(out / "report.json", info)
    return verify(out, digest(out / "report.json"))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--verify", metavar="REPORT_SHA256")
    for name in ("dotnet", "issuer", "matrix"):
        parser.add_argument("--" + name, type=Path)
    parser.add_argument("--sdk-pin")
    parser.add_argument("--trust")
    args = parser.parse_args()
    out = args.out.resolve()
    options = (args.dotnet, args.issuer, args.matrix, args.sdk_pin, args.trust)
    if args.verify:
        if any(options):
            parser.error("verify needs only --out and --verify")
        answer = verify(out, args.verify)
    else:
        if not all(options):
            parser.error("provide --matrix, --issuer, --dotnet, --sdk-pin and --trust")
        answer = run(out, args)
    print(json.dumps(answer))


if __name__ == "__main__":
    main()

"""PLROUND-01. Cold-start damaged installation copies, preserving four restored applications."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
from dataclasses import dataclass
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import time


ROOT = Path(__file__).resolve().parents[4]
GAMES = {"fall": "Starfall", "port": "Starport"}
APP_KEYS = tuple(f"{game}-{mode}" for game in GAMES for mode in ("preview", "pack"))
SCHEMA = "nova.desktop.rejection.v1"
MANIFEST = "business/manifest.json"
MODULE = "business/Game.Business.dll"
SIGNATURE = "business/manifest.sig"
BUNDLE = (MANIFEST, SIGNATURE, MODULE)


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def save(path, data):
    with path.open("x", encoding="utf-8", newline="\n") as fp:
        json.dump(data, fp, ensure_ascii=False, sort_keys=True, allow_nan=False, indent=2)
        fp.write("\n")


def digest(path):
    with path.open("rb") as fp:
        return file_digest(fp, "sha256").hexdigest()


def plain(path):
    info = path.lstat()
    require(not path.is_symlink() and not (getattr(info, "st_file_attributes", 0)
                                           & stat.FILE_ATTRIBUTE_REPARSE_POINT), f"linked input: {path}")
    require(stat.S_ISDIR(info.st_mode) or (stat.S_ISREG(info.st_mode) and info.st_nlink == 1),
            f"non-regular input or hard link: {path}")


def inventory(root):
    files, pending = {}, [root]
    plain(root)
    while pending:
        for path in pending.pop().iterdir():
            plain(path)
            if path.is_dir():
                pending.append(path)
            else:
                files[path.relative_to(root).as_posix()] = digest(path)
    return files


@dataclass(frozen=True)
class App:
    root: Path
    files: dict[str, str]
    sdk: str
    trust: str
    exe: str


def inspect(key, root, pin):
    files = inventory(root)
    require(files.get(MANIFEST) == pin, f"manifest pin mismatch: {key}")
    data = json.loads((root / MANIFEST).read_bytes())
    base = data["baseline"]
    game, mode = key.split("-")
    name = GAMES[game]
    require((data["schema"], data["version"], data["entry"]) == ("nova.business.v1", "A", "Project.Game")
            and (base["application"], base["profile"], base["target"], base["backend"])
            == (name.lower(), mode, "win-x64", "CoreCLR"), f"wrong application: {key}")
    require(not set(BUNDLE).intersection(base["files"]) and (root / SIGNATURE).stat().st_size == 64
            and files == {**base["files"], MODULE: data["moduleSha256"], MANIFEST: pin, SIGNATURE: files[SIGNATURE]},
            f"dirty installation: {key}")
    require(name + ".exe" in files and "Nova.Desktop.dll" in files, f"no host: {key}")
    return App(root, files, base["sdk"], base["trust"], name + ".exe")


def matrix(inputs):
    apps = {key: inspect(key, *inputs[key]) for key in APP_KEYS}
    require(len({(a.sdk, a.trust) for a in apps.values()}) == 1, "mixed SDK or issuer")
    return apps


@dataclass(frozen=True)
class Case:
    name: str
    reason: str
    paths: tuple[str, ...]
    source: str  # Other installation key, or one of the operations below.


def cases(key):
    game, mode = key.split("-")
    other = ("port" if game == "fall" else "fall") + "-" + mode
    sibling = game + ("-pack" if mode == "preview" else "-preview")
    declaration = "declarations/application.json"
    yield Case("declaration", "file_changed:" + declaration, (declaration,), other)
    yield Case("module-absent", "module_missing", (MODULE,), "remove")
    yield Case("module-mixed", "module_digest", (MODULE,), other)
    yield Case("bundle-other-game", "application_mismatch", BUNDLE, other)
    yield Case("bundle-other-profile", "profile_mismatch", BUNDLE, sibling)
    yield Case("signature", "manifest_signature", (SIGNATURE,), "change")
    yield Case("dependency", "file_missing:Game.Factory.dll", ("Game.Factory.dll",), "remove")
    for label, name in (("reader", "Nova.Assets.dll"), ("adapter", "Nova.SceneAssets.dll"),
                        ("renderer", "NovaSurface.dll")):
        yield Case(label, "file_changed:" + name, (name,), sibling)
    yield Case("source-link", "reparse_point", ("project/Assets" if mode == "preview" else "art",), "link")
    if mode == "pack":
        yield Case("image-content", "file_changed:art/startup.pack", ("art/startup.pack",), "change")
        yield Case("scene-content", "file_changed:delivery/catalog.json", ("delivery/catalog.json",), "change")
        yield Case("development-library", "extra_file:NovaDirectPreview.dll", ("NovaDirectPreview.dll",), sibling)
        yield Case("session", "invalid_arguments", (), "args")
    else:
        yield Case("changed-types", "file_changed:project/types.json", ("project/types.json",), "change")
        yield Case("changed-receipt", "file_changed:authoring.json", ("authoring.json",), "change")


def replacement(apps, case, name, original):
    if case.source == "remove":
        return None
    if case.source == "change":
        return bytes([original[0] ^ 1]) + original[1:]
    return (apps[case.source].root / name).read_bytes()


def changes(apps, key, case):
    # Reconstruct the exact input delta independently for the offline checker.
    app = apps[key]
    changed = {}
    for name in case.paths:
        if case.source == "link":
            subset = sorted((n, h) for n, h in app.files.items() if n.startswith(name + "/"))
            require(subset, "empty linked tree")
            changed[name] = {"link": True, "files": len(subset),
                             "tree": sha256(json.dumps(subset).encode()).hexdigest()}
        else:
            value = (app.root / name).read_bytes() if name in app.files else None
            new = replacement(apps, case, name, value)
            before = app.files.get(name)
            after = None if new is None else sha256(new).hexdigest()
            require(before != after, f"unchanged fault input {key}: {name}")
            changed[name] = {"before": before, "after": after}
    return changed


@contextmanager
def damage(apps, key, case, target, folder):
    """Alter only a fresh copy. Do not leave a link to another checkout or the real source."""
    delta = changes(apps, key, case)
    if case.source == "link":
        src = target / case.paths[0]
        outside = folder / "external"
        src.rename(outside)
        try:
            src.symlink_to(outside, target_is_directory=True)
            require(src.is_symlink() and src.resolve(strict=True) == outside, "link setup failed")
            yield delta
        finally:
            if src.is_symlink():
                src.unlink()
            outside.rename(src)
        return
    originals = {}
    try:
        for name in case.paths:
            path = target / name
            old = path.read_bytes() if path.exists() else None
            originals[path] = old
            new = replacement(apps, case, name, old)
            if new is None:
                path.unlink()
            else:
                path.write_bytes(new)
            require((digest(path) if path.exists() else None) == delta[name]["after"], "fault input changed")
        yield delta
    finally:
        for path, old in originals.items():
            if old is None:
                path.unlink()
            else:
                path.write_bytes(old)


def assert_rejection(case, code, stdout, stderr):
    require(code == 2, f"{case.name}: expected managed rejection, exit={code}")
    require(not stderr.strip(), f"{case.name}: unexpected stderr")
    reply = json.loads(stdout.decode("utf-8-sig"))
    stage, kind = ("arguments", "ArgumentException") if case.source == "args" else \
                  ("installation", "InvalidDataException")
    require(reply == dict(ok=False, reason=case.reason, stage=stage, type=kind) and reply["ok"] is False,
            f"{case.name}: expected {case.reason}, got {reply!r}")
    return reply


def execute(exe, case, folder):
    scratch = folder / "scratch"
    scratch.mkdir()
    local = folder / "local"
    local.mkdir()
    argv = [str(exe)]
    if case.source == "args":
        # A well-formed request must fail at argument parsing, even when its destination is usable.
        (folder / "session").mkdir()
        save(scratch / "session.json", {"out": str(folder / "session"), "passive": True, "control": True})
        argv.extend(("--session", "session.json"))
    env = {k: os.environ[k] for k in ("SystemRoot", "WINDIR", "SystemDrive") if k in os.environ}
    env.update(PATH=str(Path(os.environ["SystemRoot"]) / "System32"), TEMP=str(scratch), TMP=str(scratch),
               LOCALAPPDATA=str(local), APPDATA=str(local), USERPROFILE=str(local), DOTNET_MULTILEVEL_LOOKUP="0")
    begin = time.perf_counter_ns()
    with subprocess.Popen(argv, cwd=scratch, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW) as child:
        expired = False
        try:
            stdout, stderr = child.communicate(timeout=25)
        except subprocess.TimeoutExpired:
            expired = True
            child.kill()
            stdout, stderr = child.communicate()
    (folder / "stdout.log").write_bytes(stdout)
    (folder / "stderr.log").write_bytes(stderr)
    save(folder / "process.json", dict(executable=exe.name, arguments=argv[1:], pid=child.pid, timeout=expired,
                                      exit=child.returncode, durationNs=time.perf_counter_ns() - begin))


def review(folder, case, exe):
    info = json.loads((folder / "process.json").read_bytes())
    args = ["--session", "session.json"] if case.source == "args" else []
    require(info["timeout"] is False and info["pid"] > 0 and info["durationNs"] > 0
            and (info["executable"], info["arguments"]) == (exe, args), "wrong process record")
    user_data = folder / "local" / "Nova"
    if args:
        request = json.loads((folder / "scratch/session.json").read_bytes())
        require(request["control"] is True and request["passive"] is True and
                Path(request["out"]).name == "session" and not any((folder / "session").iterdir()),
                "unexpected session output")
    require(not user_data.exists() or not inventory(user_data), "unexpected saved game or business state")
    reply = assert_rejection(case, info["exit"], (folder / "stdout.log").read_bytes(),
                             (folder / "stderr.log").read_bytes())
    return dict(process=info, reply=reply, logs={p: digest(folder / p)
                for p in ("process.json", "stdout.log", "stderr.log")})


def run(inputs, out):
    require(sys.platform == "win32", "Windows x64 needed")
    require(not out.exists() and not out.is_relative_to(ROOT) and
            all(not out.is_relative_to(app) for app, _ in inputs.values()), "use a fresh independent output")
    apps = matrix(inputs)
    out.mkdir(parents=True)
    result = dict(schema=SCHEMA, inputs={}, samples=[])
    for key, app in apps.items():
        target = out / "restored" / key
        shutil.copytree(app.root, target, copy_function=shutil.copyfile)
        require(inventory(target) == app.files, "copy differs from input")
        result["inputs"][key] = app.files[MANIFEST]
        for case in cases(key):
            folder = out / "logs" / key / case.name
            folder.mkdir(parents=True)
            with damage(apps, key, case, target, folder) as delta:
                save(folder / "delta.json", delta)
                execute(target / app.exe, case, folder)
            require(inventory(target) == app.files, f"restoration failed: {key}/{case.name}")
            result["samples"].append(dict(app=key, case=case.name, changes=delta,
                                          **review(folder, case, app.exe)))
    require(matrix(inputs) == apps, "original installation changed")
    save(out / "report.json", result)
    return verify(out, digest(out / "report.json"))


def verify(out, pin):
    report = out / "report.json"
    require(digest(report) == pin, "report mismatch")
    data = json.loads(report.read_bytes())
    require(data["schema"] == SCHEMA and set(data["inputs"]) == set(APP_KEYS), "unexpected report")
    apps = matrix({key: (out / "restored" / key, data["inputs"][key]) for key in APP_KEYS})
    samples = []
    for key, app in apps.items():
        for case in cases(key):
            folder = out / "logs" / key / case.name
            delta = changes(apps, key, case)
            require(json.loads((folder / "delta.json").read_bytes()) == delta, "fault differs from plan")
            samples.append(dict(app=key, case=case.name, changes=delta, **review(folder, case, app.exe)))
    require(data["samples"] == samples, "incomplete or changed samples")
    return dict(ok=True, pin=pin, rejected=len(samples), restored=list(apps))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--verify", metavar="REPORT_SHA256")
    for key in APP_KEYS:
        parser.add_argument("--" + key, nargs=2, metavar=("APP", "MANIFEST_SHA256"))
    args = parser.parse_args()
    out = args.out.resolve()
    entries = {key: getattr(args, key.replace("-", "_")) for key in APP_KEYS}
    if args.verify:
        if any(entries.values()):
            parser.error("--verify takes only --out and the report pin")
        result = verify(out, args.verify)
    else:
        if not all(entries.values()):
            parser.error("all four app directories and pins required")
        result = run({key: (Path(path).resolve(strict=True), pin) for key, (path, pin) in entries.items()}, out)
    print(json.dumps(result))


if __name__ == "__main__":
    main()

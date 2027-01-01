"""Windows x64 isolated CPU integration. Never opens a game or uses its signing material."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
from concurrent.futures import ThreadPoolExecutor

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SDK = "ac" * 32
RUNTIME = "10.0.16"
MODULE = "Game.Business.dll"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require(value, message):
    if not value:
        raise AssertionError(message)


class Probe:
    def __init__(self, out, dotnet):
        require(os.name == "nt" and not out.exists() and not out.is_relative_to(ROOT), "new external Windows output required")
        out.mkdir(parents=True)
        self.out, self.net = out, dotnet
        self.env = dict(os.environ, DOTNET_CLI_HOME=str(out / "cli"), DOTNET_CLI_TELEMETRY_OPTOUT="1",
                        DOTNET_NOLOGO="1", NUGET_PACKAGES=str(out / "packages"))
        self.events = []
        self.issuer = [dotnet, out / "tool/Nova.Issuer.dll"]
        self.key = out / "probe.bin"
        (out / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>")
        for src, name in ((ROOT / "sdk/packaging/application/signing", "signing"),
                          (ROOT / "hosts/windows/application/boot", "host/boot")):
            shutil.copytree(src, out / name)
        for name in ("Host.cs", "Host.csproj"):
            shutil.copyfile(HERE / name, out / "host" / name)

    def call(self, label, *cmd, error=None):
        result = subprocess.run(cmd, cwd=self.out, env=self.env, capture_output=True, timeout=180)
        return self.check(label, result.returncode, result.stdout, result.stderr, error)

    def check(self, label, code, stdout, stderr, error=None):
        try:
            data = json.loads((stdout.strip() or stderr.strip()).decode("utf-8"))
        except ValueError as error:
            raise AssertionError((label, code, stdout[:1024], stderr[:1024])) from error
        require(code == (0 if error is None else 2) and data["ok"] == (error is None), (label, code, data))
        if error:
            require(error in data["error"], (label, data, error))
        self.events.append(dict(label=label, code=code, data=data))
        (self.out / "calls.json").write_text(json.dumps(self.events, indent=2), encoding="utf-8")
        return data

    def build(self, label, project, target, *options):
        action = "publish" if project.name == "Host.csproj" else "build"
        run = subprocess.run([self.net, action, project, "-m:1", "-c", "Release", "-o", target,
                              "--artifacts-path", self.out / "obj" / label, "--disable-build-servers",
                              "-p:UseSharedCompilation=false", "-p:DebugType=none", "-p:NuGetAudit=false",
                              "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
                              "-p:ImportDirectoryPackagesProps=false", *options],
                             cwd=self.out, env=self.env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
        log = self.out / (label + ".log")
        log.write_bytes(run.stdout)
        require(run.returncode == 0, str(log))

    def business(self, name, value, project="counter", pin=None):
        source = self.out / "compiled" / name
        source.mkdir(parents=True)
        shutil.copyfile(HERE / "Business.csproj", source / "Business.csproj")
        (source / "Game.cs").write_text(
            "namespace Project; public sealed class Game : Nova.Application.IApplication {"
            f"public int Evaluate(int input) => input + {value};" "}", encoding="utf-8")
        host = self.app / "Nova.Desktop.dll"
        self.build(name, source / "Business.csproj", source / "result", "-p:NovaProject=" + project,
                   "-p:Profile=" + self.profile, "-p:HostPath=" + str(host), "-p:NovaHostPin=" + (pin or digest(host)))
        return source / "result" / MODULE

    def sign(self, label, file, *options, error=None):
        mode = "candidate" if options else "sign"
        return self.call(label, *self.issuer, mode, "--key", self.key, "--app", self.app, "--module", file,
                         "--sdk", SDK, *options, error=error)

    def independent(self, profile):
        self.profile, self.app = profile, self.out / profile
        self.save = self.out / ("saves " + profile)
        self.build("boot-" + profile, self.out / "host/Host.csproj", self.app, "-p:NovaTrust=" + self.trust,
                   "-p:Profile=" + profile)
        for part in ("host/fxr/", "shared/Microsoft.NETCore.App/"):
            shutil.copytree(self.net.parent / part / RUNTIME, self.app / "runtime" / part / RUNTIME)
        for name in ("art/brush.png", "project/Assets/shape.json", "project/assets.ids.json", "project/types.json"):
            path = self.app / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"input")
        self.host = self.app / "Nova.Desktop.exe"
        self.api = ["--app", self.app, "--trust", self.trust, "--sdk", SDK]
        if profile == "preview":
            self.sign("other-project", self.business("foreign", 40, project="another"), error="module_project")
            self.sign("wrong-host", self.business("obsolete", 50, pin="0" * 64), error="module_host")
        approved = self.sign("installed-" + profile, self.business("original-" + profile, 1))
        self.base = approved["baselineSha256"]
        self.modules = {"A": approved["moduleSha256"]}
        checked = self.call("public-verification", *self.issuer, "verify", *self.api)
        require(approved == checked, "signature readback")
        self.launch("first-" + profile)
        require(not list(self.app.rglob("issuer.bin")) and not list(self.app.rglob("probe.bin")), "private material")
        self.call("wrong-trust", *self.issuer, "verify", "--app", self.app, "--sdk", SDK,
                  "--trust", "invalid", error="issuer_mismatch")
        for name, expected in (("business/" + MODULE, "module_digest"), ("business/manifest.json", "manifest_signature"),
                               ("business/manifest.sig", "manifest_signature"), ("project/types.json", "file_changed"),
                               ("art/brush.png", None), ("project/Assets/shape.json", None), ("project/assets.ids.json", None)):
            path = self.app / name
            original = path.read_bytes()
            path.write_bytes(bytes([original[0] ^ 1]) + original[1:])
            try:
                self.launch("changed-" + name, error=expected or ("file_changed" if profile == "pack" else None))
            finally:
                path.write_bytes(original)
        path = self.app / "business" / MODULE
        path.rename(self.out / "saved.dll")
        self.launch("missing", error="module_missing")
        (self.out / "saved.dll").rename(path)
        tx = self.app / (".nova-edit-" + "12" * 32)
        tx.mkdir()
        for name in ("intent.json", "payload-0", "result.json"):
            (tx / name).write_bytes(b"fixture")
        self.launch("edit-receipts", error="edit_forbidden" if profile == "pack" else None)
        (tx / "unexpected.dll").write_bytes(b"fixture")
        self.launch("wrong-edit-receipt", error="edit_forbidden" if profile == "pack" else "edit_file")
        tx.rename(self.out / ("preserve-edit-" + profile))
        self.launch("recovered-" + profile)

    def launch(self, label, version="A", *, mode="run", error=None, reason=None):
        data = self.call(label, self.host, self.save, mode, error=error)
        if not error:
            require(data["reason"] == reason and data["version"] == version and data["module"] == self.modules[version],
                    (label, data))
            require(data["first"] == data["second"] == dict(A=5, Next=6, Last=7)[version], label)
            if mode != "unconfirmed":
                health = [json.loads(p.read_bytes()) for p in (self.save / "business").glob("health-*.json")]
                require(any(v["pid"] == data["pid"] and v["moduleSha256"] == data["module"] and
                            v["baselineSha256"] == self.base and v["submission"] == 1 and v["version"] == version and
                            v["application"] == "counter" and v["profile"] == self.profile for v in health), label)
        return data

    def stage(self, version, error=None):
        return self.call("stage-" + version, *self.issuer, "stage", *self.api, "--save", self.save,
                         "--candidate", self.out / version, error=error)

    def pause(self, expected, action, error=None):
        with subprocess.Popen([self.host, self.save, "pause"], cwd=self.out, env=self.env,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as host:
            try:
                with ThreadPoolExecutor(max_workers=1) as reader:
                    try:
                        started = json.loads(reader.submit(host.stdout.readline).result(timeout=30))
                    except Exception:
                        host.kill()
                        raise
                require(started["ready"] and started["version"] == expected, started)
                action()
                stdout, stderr = host.communicate(b"resume\n", timeout=15)
                result = self.check("running-" + expected, host.returncode, stdout, stderr, error)
                if error is None:
                    require(result["version"] == expected and result["first"] == result["second"] == started["first"],
                            result)
            finally:
                if host.poll() is None:
                    host.kill()

    def exercise(self):
        self.build("issuer", self.out / "signing/Issuer.csproj", self.out / "tool")
        init = self.call("init", *self.issuer, "init", "--key", self.key)
        self.trust = init["trust"]
        original = digest(self.key)
        self.call("no-overwrite", *self.issuer, "init", "--key", self.key, error="")
        require(original == digest(self.key), "key changed")
        self.call("no-replacement", *self.issuer, "public", "--key", self.out / "absent", error="")
        require(not (self.out / "absent").exists(), "implicit key created")
        require(self.call("public", *self.issuer, "public", "--key", self.key) == init, "key readback")
        self.independent("pack")
        self.independent("preview")
        for mode in ("bad-health", "zero", "duplicate"):
            self.launch(mode, mode=mode, error="health_invalid")
        # Only now create new arithmetic code for this standalone counter fixture.
        for version, value in (("Next", 2), ("Last", 3)):
            issued = self.sign(version, self.business(version, value), "--version", version, "--out", self.out / version)
            self.modules[version] = issued["moduleSha256"]
            require(issued["baselineSha256"] == self.base, "host changed")
        self.pause("A", lambda: self.stage("Next"))
        self.stage("Next", "update_busy")
        self.launch("first-new", "Next")
        self.launch("confirmed", "Next")
        self.stage("Last")
        current = self.save / "business" / self.base
        read = lambda: json.loads((current / "selection.json").read_bytes())
        pending = read()["Ready"]["Id"].replace("-", "")
        (current / pending / MODULE).rename(self.out / "missing.dll")
        self.launch("lost-after-staging", "Next", reason="candidate_changed")
        self.stage("Last", "update_ineligible")
        confirmed = read()["Current"]["Id"].replace("-", "")
        (current / confirmed / MODULE).rename(self.out / "bad-confirmed.dll")
        self.launch("invalid-confirmed", reason="confirmed_changed")
        self.save = self.out / "non-confirmed"
        self.stage("Next")
        self.launch("unconfirmed", "Next", mode="unconfirmed")
        self.launch("rollback", reason="unconfirmed")
        self.launch("isolated")
        self.save = self.out / "late"
        self.stage("Next")
        self.pause("Next", lambda: self.launch("superseded", reason="unconfirmed"), "stale_health")
        self.launch("late-recovered")
        self.save = self.out / "write-denied"
        self.stage("Next")
        self.launch("valid-before-locked-write", "Next")
        self.stage("Last")
        current = self.save / "business" / self.base
        journal = current / "selection.json"
        before = digest(journal)
        # The open reader permits reading the old state but prevents atomic replacement on Windows.
        with journal.open("rb"):
            self.launch("intent-write-denied", "Next", reason="attempt_write")
            require(digest(journal) == before, "write failure did not preserve selection")
        self.launch("after-denial", "Next", reason="unconfirmed")
        self.launch("confirmed-survives", "Next")
        self.save = self.out / "history"
        self.stage("Next")
        self.launch("confirm-next", "Next")
        self.stage("Last")
        self.launch("confirm-last", "Last")
        current = self.save / "business" / self.base
        confirmed = read()["Current"]["Id"].replace("-", "")
        (current / confirmed / MODULE).rename(self.out / "superseded.dll")
        self.launch("fallback-previous", "Next", reason="confirmed_changed")
        self.launch("previous-offline", "Next")
        self.save = self.app / "bad-saves"
        self.launch("save-path-crossed", error="saves_inside_install")
        require(not self.save.exists(), "wrote to install")
        self.save = self.out / "race"
        started = [subprocess.Popen([self.host, self.save, "run"], cwd=self.out, env=self.env,
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE) for _ in range(4)]
        pids = set()
        for host in started:
            stdout, stderr = host.communicate(timeout=30)
            data = self.check("two-instances", host.returncode, stdout, stderr)
            require(data["module"] == self.modules["A"] and data["first"] == data["second"] == 5, data)
            pids.add(data["pid"])
        records = [json.loads(p.read_bytes()) for p in (self.save / "business").glob("health-*.json")]
        require({r["pid"] for r in records} == pids and len(pids) == 4, "did not retain concurrent launches")
        for i in range(34):
            self.launch("ring-" + str(i))
        require(len(list((self.save / "business").glob("health-*.json"))) == 32, "health not bounded")
        require(original == digest(self.key), "key replaced")
        return dict(ok=True, kind="CPU-only", calls=len(self.events), refused=sum(x["code"] != 0 for x in self.events),
                    sha256=digest(self.out / "calls.json"), modules=self.modules)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("dotnet", "out"):
        parser.add_argument("--" + key, required=True, type=lambda v: Path(v).resolve())
    args = parser.parse_args()
    print(json.dumps(Probe(args.out, args.dotnet).exercise()))

"""PLRISK-01. Run the RFBOOT selector on Windows x64 after trimming its client.

Only the test author can compile and sign a rule. Host.exe gets a private
runtime, one sealed installation, one state directory and no build tools.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import threading
import uuid
from zipfile import ZipFile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


boot = load("rfboot", ROOT / "tests/refactor/startup/run.py")
audit = load("risk_audit", HERE / "audit.py")
require, digest, snapshot = boot.require, boot.digest, boot.snapshot


def save(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def journal(state):
    path = state / "selection.json"
    return json.loads(path.read_bytes()) if path.exists() else None


def slot(state, key):
    return state / uuid.UUID(journal(state)[key]["DirectoryId"]).hex


class Probe(boot.Run):
    def __init__(self, out, dotnet, linker, log, errors):
        super().__init__(out, log, errors)
        self.dotnet = dotnet
        self.shared = dotnet.parent / "shared/Microsoft.NETCore.App/10.0.16"
        self.runtime_dir = out / "runtime"
        self.control = out / "control"
        self.cache = out / "publications"
        self.state = out / "cases" / "initial"
        self.env.update(DOTNET_ROOT_X64=str(dotnet.parent), DOTNET_ROOT=str(dotnet.parent),
                        DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_SKIP_FIRST_TIME_EXPERIENCE="1")
        for key in list(self.env):
            if key.startswith(("DOTNET_STARTUP_HOOKS", "DOTNET_ADDITIONAL_DEPS", "DOTNET_SHARED_STORE",
                               "DOTNET_ROLL_FORWARD", "DOTNET_HOST_TRACE", "COREHOST_TRACE")):
                del self.env[key]
        self.client_env = dict(self.env, DOTNET_ROOT_X64=str(self.runtime_dir),
                               DOTNET_ROOT=str(self.runtime_dir), PATH=os.environ["SystemRoot"] + r"\System32")
        for name in ("host/fxr/10.0.16", "shared/Microsoft.NETCore.App/10.0.16"):
            shutil.copytree(dotnet.parent / name, self.runtime_dir / name)
        save(out / "runtime.json", snapshot(self.runtime_dir))
        require(digest(linker) == audit.LINKER, "wrong linker")
        with ZipFile(linker) as package:
            for name in package.namelist():
                if name.startswith("tools/net/") and not name.endswith("/"):
                    package.extract(name, out)
        for file in (Path(__file__).resolve(), HERE / "audit.py", HERE / "roots.xml"):
            self.inputs[file.relative_to(ROOT).as_posix()] = digest(file)
        self.record("inputs", expected=audit.POINTS, results=audit.RESULTS,
                    runtime=digest(out / "runtime.json"), linker=digest(linker))

    def project(self, name, *files, parent=""):
        if name != "Host":
            return super().project(name, *files, parent=parent)
        dest = super().project(name, "VerifiedPackage.cs")
        for file in ("GameSession.cs", "ActivationStore.cs"):
            self.stage(boot.SOURCE / "Recovery" / file, dest / file)
        self.stage(HERE / "Program.cs", dest / "Program.cs")
        return dest

    def compile(self, project, *args):
        src = super().compile(project, *args)
        if project.name != "Host":
            return src
        linked = self.build / "linked"
        # The framework stays outside this link. Its I/O errors must still match
        # Host's catch filters even if the application never constructs one.
        for dest, options in ((self.control, []), (linked, ["--disable-opt", "unusedtypechecks", "Host"])):
            self.invoke(self.dotnet, self.out / "tools/net/illink.dll",
                        "-d", src, "-d", self.shared, "--action", "skip", "--trim-mode", "skip",
                        "--action", "link", "Binding", "--action", "link", "Host", *options,
                        "--deterministic", "--skip-unresolved", "false", "-x", HERE / "roots.xml",
                        "-a", src / "Host.dll", "entrypoint", "-out", dest)
            for name in ("Host.exe", "Host.deps.json", "Host.runtimeconfig.json"):
                shutil.copyfile(src / name, dest / name)
        for name in ("Host.dll", "Binding.dll"):
            self.record("trim", name=name, before=(src / name).stat().st_size,
                        after=(linked / name).stat().st_size, beforeHash=digest(src / name),
                        afterHash=digest(linked / name))
        return linked

    def reference(self, issuer, source, operation):
        # Rebind identical rule bytes to the alternate client. This deliberately
        # broken client must not be accepted as a successful recovery.
        initial = operation == "boot"
        if initial:
            shutil.copyfile(self.install / "scores.json", self.control / "scores.json")
        dest = self.control / "baseline" if initial else self.out / "control-incomplete"
        shutil.copytree(source, dest)
        fields = audit.read(dest / "manifest.json")
        fields.update(host=digest(self.control / "Host.dll"), binding=digest(self.control / "Binding.dll"))
        boot.seal(issuer, dest, fields)
        cmd = [self.control / "Host.exe", operation, self.out / "control-state", "-", "-" if initial else dest]
        process = subprocess.run(cmd, cwd=self.out, env=self.client_env, capture_output=True, timeout=30)
        rows = [json.loads(line) for line in process.stdout.splitlines()]
        self.record("reference", operation=operation, client=snapshot(self.control),
                    status=process.returncode, events=rows, stderr=process.stderr.decode("utf-8"))
        if initial:
            require(process.returncode == 0, "control installation not functional")
            audit.check_frame("control", rows, "A", None, self.out)

    def write_update(self, issuer, version, limit):
        """Materialize a new client-specific test rule only after the previous frame."""
        require(snapshot(self.install) == self.frozen, "installation changed before authoring")
        work = self.build / version
        dest = self.cache / version
        require(not work.exists() and not dest.exists(), "source must be new")
        helper = self.project("Eligibility", parent=version)
        rule = work / "Rule"
        rule.mkdir()
        (rule / "Rule.csproj").write_text(
            """<Project Sdk="Microsoft.NET.Sdk"><ItemGroup>
  <Reference Include="Binding" HintPath="$(Installed)/Binding.dll" Private="false"/>
  <ProjectReference Include="../Eligibility/Eligibility.csproj"/>
</ItemGroup></Project>""", encoding="utf-8")
        (helper / "Score.cs").write_text(
            f"namespace Business; public static class Score {{ public static bool "
            f"For{version}(int points) => points >= {limit}; }}\n", encoding="utf-8")
        (rule / "Reward.cs").write_text(
            f"namespace Business; public sealed class Reward : Startup.IRule {{ "
            f"public bool CanClaim(int points) => Score.For{version}(points); }}\n", encoding="utf-8")
        self.record("authored", version=version, source=snapshot(work))
        binaries = self.compile(rule, "-p:Installed=" + str(self.install))
        dest.mkdir(parents=True)
        for file in ("Rule.dll", "Eligibility.dll"):
            shutil.copyfile(binaries / file, dest / file)
        fields = json.loads((self.baseline / "manifest.json").read_bytes())
        fields.update(version=version, module=digest(dest / "Rule.dll"),
                      eligibility=digest(dest / "Eligibility.dll"))
        boot.seal(issuer, dest, fields)
        self.record("issued", version=version, fields=fields, digests=snapshot(dest))

    @contextmanager
    def start(self, state, tag, operation="boot", pause="-", package=None):
        cmd = [self.host, operation, state, pause, package or "-"]
        require(snapshot(self.install) == self.frozen, "client changed before start")
        before = journal(state)
        with subprocess.Popen(cmd, cwd=self.out, env=self.client_env, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=self.errors, encoding="utf-8") as child:
            timer = threading.Timer(240, child.kill)
            timer.start()
            self.record("start", tag=tag, pid=child.pid, case=state.name, operation=operation,
                        pause=pause, before=before, source=self.cache.exists())
            try:
                yield child
                require(child.poll() is not None, f"{tag}: child still running")
            finally:
                timer.cancel()
                if child.poll() is None:
                    child.kill()
                self.record("exit", tag=tag, pid=child.pid, status=child.wait(timeout=10),
                            after=journal(state))

    def collect(self, child, tag, until=None):
        rows = []
        for line in iter(child.stdout.readline, ""):
            row = json.loads(line)
            require(row["pid"] == child.pid, f"{tag}: wrong process")
            rows.append(row)
            self.record("event", tag=tag, row=row)
            if row["kind"] == until:
                return rows
        require(not until, f"{tag}: no {until}: {rows}")
        return rows

    def finish(self, child, tag, error=None):
        rows = self.collect(child, tag)
        require(child.wait(timeout=15) == int(bool(error)), f"{tag} exit: {rows}")
        if error:
            require(rows[-1]["kind"] == "error" and rows[-1]["reason"] == error,
                    f"{tag}: expected {error}: {rows}")
        return rows

    def publish(self, state, tag, version, error=None):
        with self.start(state, tag, "stage", package=self.cache / version) as child:
            self.finish(child, tag, error)

    def play(self, state, tag, version, reason=None):
        with self.start(state, tag) as child:
            rows = self.finish(child, tag)
            audit.check_frame(tag, rows, version, reason, self.out)

    def offline(self, state, tag, version):
        # Remove all publication paths. The host keeps only its verified slots.
        parked = self.out / "detached"
        require(self.cache.resolve().parent == self.out and not parked.exists(), "invalid mount")
        self.cache.rename(parked)
        try:
            with self.start(state, tag) as child:
                rows = self.finish(child, tag)
        finally:
            require(parked.resolve().parent == self.out and not self.cache.exists(), "invalid restore")
            parked.rename(self.cache)
        audit.check_frame(tag, rows, version, None, self.out)

    def publish_while_running(self, issuer, current, next_version, limit):
        tag = current + ".running"
        with self.start(self.state, tag, pause="hold") as child:
            first = self.collect(child, tag, until="hold")
            audit.check_frame(tag, first, current, None, self.out)
            self.write_update(issuer, next_version, limit)
            self.publish(self.state, next_version + ".stage", next_version)
            boot.send(child, "continue")
            self.finish(child, tag)
        self.play(self.state, next_version + ".commit", next_version)
        self.offline(self.state, next_version + ".offline", next_version)

    def setup(self, issuer):
        self.client(issuer)
        require((self.target, self.runtime, self.tfm) == ("win-x64", "10.0.16", "net10.0"),
                "unexpected runtime")
        save(self.out / "installed.json", self.frozen)
        self.reference(issuer, self.baseline, "boot")
        self.publish_while_running(issuer, "A", "B", 12)
        self.confirmed = self.out / "confirmed"
        shutil.copytree(self.state, self.confirmed)
        self.record("confirmed", files=snapshot(self.confirmed), journal=journal(self.confirmed))
        self.publish_while_running(issuer, "B", "C", 11)
        # The same assembly is deliberately present outside the installation.
        # It must not make an incomplete package loadable.
        shutil.copyfile(self.cache / "C/Eligibility.dll", self.out / "Eligibility.dll")
        incomplete = self.cache / "incomplete"
        shutil.copytree(self.cache / "C", incomplete, ignore=shutil.ignore_patterns("Eligibility.dll"))
        self.reference(issuer, incomplete, "stage")
        state = self.clone("missing")
        self.publish(state, "missing.stage", "incomplete", "missing_dependency")
        self.play(state, "missing.keep", "B")
        self.publish(state, "missing.correct", "C")
        self.play(state, "missing.retry", "C")
        self.write_update(issuer, "C2", 11)

    def clone(self, case):
        state = self.state.parent / case
        shutil.copytree(self.confirmed, state)
        require(snapshot(state) == snapshot(self.confirmed), "B copy changed")
        return state

    def prepare_case(self, case):
        state = self.clone(case)
        self.publish(state, case + ".stage", "C")
        return state

    def recover(self, state):
        name = state.name
        self.publish(state, name + ".refuse", "C", "quarantined")
        self.play(state, name + ".stable", "B")
        self.publish(state, name + ".correct", "C2")
        self.play(state, name + ".retry", "C2")
        self.offline(state, name + ".offline", "C2")

    def exercise(self):
        state = self.prepare_case("changed")
        (slot(state, "Pending") / "Eligibility.dll").unlink()
        self.play(state, "changed.keep", "B", "candidate_changed")
        self.recover(state)

        state = self.prepare_case("denied")
        (state / "attempt.next").mkdir()
        self.play(state, "denied.keep", "B", "attempt_write")
        (state / "attempt.next").rmdir()
        self.recover(state)

        state = self.prepare_case("busy")
        with (state / "selection.json").open("rb"):
            self.play(state, "busy.keep", "B", "attempt_write")
            self.record("intent", journal=journal(state), intent=audit.read(state / "attempt.next"))
            self.play(state, "busy.repeat", "B", "unconfirmed")
        self.play(state, "busy.release", "B", "unconfirmed")
        self.recover(state)

        state = self.prepare_case("race")
        with self.start(state, "race.old", pause="healthy") as child:
            self.collect(child, "race.old", until="healthy")
            with (state / "selection.json").open("rb"):
                self.play(state, "race.keep", "B", "unconfirmed")
            boot.send(child, "continue")
            self.finish(child, "race.old", "stale_health")
        self.play(state, "race.release", "B", "unconfirmed")
        self.recover(state)

        for point in audit.CUTS:
            state = self.prepare_case(point)
            tag = point + ".cut"
            with self.start(state, tag, pause=point) as child:
                self.collect(child, tag, until=point)
                child.kill()
                require(child.wait(timeout=10) != 0 and not child.stdout.read(), "missed cut")
            if point != "confirmed.after":
                self.play(state, point + ".keep", "B", "unconfirmed")
                self.recover(state)
            else:
                self.offline(state, point + ".offline", "C")
                (slot(state, "Current") / "Eligibility.dll").unlink()
                self.play(state, point + ".previous", "B", "confirmed_changed")
                (slot(state, "Current") / "Eligibility.dll").unlink()
                self.play(state, point + ".baseline", "A", "confirmed_changed")


def run(dotnet, linker, out):
    dotnet = dotnet.resolve(strict=True)
    out = out.resolve()
    require(os.name == "nt" and not out.is_relative_to(ROOT), "new external Windows path required")
    require(not out.is_relative_to(dotnet.parent), "output overlaps SDK")
    out.mkdir(parents=True)
    os.environ["PATH"] = str(dotnet.parent) + os.pathsep + os.environ["PATH"]
    with (out / "build.log").open("x", encoding="utf-8") as log, \
            (out / "stderr.log").open("x", encoding="utf-8") as errors:
        h = Probe(out, dotnet, linker, log, errors)
        tool = h.prepare()
        with boot.pipe([tool], out, h.env, errors, 720) as issuer:
            h.setup(issuer)
        h.record("issuer-exited")
        h.exercise()
        for path, pin in h.inputs.items():
            require(digest(ROOT / path) == pin, f"{path} changed")
    save(out / "inputs.json", h.inputs)
    result = audit.verify(out)
    save(out / "result.json", result)
    print(json.dumps(result, ensure_ascii=False))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("dotnet", "linker", "out"):
        parser.add_argument("--" + arg, type=Path, required=True)
    run(**vars(parser.parse_args()))

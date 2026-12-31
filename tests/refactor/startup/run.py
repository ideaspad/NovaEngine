"""RFBOOT-01: python -B tests/refactor/startup/run.py --out <new outside directory>.

The runner stages all projects and the SDK into that directory, targeting the
installed .NET SDK. The issuer lives only for one run and never exports its key.
Assembly isolation confines dependency lookup, not execution of untrusted code.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import threading
import time
from contextlib import contextmanager

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / "probes/refactor/startup"
SDK = ROOT / "sdk/csharp"
POINTS = [9, 10, 11, 12]
EXPECTED = {"A": [False, True, True, True], "B": [False, False, False, True]}


def require(condition, reason):
    if not condition:
        raise AssertionError(reason)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def snapshot(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in sorted(root.rglob("*")) if p.is_file()}


@contextmanager
def pipe(args, cwd, env, stderr, timeout):
    with subprocess.Popen(args, cwd=cwd, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=stderr, encoding="utf-8") as child:
        timer = threading.Timer(timeout, child.kill)
        timer.start()
        try:
            yield child
            child.stdin.close()
            require(child.wait(timeout=10) == 0, f"{args} failed. Check stderr.log")
        finally:
            timer.cancel()
            if child.poll() is None:
                child.kill()


def send(child, text):
    child.stdin.write(text + "\n")
    child.stdin.flush()


def seal(issuer, folder, fields):
    manifest = json.dumps(fields, sort_keys=True, separators=(",", ":")).encode()
    (folder / "manifest.json").write_bytes(manifest)
    send(issuer, base64.b64encode(manifest).decode())
    signature = base64.b64decode(issuer.stdout.readline().strip(), validate=True)
    require(len(signature) == 64, "publisher did not sign")
    (folder / "manifest.sig").write_bytes(signature)


class Run:
    def __init__(self, out, log, errors):
        self.out, self.log, self.errors = out, log, errors
        self.install = out / "install"
        self.host = self.install / "Host.exe"
        self.build = out / "build"
        self.build.mkdir()
        self.env = dict(os.environ, DOTNET_CLI_HOME=str(out / "home"), DOTNET_NOLOGO="1",
                        DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_CLI_TELEMETRY_OPTOUT="1",
                        DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", NUGET_PACKAGES=str(out / "nuget"),
                        TEMP=str(out / "temp"), TMP=str(out / "temp"))
        (out / "temp").mkdir()
        self.events = []
        self.inputs = {str(Path(__file__).relative_to(ROOT).as_posix()): digest(Path(__file__))}
        self.digests = {}

    def record(self, action, **data):
        entry = dict(action=action, timeNs=time.time_ns(), **data)
        self.events.append(entry)
        with (self.out / "events.jsonl").open("a", encoding="utf-8") as log:
            print(json.dumps(entry), file=log)

    def invoke(self, *args):
        print(subprocess.list2cmdline(args), file=self.log, flush=True)
        return subprocess.run(args, cwd=self.build, env=self.env, stdout=self.log, stderr=self.errors,
                              timeout=180, check=True)

    def stage(self, source, target):
        self.inputs[source.relative_to(ROOT).as_posix()] = digest(source)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
        require(digest(target) == digest(source), "source changed during copy")

    def project(self, name, *files, parent=""):
        dest = self.build / parent / name
        for file in (name + ".csproj", *files):
            self.stage(SOURCE / name / file, dest / file)
        return dest

    def compile(self, project, *args):
        name = project.name
        self.invoke("dotnet", "build", project / (name + ".csproj"), "-c", "Release", "-m:1",
                    "-nr:false", "-p:UseSharedCompilation=false", *args)
        return project / "bin/Release" / self.tfm

    def prepare(self):
        version = subprocess.check_output(["dotnet", "--version"], env=self.env, cwd=self.build,
                                          text=True).strip()
        major = int(version.split(".")[0])
        require(major >= 10, ".NET SDK 10+ required")
        self.tfm = f"net{major}.0"
        self.record("environment", sdk=version, python=platform.python_version(), os=platform.platform(),
                    invocation=sys.argv, checkout=str(ROOT))
        (self.build / "NuGet.Config").write_text(
            "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
        (self.build / "Directory.Build.props").write_text(
            f"""<Project><PropertyGroup>
  <TargetFramework>{self.tfm}</TargetFramework>
  <Nullable>enable</Nullable><ImplicitUsings>enable</ImplicitUsings>
  <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
  <DebugType>none</DebugType>
</PropertyGroup></Project>""", encoding="utf-8")
        return self.compile(self.project("Publisher", "Program.cs")) / "Publisher.exe"

    def client(self, issuer):
        public_key = base64.b64decode(issuer.stdout.readline().strip(), validate=True)
        self.target, self.runtime = issuer.stdout.readline().strip().split()
        require(self.target == "win-x64", f"Windows x64 probe expected, got {self.target}")
        binding = self.project("Binding", "IRule.cs")
        for file in ("generate.py", "Nova.Language.cs", "abi.json"):
            self.stage(SDK / file, self.build / "sdk" / file)
        self.stage(SDK / "Nova.Game.cs", binding / "Nova.Game.cs")
        host = self.project("Host", "Program.cs", "VerifiedPackage.cs")
        (host / "publisher.spki").write_bytes(public_key)
        identity = hashlib.sha256(json.dumps(self.inputs, sort_keys=True).encode()).hexdigest()
        self.invoke(sys.executable, "-I", "-B", self.build / "sdk/generate.py", "--no-halo",
                    "--platform", "windows", "--build-id", identity, "--out", binding)
        shutil.copytree(self.compile(host), self.install)
        (self.install / "scores.json").write_text(json.dumps(POINTS), encoding="utf-8")
        self.baseline = self.install / "baseline"
        self.issue(issuer, "A", self.baseline)
        self.frozen = snapshot(self.install)
        self.record("sealed", digests=self.frozen, sdkBuildId=identity, runtime=self.runtime,
                    inputs=self.inputs.copy())

    def issue(self, issuer, version, folder):
        if version == "B":
            self.project("Eligibility", "Score.cs", parent=version)
        rule = self.project("Rule", version + ".cs", parent=version)
        out = self.compile(rule, "-p:Installed=" + str(self.install))
        folder.mkdir(parents=True)
        shutil.copyfile(out / "Rule.dll", folder / "Rule.dll")
        if version == "B":
            shutil.copyfile(out / "Eligibility.dll", folder / "Eligibility.dll")
        self.digests[version] = digest(folder / "Rule.dll")
        fields = dict(format="nova-reward/1", app="reward", target=self.target, runtime=self.runtime,
                      host=digest(self.install / "Host.dll"), binding=digest(self.install / "Binding.dll"),
                      content=digest(self.install / "scores.json"), entry="Business.Reward",
                      requiredFields="points:int32", version=version, module=self.digests[version],
                      eligibility=digest(folder / "Eligibility.dll") if version == "B" else "")
        seal(issuer, folder, fields)
        self.record("issued", version=version, fields=fields, digests=snapshot(folder))
        return fields

    def inspect(self, process, case, expected, rejection=None):
        line = process.stdout.readline()
        require(line, f"{case}: no startup receipt. Check stderr.log")
        receipt = json.loads(line)
        self.record("receipt", case=case, **receipt)
        require(receipt == dict(pid=process.pid, version=expected, module=self.digests[expected],
                                entry="Business.Reward", rejection=rejection, points=POINTS,
                                allowed=EXPECTED[expected], visible=EXPECTED[expected]),
                f"{case}: unexpected {receipt}")
        require(snapshot(self.install) == self.frozen, f"{case}: fixed installation changed")

    def launch(self, folder, expected, case, rejection=None):
        with pipe([self.host, folder], self.out, self.env, self.errors, 30) as process:
            self.inspect(process, case, expected, rejection)

    def verify(self, issuer):
        candidate = self.out / "candidate"
        with pipe([self.host], self.out, self.env, self.errors, 240) as a:
            self.inspect(a, "before_B", "A")
            require(not (self.build / "B").exists(), "B build must start after A is running")
            fields = self.issue(issuer, "B", candidate)
            require(self.digests["A"] != self.digests["B"], "same module")
            send(a, "evaluate")
            self.inspect(a, "after_B_staged", "A")

        # Keep a tempting loose copy outside the package during all dependency checks.
        shutil.copyfile(candidate / "Eligibility.dll", self.out / "Eligibility.dll")
        cases = [
            ("missing_dependency", "missing_dependency", None),
            ("bad_signature", "signature", None),
            ("new_field", "requiredFields", {"requiredFields": "points:int32,level:int32"}),
            ("wrong_binding", "binding", {"binding": "0" * 64}),
            ("wrong_target", "target", {"target": "other"}),
            ("wrong_content", "content", {"content": "0" * 64}),
            ("wrong_host", "host", {"host": "0" * 64}),
            ("bad_module", "module", None),
            ("bad_dependency", "dependency_digest", None),
            ("missing_declaration", "dependency_declaration", {"eligibility": ""}),
            ("wrong_entry", "entry", {"entry": "Business.Other"}),
            ("wrong_runtime", "runtime", {"runtime": "0.0.0"}),
            ("unexpected_field", "manifest", {"extra": "unknown"}),
        ]
        for name, reason, changes in cases:
            folder = self.out / "cases" / name
            shutil.copytree(candidate, folder)
            if changes:
                seal(issuer, folder, fields | changes)
            elif name == "missing_dependency":
                (folder / "Eligibility.dll").unlink()
            else:
                target = {"bad_signature": "manifest.sig", "bad_module": "Rule.dll",
                          "bad_dependency": "Eligibility.dll"}[name]
                path = folder / target
                data = bytearray(path.read_bytes())
                data[-1] ^= 1
                path.write_bytes(data)
            self.record("fault", case=name, digests=snapshot(folder))
            self.launch(folder, "A", name, reason)
            self.launch(candidate, "B", name + "_retry")
        return len(cases)


def run(out):
    require(os.name == "nt", "Windows required")
    out = Path(out).resolve()
    require(not out.is_relative_to(ROOT.resolve()), "output must be outside the repository")
    out.mkdir(parents=True, exist_ok=False)
    with (out / "build.log").open("w", encoding="utf-8") as log, \
            (out / "stderr.log").open("w", encoding="utf-8") as errors:
        harness = Run(out, log, errors)
        issuer = harness.prepare()
        with pipe([issuer], out, harness.env, errors, 600) as signer:
            harness.client(signer)
            faults = harness.verify(signer)
        for source, expected in harness.inputs.items():
            require(digest(ROOT / source) == expected, f"{source} changed during test")
        result = dict(task="RFBOOT-01", faults=faults, inputs=harness.inputs,
                      receipts=sum(e["action"] == "receipt" for e in harness.events),
                      install=snapshot(harness.install), modules=harness.digests)
        (out / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        print(f"RFBOOT-01 passed: {faults} refusals and retries, {result['receipts']} receipts, {out}")
        return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True, help="new directory outside checkout")
    run(parser.parse_args().out)

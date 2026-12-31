"""Build the RFPORT-04 desktop client separately from its signed rule packages."""
import base64
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
WEB = ROOT / "probes/refactor/targets/web"
spec = importlib.util.spec_from_file_location("rfboot", HERE.parents[1] / "startup/run.py")
boot = importlib.util.module_from_spec(spec)
spec.loader.exec_module(boot)
digest, require, snapshot = boot.digest, boot.require, boot.snapshot


def canonical(value):
    return json.dumps(value, separators=(",", ":"), sort_keys=True).encode()


def identity(value):
    return hashlib.sha256(canonical(value)).hexdigest()


class Client(boot.Run):
    def __init__(self, out, log, errors, kit):
        super().__init__(out, log, errors)
        self.kit = kit.resolve(strict=True)
        dotnet = self.kit / "dotnet"
        require((dotnet / "dotnet.exe").is_file() and (self.kit / "feed").is_dir(), "missing WASM kit")
        self.env.update(DOTNET_ROOT=str(dotnet), PATH=str(dotnet) + os.pathsep + self.env["PATH"],
                        DOTNET_MULTILEVEL_LOOKUP="0", MSBUILDDISABLENODEREUSE="1",
                        DOTNET_SKIP_WORKLOAD_INTEGRITY_CHECK="true", NUGET_CERT_REVOCATION_MODE="offline")
        for py in HERE.glob("*.py"):
            self.inputs[py.relative_to(ROOT).as_posix()] = digest(py)
        self.site = self.install / "site"
        self.packages = out / "packages"
        self.manifests = {}

    def prepare(self):
        # CreateProcess resolves a bare executable in the caller's PATH, before
        # consulting the child environment provided to subprocess.
        previous = os.environ["PATH"]
        try:
            os.environ["PATH"] = self.env["PATH"]
            return super().prepare()
        finally:
            os.environ["PATH"] = previous

    def invoke(self, program, *args):
        if program == "dotnet":
            program = self.kit / "dotnet/dotnet.exe"
        print(subprocess.list2cmdline([program, *args]), file=self.log, flush=True)
        return subprocess.run([program, *args], cwd=self.build, env=self.env, stdout=self.log,
                              stderr=self.errors, timeout=600, check=True)

    def client(self, issuer):
        key = issuer.stdout.readline().strip()
        require(base64.b64decode(key, validate=True), "issuer unavailable")
        _, version = issuer.stdout.readline().strip().split()
        require(self.tfm == "net10.0", "use a .NET 10 WASM kit")
        binding = self.project("Binding", "IRule.cs")
        for name in ("generate.py", "Nova.Language.cs", "abi.json"):
            self.stage(boot.SDK / name, self.build / "sdk" / name)
        self.stage(boot.SDK / "Nova.Game.cs", binding / "Nova.Game.cs")
        project = self.build / "WebHost"
        for name in ("Program.cs", "WebHost.csproj"):
            self.stage(WEB / name, project / name)
        for name in ("index.html", "boot.js", "store.js", "worker.js"):
            self.stage(WEB / name, self.site / name)
        build_id = identity(self.inputs)
        self.invoke(sys.executable, "-I", "-B", self.build / "sdk/generate.py", "--no-halo",
                    "--platform", "web", "--build-id", build_id, "--out", binding)
        self.invoke("dotnet", "publish", project / "WebHost.csproj", "-c", "Release",
                    "-m:1", "-nr:false", "-p:UseSharedCompilation=false", "--source", self.kit / "feed",
                    "-o", self.out / "publish")
        # This loopback server delivers raw bytes. Do not cache redundant static
        # compression variants or count them as browser dependencies.
        shutil.copytree(self.out / "publish/wwwroot/_framework", self.site / "_framework",
                        ignore=shutil.ignore_patterns("*.gz", "*.br"))
        dlls = list((self.site / "_framework").glob("Binding*.dll"))
        require(len(dlls) == 1 and digest(dlls[0]) == digest(binding / "bin/Release/net10.0/Binding.dll"),
                "installed and published bindings differ")
        native = self.kit / "dotnet/packs/Microsoft.NETCore.App.Runtime.Mono.browser-wasm" / version / \
            "runtimes/browser-wasm/native/dotnet.native.wasm"
        binaries = list((self.site / "_framework").glob("*.wasm"))
        require(len(binaries) == 1 and digest(binaries[0]) == digest(native), "unexpected WASM runtime")
        shutil.copyfile(dlls[0], self.install / "Binding.dll")
        (self.site / "scores.json").write_bytes(canonical(boot.POINTS))
        runtime = snapshot(self.site)
        require("_framework/dotnet.js" in runtime and any(p.endswith(".wasm") for p in runtime),
                "missing browser runtime")
        require(not any(Path(p).name.startswith(("Rule.", "Eligibility.")) for p in runtime),
                "business assembly already in client")
        self.contract = dict(format="nova-reward/1", app="reward", target="browser-wasm",
                             runtime=version, host=identity(runtime), binding=digest(self.install / "Binding.dll"),
                             content=digest(self.site / "scores.json"), entry="Business.Reward",
                             requiredFields="points:int32")
        (self.site / "client.json").write_bytes(canonical(dict(key=key, contract=self.contract)))
        self.issue_rule(issuer, "A", self.site / "baseline")
        (self.site / "files.json").write_bytes(canonical(snapshot(self.site)))
        self.pin = digest(self.site / "files.json")
        self.frozen = snapshot(self.install)
        self.record("sealed", host=self.contract, site=self.pin, build=build_id, files=self.frozen, wasm=digest(native),
                    interpreter=True, trimmed=False, inputs=self.inputs.copy())

    def issue_rule(self, issuer, name, folder):
        rule = self.project("Rule", name + ".cs", parent=name)
        if name == "B":
            self.project("Eligibility", "Score.cs", parent=name)
        compiled = self.compile(rule, "-p:Installed=" + str(self.install))
        folder.mkdir(parents=True)
        shutil.copyfile(compiled / "Rule.dll", folder / "Rule.dll")
        if name == "B":
            shutil.copyfile(compiled / "Eligibility.dll", folder / "Eligibility.dll")
        fields = self.contract | dict(version=name, module=digest(folder / "Rule.dll"),
                                       eligibility=digest(folder / "Eligibility.dll") if name == "B" else "")
        self.sign(issuer, folder, fields)
        return fields

    def sign(self, issuer, folder, fields):
        boot.seal(issuer, folder, fields)
        self.manifests[fields["version"]] = fields
        self.record("issued", manifest=fields, files=snapshot(folder))

    def updates(self, issuer):
        require(not (self.build / "B").exists(), "B present before A ran")
        candidate = self.packages / "B"
        fields = self.issue_rule(issuer, "B", candidate)
        require(fields["module"] != self.manifests["A"]["module"], "A and B must differ")
        # Corrected deliveries have new signed identities. A rejected delivery
        # cannot silently become eligible again by rewriting its cached bytes.
        for name in ("B2", "B3", "B4", "Wrong"):
            folder = self.packages / name
            shutil.copytree(candidate, folder)
            contract = fields | dict(version=name)
            if name == "Wrong":
                contract["binding"] = "0" * 64
            self.sign(issuer, folder, contract)
        # A real older helper with the same assembly name, for the cache-mix test.
        old = self.project("Eligibility", "Score.cs", parent="old")
        source = old / "Score.cs"
        source.write_text(source.read_text(encoding="utf-8").replace(">= 12", ">= 10"), encoding="utf-8")
        helper = self.compile(old) / "Eligibility.dll"
        require(digest(helper) != fields["eligibility"], "old helper must differ")
        shutil.copyfile(helper, self.packages / "old.dll")
        require(snapshot(self.install) == self.frozen, "client changed while building B")
        self.record("delivered", files=snapshot(self.packages), inputs=self.inputs.copy())

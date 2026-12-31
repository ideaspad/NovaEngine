"""RFPORT-03-PREP. Build in a new external directory, never install or launch on a device."""
from __future__ import annotations

import argparse
import base64
import hashlib
import importlib.util
import json
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import threading
from xml.etree import ElementTree

from check_receipts import load_trace, verify

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
APP = ROOT / "probes/refactor/targets/ios"
# Reuse the exact publisher, SDK staging, signed manifest format and independent
# business assembly builds that RFBOOT-02 exercised. Its CLI targets Windows.
spec = importlib.util.spec_from_file_location("rfboot", HERE.parents[1] / "startup/run.py")
boot = importlib.util.module_from_spec(spec)
spec.loader.exec_module(boot)
require, digest, snapshot = boot.require, boot.digest, boot.snapshot

# Microsoft.iOS.Ref.net11.0_27.2 27.2.11039, ref/net11.0/Microsoft.iOS.dll.
IOS_REFERENCE = "db18055a31a5ddce1898ca907d5931f27d029ae61ea85e0f42e17bd465cf69e3"


class Probe(boot.Run):
    def prepare_sdk(self, issuer, reference):
        key = base64.b64decode(issuer.stdout.readline().strip(), validate=True)
        self.target, self.runtime = issuer.stdout.readline().strip().split()
        binding = self.project("Binding", "IRule.cs")
        for name in ("generate.py", "abi.json", "Nova.Language.cs"):
            self.stage(boot.SDK / name, self.build / "sdk" / name)
        self.stage(boot.SDK / "Nova.Game.cs", binding / "Nova.Game.cs")
        for folder, path in (("Host", "VerifiedPackage.cs"), ("Recovery", "ActivationStore.cs"),
                             ("Recovery", "GameSession.cs")):
            self.stage(boot.SOURCE / folder / path, self.build / "NovaIosUpdate" / path)
        app = self.build / "NovaIosUpdate"
        for name in ("NovaIosUpdate.csproj", "Info.plist", "Program.cs", "UpdateSession.cs"):
            self.stage(APP / name, app / name)
        (app / "publisher.spki").write_bytes(key)
        self.sdk_id = hashlib.sha256(json.dumps(self.inputs, sort_keys=True).encode()).hexdigest()
        self.invoke(sys.executable, "-I", "-B", self.build / "sdk/generate.py", "--no-halo",
                    "--platform", "ios", "--build-id", self.sdk_id, "--out", binding)
        self.ref_hash = None
        if reference:
            require(reference.is_file() and digest(reference) == IOS_REFERENCE, "unexpected iOS reference")
            assembly = self.build / "Microsoft.iOS.dll"
            shutil.copyfile(reference, assembly)
            require(digest(assembly) == IOS_REFERENCE, "reference changed")
            self.compile(self.check_project("reference"), "-p:IosReference=" + str(assembly))
            self.ref_hash = IOS_REFERENCE
            self.record("uikit_compile_only", reference=self.ref_hash)
        return app

    def check_project(self, group):
        host = self.build / group / "HostCheck"
        shutil.copytree(self.build / "NovaIosUpdate", host)
        # Do not import the mobile project when compiling a net11.0 host.
        for name in ("HostCheck.csproj", "HostCheck.cs"):
            self.stage(HERE / name, host / name)
        shutil.copytree(self.build / "Binding", host.parent / "Binding")
        return host

    def mac_build(self, project, runtime, bundle_id):
        require(platform.system() == "Darwin" and platform.machine() == "arm64", "Apple Silicon Mac required")
        require(tuple(map(int, platform.mac_ver()[0].split("."))) >= (26, 6), "macOS 26.6+ required")
        require(runtime and re.fullmatch(r"11\.0\.\d+", runtime), "pass the installed iOS --runtime 11.0.x")
        require(re.fullmatch(r"[a-zA-Z0-9-]+(?:\.[a-zA-Z0-9-]+)+", bundle_id), "invalid bundle ID")
        xcode = subprocess.check_output(["xcodebuild", "-version"], text=True, env=self.env)
        sdk = subprocess.check_output(["xcrun", "--sdk", "iphoneos", "--show-sdk-version"],
                                      text=True, env=self.env).strip()
        require(xcode.startswith("Xcode ") and int(xcode.split()[1].split(".")[0]) >= 27
                and int(sdk.split(".")[0]) >= 27, "Xcode 27+ and iPhoneOS SDK required")
        self.record("apple_toolchain", xcode=xcode.strip(), sdk=sdk)
        self.target, self.runtime = "ios-arm64", runtime
        self.invoke("dotnet", "publish", project / "NovaIosUpdate.csproj", "-c", "Release", "-r", self.target,
                    "-p:RuntimeFrameworkVersion=" + runtime, "-p:ApplicationId=" + bundle_id, "-p:EnableCodeSigning=false",
                    "-p:CodesignRequireProvisioningProfile=false", "-p:BuildIpa=false",
                    "-p:UseSharedCompilation=false", "-m:1", "-nr:false")
        self.install = project / "bin/Release/net11.0-ios/ios-arm64/Host.app"
        require((self.install / "Host").is_file(), "missing iOS executable")

    def freeze(self, signer, args):
        app = self.prepare_sdk(signer, args.ios_ref)
        bundle_id = (args.bundle_id or "org.novaengine.rfport03") if args.mac else "host"
        if args.mac:
            self.mac_build(app, args.runtime, bundle_id)
        else:
            shutil.copytree(self.compile(self.check_project("desktop")), self.install)
        for name in ("Host.dll", "Binding.dll"):
            require((self.install / name).is_file(), f"missing packaged {name}, cannot bind the signed manifest")
        require(not any(p.name in {"Rule.dll", "Eligibility.dll"} for p in self.install.rglob("*")),
                "unexpected business binary in host")
        (self.install / "scores.json").write_text(json.dumps(boot.POINTS), encoding="utf-8")
        fields = self.issue(signer, "A", self.install / "baseline")
        if args.wait_for_signature:
            before = snapshot(self.install)
            print("Complete authorized signing separately. Waiting for the signed app at", self.install, flush=True)
            require(input("Type verified to continue: ") == "verified", "signing checkpoint not completed")
            self.invoke("codesign", "--verify", "--strict", "--deep", self.install)
            for name in ("Info.plist", "Host.dll", "Binding.dll", "scores.json", "baseline/manifest.json",
                         "baseline/manifest.sig", "baseline/Rule.dll"):
                require(digest(self.install / name) == before[name], "baseline modified during signing")
        self.frozen = snapshot(self.install)
        self.record("sealed", digests=self.frozen, inputs=self.inputs.copy(), sdkBuildId=self.sdk_id)
        self.expected = dict(mode="mac" if args.mac else "host", target=self.target, runtime=self.runtime, app=bundle_id,
                             host=fields["host"], binding=fields["binding"], content=fields["content"],
                             signed=args.wait_for_signature, sdkBuildId=self.sdk_id)

    def candidates(self, signer):
        require(not (self.build / "B").exists(), "B must be built after freezing A")
        b = self.inbox / "B"
        fields = self.issue(signer, "B", b)
        require(self.digests["A"] != self.digests["B"], "identical business images")
        for name in ("Trial", "BadSignature", "Missing"):
            shutil.copytree(b, self.inbox / name)
        boot.seal(signer, self.inbox / "Trial", fields | {"version": "Trial"})
        (self.inbox / "BadSignature/manifest.sig").write_bytes(bytes(64))
        # Removing a file from this freshly created test fixture exercises dependency rejection.
        (self.inbox / "Missing/Eligibility.dll").unlink()
        manifests = {name: digest(self.inbox / name / "manifest.json") for name in ("Trial", "B")}
        self.expected.update(manifests=manifests, modules=self.digests, packages=snapshot(self.inbox))
        self.record("candidates", manifests=manifests, files=self.expected["packages"])
        self.unchanged()

    def unchanged(self):
        require(snapshot(self.install) == self.frozen, "frozen app changed")

    def launch(self, version, signer=None):
        cmd = ["dotnet", self.install / "Host.dll", self.state]
        with subprocess.Popen(cmd, cwd=self.out, env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=self.errors, encoding="utf-8") as child:
            timer = threading.Timer(300, child.kill)
            timer.start()
            try:
                line = child.stdout.readline()
                require(line, f"no receipt for {version}, inspect stderr.log")
                first = json.loads(line)
                require(first["pid"] == child.pid and first["version"] == version, "wrong live process")
                self.record("process", pid=child.pid, boot=first["boot"], version=version)
                if signer:
                    self.candidates(signer)
                if version == "Trial":
                    require(first["kind"] == "held" and child.poll() is None, "missed pre-confirm checkpoint")
                    child.kill()
                    require(child.wait(timeout=10) != 0, "process termination missed")
                    self.record("killed", pid=child.pid)
                else:
                    if version == "A":
                        boot.send(child, "stage")
                    for line in child.stdout:
                        require(json.loads(line)["pid"] == child.pid, "mixed process")
                    require(child.wait(timeout=10) == 0, "probe failed, inspect stderr.log")
            finally:
                timer.cancel()
                if child.poll() is None:
                    child.kill()
        self.unchanged()


def run(args):
    out = args.out.resolve()
    require(not out.is_relative_to(ROOT), "use a new output outside the checkout")
    require(args.mac or not (args.wait_for_signature or args.runtime or args.offline_feed or args.bundle_id),
            "mac options require --mac")
    out.mkdir(parents=True, exist_ok=False)
    with (out / "build.log").open("w", encoding="utf-8") as log, \
            (out / "stderr.log").open("w", encoding="utf-8") as errors:
        h = Probe(out, log, errors)
        for name in ("run.py", "check_receipts.py"):
            h.inputs[(HERE / name).relative_to(ROOT).as_posix()] = digest(HERE / name)
        h.state = out / "data"
        h.inbox = (out if args.mac else h.state / "Documents") / "Candidates"
        publisher = h.prepare().with_suffix(".dll")
        require(h.tfm == "net11.0", ".NET SDK 11 required")
        if args.offline_feed:
            feed = args.offline_feed.resolve()
            require(feed.is_dir(), "missing offline package feed")
            config = h.build / "NuGet.Config"
            tree = ElementTree.parse(config)
            ElementTree.SubElement(tree.find("packageSources"), "add", key="offline", value=str(feed))
            tree.write(config, encoding="utf-8")
        with boot.pipe(["dotnet", publisher], out, h.env, errors, 1800) as signer:
            h.freeze(signer, args)
            if args.mac:
                h.candidates(signer)
            else:
                h.launch("A", signer)
        plan = out / "expected.json"
        plan.write_text(json.dumps(h.expected, indent=2) + "\n", encoding="utf-8")
        result = dict(task="RFPORT-03-PREP", inputs=h.inputs, planPin=digest(plan),
                      app=h.install.relative_to(out).as_posix(), frozen=h.frozen,
                      iosReference=h.ref_hash, macPublish=args.mac, deviceExecution="not_run",
                      interpreterExecution="not_run", distributionApproved=False, hostExecution="not_run")
        if not args.mac:
            h.launch("Trial")
            h.launch("A")
            h.inbox.rename(out / "Candidates")
            h.launch("B")
            h.launch("B")
            trace = h.state / "Documents/receipts.jsonl"
            rows = load_trace(trace)
            verify(h.expected, rows, "host")
            result.update(hostExecution="passed", receipts=len(rows), tracePin=digest(trace))
        for source, pin in h.inputs.items():
            require(digest(ROOT / source) == pin, f"source changed: {source}")
        (out / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        print(json.dumps({k: v for k, v in result.items() if k not in {"inputs", "frozen"}}))
        return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--ios-ref", type=Path, help="verified Microsoft.iOS.dll for extra compile-only check")
    parser.add_argument("--mac", action="store_true", help="publish an unsigned iOS probe on a controlled Mac")
    parser.add_argument("--runtime", help="installed .NET 11 iOS runtime version, required with --mac")
    parser.add_argument("--bundle-id", help="iOS application identifier for the authorized build")
    parser.add_argument("--offline-feed", type=Path, help="local NuGet package directory for iOS publishing")
    parser.add_argument("--wait-for-signature", action="store_true", help="pause for separate authorized signing")
    run(parser.parse_args())

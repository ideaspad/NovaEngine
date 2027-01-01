"""Windows x64 CPU-only signer round trip using a fresh, isolated counter fixture."""
from __future__ import annotations

import argparse
import base64
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(ROOT / "tests/play/flow/boot"), str(ROOT / "tools/cli/verify/round")]
from run import Probe, SDK
import update


def run(out, dotnet):
    probe = Probe(out, dotnet)
    probe.build("issuer", out / "signing/Issuer.csproj", out / "tool")
    probe.trust = probe.call("init", *probe.issuer, "init", "--key", probe.key)["trust"]
    probe.independent("pack")
    before = update.inventory(probe.app)
    manifest = update.parse((probe.app / "business/manifest.json").read_bytes())
    identity = dict(baselinePin=probe.base)
    trust_pin = update.sha(base64.b64decode(probe.trust))
    module = probe.business("Next", 2)
    work = out / "work"
    work.mkdir()
    compiler = update.application.Compiler(work, dotnet)
    args = argparse.Namespace(dotnet=dotnet, issuer=probe.issuer[1], signer=probe.key, app=probe.app,
                              version="Next", sdk_pin=SDK)
    candidate = update.issue(args, compiler, module, (identity, manifest, trust_pin, compiler.version))
    candidate.rename(out / "Next")
    probe.modules["Next"] = update.digest(module)
    probe.stage("Next")
    first = probe.launch("after-issue", "Next")
    second = probe.launch("cold-start", "Next")
    update.require(before == update.inventory(probe.app), "original install changed")
    return dict(ok=True, scope="counter-only", module=first["module"], revision=second["version"],
                logPin=update.digest(out / "calls.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    options = parser.parse_args()
    print(json.dumps(run(options.out.resolve(), options.dotnet.resolve())))

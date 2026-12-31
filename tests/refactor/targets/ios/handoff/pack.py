"""Export RFPORT-03 sources with a pinned Windows replay, without any installed binaries."""
import argparse
import hashlib
import io
import json
from pathlib import Path
import re
import stat
import sys
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[4]
if __package__:
    from .. import check_receipts, transfer
else:
    sys.path.insert(0, str(HERE.parent))
    import check_receipts
    import transfer

# Keep the allowlist independent of filenames supplied by the run. The Mac path
# without --ios-ref does not need HostCheck, but this ZIP must also run on Windows.
IOS = "tests/refactor/targets/ios"
SDK_INPUTS = (
    "tests/refactor/startup/run.py", f"{IOS}/run.py", f"{IOS}/check_receipts.py",
    *("probes/refactor/startup/" + file for file in (
        "Publisher/Publisher.csproj", "Publisher/Program.cs", "Binding/Binding.csproj", "Binding/IRule.cs",
        "Host/VerifiedPackage.cs", "Recovery/ActivationStore.cs", "Recovery/GameSession.cs")),
    *("probes/refactor/targets/ios/" + file for file in (
        "NovaIosUpdate.csproj", "Info.plist", "Program.cs", "UpdateSession.cs")),
    *("sdk/csharp/" + file for file in ("generate.py", "abi.json", "Nova.Game.cs", "Nova.Language.cs")),
)
SOURCES = SDK_INPUTS + (
    f"{IOS}/HostCheck.cs", f"{IOS}/HostCheck.csproj",
    *("probes/refactor/startup/" + file for file in (
        "Rule/Rule.csproj", "Rule/A.cs", "Rule/B.cs", "Eligibility/Eligibility.csproj", "Eligibility/Score.cs")),
)
INSTALLED = {"Host.dll", "Host.deps.json", "Host.runtimeconfig.json", "Binding.dll", "scores.json",
             "baseline/manifest.json", "baseline/manifest.sig", "baseline/Rule.dll"}
COMPANIONS = ("README.md", "TRANSFER.md", "transfer.py", "test_ios.py", "test_transfer.py")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def encoded(value):
    return (json.dumps(value, sort_keys=True, indent=2) + "\n").encode()


def read(root, name, pin=None):
    path = root / name
    if path.resolve() != path or not path.is_file():
        raise ValueError(f"missing or linked file {name}")
    return check_receipts.read(path, pin)


def check_install(root, frozen, plan):
    if root.resolve() != root or {p.relative_to(root).as_posix() for p in root.rglob("*") if p.is_file()} != INSTALLED:
        raise ValueError("the Windows host requires the complete installed file set")
    data = {name: read(root, name) for name in INSTALLED}
    observed = {name: sha(raw) for name, raw in data.items()}
    if not all(data.values()) or observed != frozen:
        raise ValueError("different frozen files")
    fields = {key: plan[key] for key in ("target", "runtime", "host", "binding", "content")}
    fields.update(format="nova-reward/1", app="reward", version="A", entry="Business.Reward",
                  requiredFields="points:int32", module=plan["modules"]["A"], eligibility="")
    if json.loads(data["baseline/manifest.json"], object_pairs_hook=check_receipts.unique) != fields:
        raise ValueError("different baseline manifest")
    identities = {"Host.dll": "host", "Binding.dll": "binding", "scores.json": "content",
                  "baseline/Rule.dll": "module"}
    if any(observed[name] != fields[key] for name, key in identities.items()):
        raise ValueError("different frozen host or baseline")
    # This checks file shape. Only the running host verifies the signature.
    signature = data["baseline/manifest.sig"]
    if len(signature) != 64 or not any(signature):
        raise ValueError("invalid signature fixture")


def collect(host, pin):
    result = json.loads(read(host, "result.json", pin), object_pairs_hook=check_receipts.unique)
    if (result["task"] != "RFPORT-03-PREP" or result["app"] != "install"
            or result["hostExecution"] != "passed" or result["macPublish"] is not False
            or result["deviceExecution"] != "not_run" or result["interpreterExecution"] != "not_run"
            or result["distributionApproved"] is not False or result["receipts"] != 14):
        raise ValueError("a completed Windows preparation recording is required")
    inputs = result["inputs"]
    if not isinstance(inputs, dict) or inputs.keys() != set(SOURCES):
        raise ValueError("unexpected set of build inputs")
    if not all(isinstance(d, str) and re.fullmatch("[a-f0-9]{64}", d)
               for d in (*inputs.values(), result["planPin"], result["tracePin"])):
        raise ValueError("invalid input or recording pin")
    files = {name: read(ROOT, name, inputs[name]) for name in SOURCES}
    for file in COMPANIONS:
        name = f"{IOS}/{file}"
        files[name] = read(ROOT, name)

    # Revalidate the host, candidate inventory and the actual 14 events. Only
    # the plan and the trace enter the source ZIP, never DLLs or signing inputs.
    plan_data = read(host, "expected.json", result["planPin"])
    plan = json.loads(plan_data, object_pairs_hook=check_receipts.unique)
    transfer.verify(host / "expected.json", result["planPin"], host / "Candidates", "host")
    # Probe.prepare_sdk derives its ID before staging desktop checks or either business rule.
    original = {name: inputs[name] for name in SDK_INPUTS}
    if sha(json.dumps(original, sort_keys=True).encode()) != plan["sdkBuildId"]:
        raise ValueError("SDK build ID does not match the staged inputs")
    check_install(host / "install", result["frozen"], plan)
    trace = read(host, "data/Documents/receipts.jsonl", result["tracePin"])
    rows = [json.loads(line, object_pairs_hook=check_receipts.unique) for line in trace.splitlines()]
    check_receipts.verify(plan, rows, "host")
    files["example/expected.json"] = plan_data
    files["example/receipts.jsonl"] = trace
    guide = (HERE / "Start.md.in").read_text(encoding="utf-8").rstrip("\n")
    files["Start.md"] = guide.replace("@RUNTIME@", plan["runtime"]).encode()
    check = (HERE / "Check.py.in").read_text(encoding="utf-8")
    files["Check.py"] = check.replace("@PLAN@", result["planPin"]).replace("@TRACE@", result["tracePin"]).encode()
    files["manifest.json"] = encoded(dict(task=result["task"], origin=pin,
                                          files={key: sha(data) for key, data in files.items()}))
    return files


def archive(files):
    output = io.BytesIO()
    with zipfile.ZipFile(output, "w") as bundle:
        for name, data in sorted(files.items()):
            item = zipfile.ZipInfo("NovaIosProbe/" + name, (2026, 12, 31, 0, 0, 0))
            item.create_system = 3
            item.external_attr = (stat.S_IFREG | 0o644) << 16
            bundle.writestr(item, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
    return output.getvalue()


def pack(host, pin, out):
    if not isinstance(pin, str) or not re.fullmatch("[a-f0-9]{64}", pin):
        raise ValueError("a lowercase SHA-256 of result.json is required")
    host, out = host.resolve(strict=True), out.resolve()
    if out.exists() or out.is_relative_to(ROOT) or out.is_relative_to(host):
        raise ValueError("use a new output outside the checkout and the source recording")
    files = collect(host, pin)
    data = archive(files)
    if archive(collect(host, pin)) != data:
        raise ValueError("the source or recording changed while packaging")
    result = dict(sha256=sha(data), bytes=len(data), files=len(files),
                  manifest=sha(files["manifest.json"]), repeated=True)
    out.mkdir(parents=True, exist_ok=False)
    with (out / "NovaIosProbe.zip").open("xb") as stream:
        stream.write(data)
    with (out / "summary.json").open("xb") as stream:
        stream.write(encoded(result))
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--host", type=Path, required=True, help="original Windows run directory")
    parser.add_argument("--pin", required=True, help="independently recorded SHA-256 of result.json")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        print(json.dumps(pack(args.host, args.pin, args.out), sort_keys=True))
    except (KeyError, IndexError, OSError, TypeError, ValueError) as error:
        parser.error(str(error))

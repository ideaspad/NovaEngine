"""Exercise the unmodified three-file SceneClient in an external project and working directory."""
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess

from probe import _command, _environment, LIBRARIES


TEMPLATE = Path(__file__).resolve().parents[4] / "sdk/packaging/authoring/SceneClient"
SOURCES = ("SceneClient.csproj", "ProjectScene.cs", "Program.cs")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def compare(data, expected, profile, key):
    require((data["profile"], data["key"], data["catalog"], data["revision"]) ==
            (profile, key, expected["catalog"], expected["revision"]), "SceneClient used a different snapshot")
    require(data["instance"] == data["generation"] == data["frame"] == 1 and data["seconds"] == .5,
            "expected one cold scene and one advance")
    expected_items = {(row["placement"], row["field"]): row for row in expected["items"]}
    actual_items = {("/".join(row["placement"]), row["field"]): row for row in data["items"]}
    require(len(actual_items) == len(data["items"]), "duplicate field output")
    for address, row in expected_items.items():
        actual = actual_items.pop(address)
        require(actual["placement"] == row["placement"].split("/") and actual["value"] == actual["resolved"]
                and actual["rootGuid"] == data["scene"], f"SceneClient field at {address}")
        for name in ("node", "component", "typeGuid", "value", "layer", "layers", "sourceName", "file",
                     "path", "dx", "rootGuid", "assetGuid"):
            require(actual[name] == row[name], f"SceneClient disagrees with the component at {address} {name}")
        if row["state"] is not None:
            state = actual_items.pop((address[0], "2"))
            require(state["value"] == state["resolved"] == row["state"] and
                    state["componentId"] == actual["componentId"] and state["objectId"] == actual["objectId"],
                    "SceneClient state came from a different instance")
    require(not actual_items, "unexpected fields in SceneClient output")


def check_client(dotnet, type_bin, profile, key, requests, views, out):
    dotnet = dotnet.resolve(strict=True)
    src = out / "创作 客户端"
    src.mkdir(parents=True)
    for name in SOURCES:
        shutil.copyfile(TEMPLATE / name, src / name)
    env = _environment(dotnet, out)
    app = out / "app"
    command = _command(out, [dotnet, "build", src / "SceneClient.csproj", "-c", "Release",
                              "-p:Profile=" + profile, "-p:TypeBin=" + str(type_bin), "--artifacts-path", out / "build",
                              "--output", app, "--disable-build-servers", "-p:UseSharedCompilation=false"])
    build = subprocess.run(command, cwd=out, env=env, capture_output=True, timeout=300)
    (out / "build.log").write_bytes(build.stdout + build.stderr)
    require(build.returncode == 0, f"SceneClient compilation failed, see {out}")
    results = {}

    def invoke(name, args, code=None, client=app):
        work = out / "checks" / name
        work.mkdir(parents=True)
        command = _command(work, [dotnet, client / "SceneClient.dll", *args])
        run = subprocess.run(command, cwd=work, env=env, capture_output=True, timeout=120)
        (work / "reply.json").write_bytes(run.stdout)
        (work / "stderr.log").write_bytes(run.stderr)
        data = json.loads(run.stdout.decode("utf-8"))
        require(run.returncode == (0 if code is None else 2) and data["ok"] == (code is None)
                and data.get("code") == code, f"unexpected SceneClient result {name}: {data}")
        results[name] = code or "ok"
        return data

    def arguments(request):
        if profile == "pack":
            return ["--key", key, "--delivery", request["pack"], "--pin", request["pin"],
                    "--build-id", request["buildId"]]
        return ["--key", key, "--project", request["project"]]

    for name, request in requests.items():
        if name == "invalid":
            invoke(name, arguments(request), "field_out_of_range")
        else:
            compare(invoke(name, arguments(request)), views[name], profile, key)
    initial = arguments(requests["initial"])
    wrong = "--project" if profile == "pack" else "--delivery"
    invoke("wrong-profile", ["--key", key, wrong, "bad"], "invalid_arguments")
    invoke("repeated-key", initial + ["--key", key], "invalid_arguments")
    invoke("missing-key", initial[2:], "invalid_arguments")
    invoke("unknown-key", ["--key", key.split(":")[0] + ":unknown", *initial[2:]], "missing_target")
    if profile == "pack":
        invoke("wrong-build", arguments(requests["initial"] | {"buildId": "a" * 64}), "factory_build_mismatch")
        invoke("wrong-pin", arguments(requests["initial"] | {"pin": "b" * 64}), "delivery_digest_mismatch")
    for name in LIBRARIES:
        candidate = out / "missing" / name
        shutil.copytree(app, candidate, ignore=shutil.ignore_patterns(name + ".dll"))
        code = "unavailable_assembly" if name == "Nova.Assets" else "missing_file"
        invoke("missing-" + name, initial, code, candidate)
    return dict(sources={name: sha256((src / name).read_bytes()).hexdigest() for name in SOURCES}, results=results)

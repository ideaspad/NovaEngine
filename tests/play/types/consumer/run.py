"""PLTYPE-02/03. Compare live source and source-free package reads, including real assembly mismatches."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
GENERATOR = ROOT / "tools/binding_generator"
sys.path[:0] = [str(HERE), str(GENERATOR), str(ROOT / "tools/asset_baker")]
from nova_baker.ref_delivery import build_delivery
from probe import LIBRARIES, Probe, build_probe
from scene_client import check_client
from type_catalog import Catalog


GAMES = {
    "starfall": dict(scene="hangar", prefab="ship", component="Thruster", field="speed",
                     guid="f211000000000001", root="c211000000000001", asset="c211000000000002",
                     initial=40, default=15, changed=84, override=120, alias="velocity"),
    "starport": dict(scene="port", prefab="launch", component="LaunchButton", field="width",
                     guid="f222000000000001", root="c222000000000001", asset="c222000000000002",
                     initial=378, default=378, changed=432, override=460, alias=None),
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def save(path, value):
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def verify(root, profile, pin):
    command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", GENERATOR / "project_types.py",
               "--verify", root, "--pin", pin]
    result = subprocess.run(command, capture_output=True, timeout=120)
    info = json.loads(result.stdout)
    require(result.returncode == 0 and info["ok"] and info["profile"] == profile, f"{root}: {info}")
    return info


def query(project, game, pin):
    """Query the tooling view independently of what the CLR reports."""
    spec = GAMES[game]
    catalog = Catalog.from_bytes((project / "types.json").read_bytes(), digest=pin, version=1)
    name, key = spec["component"], spec["field"]
    row = catalog.field(name, key, permission="read")
    require(catalog.describe(name)["guid"] == spec["guid"], "type GUID")
    require((row["stableId"], row["type"], row["finite"], row["defaultText"]) ==
            ("1", "float32", True, str(spec["default"])), "field declaration")
    require(set(row["permissions"]) == {"create", "prefab", "read", "update"}, "field permissions")
    require(catalog.validate_fields(name, {})["1"].runtime == spec["default"], "tool default")
    if spec["alias"]:
        require(catalog.field(name, spec["alias"], permission="update") == row, "tool alias")
    return row


def variant(project, target, spec, step):
    shutil.copytree(project, target)
    if step == "initial":
        return
    prefab = target / "Assets" / (spec["prefab"] + ".json")
    scene = target / "Assets" / (spec["scene"] + ".json")
    asset = json.loads(prefab.read_bytes())
    fields = asset["children"][0]["components"][0]["fields"]
    del fields[spec["field"]]
    if step != "default":
        key = spec["alias"] if step == "alias" else spec["field"]
        fields[key] = -1 if step == "invalid" else spec["changed"]
    save(prefab, asset)
    if step == "placement":
        root = json.loads(scene.read_bytes())
        root["children"][0]["overrides"] = [dict(placements=[], node="9", component="11",
                                                   field=spec["field"], value=spec["override"])]
        save(scene, root)


def package(source, work, factory, pin):
    receipt = build_delivery(source, work / "bundle", target="windows", build_id=digest(factory),
                             abi=1, types_sha256=pin)
    delivery = work / "isolated"
    shutil.copytree(work / "bundle/delivery", delivery)
    names = {p.name for p in delivery.iterdir()}
    require({"catalog.json", "startup.pack"} <= names <= {"catalog.json", "startup.pack", "onDemand.pack"},
            "unexpected source or extra file in isolated package")
    return dict(pack=str(delivery), pin=receipt["contentRevision"], buildId=receipt["buildId"])


def check_view(view, game, pin, step, *, packed):
    spec = GAMES[game]
    require(view["ok"] and view["active"] and view["catalog"] == pin, f"{step}: {view}")
    require(view["generation"] == view["instance"] > 0 and len(view["revision"]) == 64, "scene identity")
    items = view["items"]
    require([x["placement"] for x in items] == ["16", "17"], "placement order")
    require(len({x["objectId"] for x in items}) == 2, "shared object identity")
    comparisons = []
    for i, item in enumerate(items):
        field = spec["alias"] if step == "alias" else spec["field"]
        stack = [("default", spec["default"], None)]
        if step != "default":
            stack.append(("field", spec["initial"] if step == "initial" else spec["changed"], field))
        if step == "placement" and i == 0:
            stack.append(("placement", spec["override"], field))
        layer, value, name = stack[-1]
        actual = [(x["layer"], x["value"], x["sourceName"]) for x in item["layers"]]
        require(actual == stack, f"{step}: layers {actual} != {stack}")
        require((item["layer"], item["value"], item["sourceName"]) == stack[-1], "live field")
        require((item["rootGuid"], item["assetGuid"], item["typeGuid"], item["node"],
                 item["component"], item["field"]) ==
                (spec["root"], spec["asset"], spec["guid"], "9", "11", "1"), "binding identity")
        require(item["objectId"] > 0 and item["componentId"] > 0, "object or component missing")
        if layer == "default":
            require(item["file"] == "catalog:" + pin and item["path"].endswith("/1/defaultText"), "catalog source")
        else:
            guid, key = ("root", "scene") if layer == "placement" else ("asset", "prefab")
            file = "assets/" + spec[guid] + ".json" if packed else "Assets/" + spec[key] + ".json"
            path = "/children/0/" + ("overrides/0/value" if layer == "placement" else "components/0/fields/" + name)
            require(item["file"] == file and item["path"] == path, f"{step}: source pointer {item}")
        if game == "starfall":
            require(item["dx"] == value * .5 and item["state"] is None, "Thruster.Update did not run")
        else:
            require(item["state"] == (0, 2)[i] and item["dx"] == 0, "LaunchButton.State")
        comparisons.append(dict(placement=item["placement"], value=value, layer=layer, sourceName=name,
                                dx=item["dx"], state=item["state"]))
    return comparisons


def rejected(probe, request, code, previous, *, path=None):
    result = probe.request(request)
    require(result["ok"] is False and result["code"] == code, f"expected {code}: {result}")
    if path is not None:
        require(result["path"] == path, f"missing diagnostic pointer: {result}")
    if previous is None:
        require(result["active"] is False and result["generation"] == result["frame"] == 0
                and result["items"] == [], "bad candidate published on first open")
    else:
        for key in ("process", "world", "session", "frame", "generation", "instance", "revision",
                    "catalog", "active", "items"):
            require(result[key] == previous[key], f"{code} changed {key}")
        require(probe.request({"observe": True}) == previous, "previous scene lost after failure")
    return dict(code=code, file=result.get("file"), path=result.get("path"), message=result["message"])


def mismatch_tests(dotnet, app, request, opposite, other, other_request, out):
    """Only touch new copies. Keep the valid process alive throughout these failed cold starts."""
    reader_code = "incompatible_catalog" if "pack" in request else "catalog_digest_mismatch"
    tests = [("without-factory", ["Game.Factory"], None, "missing_assembly"),
             ("without-types", ["Game.Types"], None, "missing_assembly"),
             ("wrong-profile", ["Nova.Assets"], opposite, "reader_profile_mismatch"),
             ("adapter-profile", ["Nova.SceneAssets"], opposite, "adapter_profile_mismatch")]
    if other:
        tests += [("wrong-reader", ["Nova.Assets"], other, reader_code),
                  ("wrong-adapter", ["Nova.SceneAssets"], other, "adapter_digest_mismatch"),
                  ("wrong-types", ["Game.Types"], other, "invalid_catalog"),
                  ("wrong-factory", ["Game.Factory"], other, "factory_digest_mismatch"),
                  ("wrong-project", LIBRARIES, other, "host_digest_mismatch")]
    result = {}
    for case, names, source, expected in tests:
        work = out / case
        candidate = work / "app"
        replace = {name + ".dll" for name in names}
        shutil.copytree(app, candidate, ignore=shutil.ignore_patterns(*replace))
        if source:
            for name in replace:
                shutil.copyfile(source / "bin" / name, candidate / name)
        changed = {p.name for p in app.iterdir() if not (candidate / p.name).is_file()
                   or digest(p) != digest(candidate / p.name)}
        require(changed and changed <= replace, f"{case}: unexpected assembly delta {changed}")
        with Probe(dotnet, candidate / "Probe.dll", work / "session") as probe:
            test = other_request if case == "wrong-project" else request
            result[case] = rejected(probe, test, expected, None)
        result[case]["changed"] = sorted(changed)
    return result


def exercise(dotnet, game, profile, build, opposite, other, pin, out):
    spec = GAMES[game]
    packed = profile == "pack"
    dll = build_probe(dotnet, build / "bin", game, profile, out / "client")
    factory = build / "bin/Game.Factory.dll"
    stages = ["initial", "changed", "default", "placement"]
    if spec["alias"]:
        stages.append("alias")
    requests = {}
    for stage in stages + ([] if packed else ["invalid"]):
        snapshot = out / "sources" / stage
        variant(build / "project", snapshot, spec, stage)
        requests[stage] = (package(snapshot, out / "packages" / stage, factory, pin) if packed
                           else {"project": str(snapshot)})
    foreign = None
    if other:
        if packed:
            foreign = package(other / "project", out / "packages/foreign", other / "bin/Game.Factory.dll",
                              digest(other / "types.json"))
        else:
            foreign = {"project": str(other / "project")}
    if packed:
        # No source at the packaged inputs' original path before the first C# read.
        require((out / "sources").resolve() == out / "sources", "unexpected source path")
        (out / "sources").rename(out / "archived-inputs")
        require(not (out / "sources").exists(), "source still present")
    save(out / "requests.json", requests)
    results, errors, revisions, views = {}, {}, {}, {}
    with Probe(dotnet, dll, out / "session") as probe:
        previous = None
        for index, stage in enumerate(stages):
            current = probe.request(requests[stage])
            results[stage] = check_view(current, game, pin, stage, packed=packed)
            views[stage] = current
            revisions[stage] = current["revision"]
            require(current["frame"] == index + 1, "unexpected number of advances")
            if packed:
                require(current["revision"] == requests[stage]["pin"], "incorrect delivery revision")
            if previous:
                require(current["process"] == previous["process"] and current["world"] == previous["world"]
                        and current["generation"] > previous["generation"], "unexpected world or generation")
                require({x["objectId"] for x in current["items"]}.isdisjoint(x["objectId"] for x in previous["items"]),
                        "object identity reused after replacement")
            if stage == "changed":
                if packed:
                    errors["pin"] = rejected(probe, requests[stage] | {"pin": "1" * 64},
                                             "delivery_digest_mismatch", current)
                    errors["build"] = rejected(probe, requests[stage] | {"buildId": "1" * 64},
                                               "incompatible_catalog", current, path="/buildId")
                else:
                    errors["invalid"] = rejected(probe, requests["invalid"], "field_out_of_range", current,
                                                 path="/children/0/components/0/fields/" + spec["field"])
                if foreign:
                    errors["foreign"] = rejected(probe, foreign, "incompatible_catalog" if packed
                                                 else "catalog_digest_mismatch", current, path="/declarations/sha256")
            previous = current
        require(len(set(revisions.values())) == len(stages), "source changes lost")
        errors.update(mismatch_tests(dotnet, dll.parent, requests["initial"], opposite, other,
                                     foreign, out / "mismatches"))
        require(probe.request({"observe": True}) == previous, "last valid scene changed")
        restored = probe.request(requests["initial"])
        require(check_view(restored, game, pin, "initial", packed=packed) == results["initial"]
                and restored["revision"] == revisions["initial"]
                and restored["generation"] > previous["generation"], "lost ability to reload")
    with Probe(dotnet, dll, out / "restarted") as probe:
        reopened = probe.request(requests["initial"])
        require(check_view(reopened, game, pin, "initial", packed=packed) == results["initial"]
                and reopened["frame"] == 1, "could not reopen matching assemblies")
    cli = check_client(dotnet, build / "bin", profile, game + ":" + spec["scene"], requests, views,
                       out / "scene-client")
    return dict(values=results, rejections=errors, revisions=revisions, recovered=True, sceneClient=cli)


def run(args):
    builds = {key: path.resolve(strict=True) for key, path in vars(args).items()
              if key in ("preview", "pack", "other_preview", "other_pack") and path}
    out = args.out.resolve()
    require(not any(out.is_relative_to(p) for p in [ROOT, args.dotnet.resolve().parent, *builds.values()]),
            "choose a fresh output directory outside the repository, tools, and inputs")
    for key in ("other_preview", "other_pack"):
        require(key in builds or getattr(args, key + "_pin", None) is None, "pin supplied without " + key)
    pins = {key: getattr(args, key + "_pin", None) or digest(path / "build.json") for key, path in builds.items()}
    inputs = {key: verify(path, key.removeprefix("other_"), pins[key]) for key, path in builds.items()}
    game, pin = inputs["preview"]["namespace"], inputs["preview"]["digest"]
    require(game in GAMES and inputs["pack"]["namespace"] == game and inputs["pack"]["digest"] == pin,
            "preview and pack must be paired by project and digest")
    require(len({i["sdkPin"] for i in inputs.values()}) == 1, "expected one shared SDK")
    require(json.loads((builds["preview"] / "build.json").read_bytes())["project"] ==
            json.loads((builds["pack"] / "build.json").read_bytes())["project"], "project snapshots differ")
    for key, info in inputs.items():
        if key.startswith("other_"):
            require(info["namespace"] in GAMES and info["namespace"] != game and info["digest"] != pin,
                    "counterexample must use the other game")
    out.mkdir(parents=True)
    save(out / "inputs.json", inputs)
    row = query(builds["preview"] / "project", game, pin)
    result = dict(namespace=game, digest=pin, inputs=inputs, field=row)
    for profile, opposite in (("preview", "pack"), ("pack", "preview")):
        result[profile] = exercise(args.dotnet, game, profile, builds[profile], builds[opposite],
                                   builds.get("other_" + profile), pin, out / profile)
        save(out / (profile + ".json"), result[profile])
    require(result["preview"]["values"] == result["pack"]["values"], "preview and package diverged")
    for key, build in builds.items():
        require(verify(build, key.removeprefix("other_"), pins[key]) == inputs[key], "inputs changed")
    save(out / "report.json", dict(ok=True, **result))
    return dict(ok=True, namespace=game, digest=pin, steps=list(result["preview"]["values"]),
                rejections={p: len(result[p]["rejections"]) for p in ("preview", "pack")},
                sceneClient={p: len(result[p]["sceneClient"]["results"]) for p in ("preview", "pack")},
                crossGame=sorted(k for k in builds if k.startswith("other_")), report=str(out / "report.json"))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for option in ("dotnet", "out", "preview", "pack", "other-preview", "other-pack"):
        parser.add_argument("--" + option, type=Path, required=not option.startswith("other-"))
        if option not in ("dotnet", "out"):
            parser.add_argument("--" + option + "-pin", help="known SHA-256 of build.json")
    args = parser.parse_args()
    try:
        print(json.dumps(run(args), sort_keys=True))
        return 0
    except (OSError, ValueError, KeyError, TypeError, RuntimeError, subprocess.TimeoutExpired) as error:
        print(json.dumps(dict(ok=False, error=str(error), out=str(args.out))))
        return 2


if __name__ == "__main__":
    raise SystemExit(main())

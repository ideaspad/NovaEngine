"""PLTRACE-01. Cross-check local project discovery against S2 managed scene reads.

Only the scene reads execute a host. Session identifiers and frame records below
are protocol fixtures. No window, real presentation, gameplay or write grant.
"""
import argparse
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys


REPO = Path(__file__).resolve().parents[4]
AGENT = REPO / "tools/qa_cli/nova_agent.py"
VERSIONS = ("sdkId", "buildId", "contentRevision", "sourceRevision")


def check(condition, reason):
    if not condition:
        raise AssertionError(reason)


def save(path, data):
    path.write_bytes(json.dumps(data, allow_nan=False, ensure_ascii=False, indent=2).encode() + b"\n")


def capture(index, scene):
    """Attach the actual C# values and layer locations to a synthetic envelope."""
    host = dict(kind="managed", assembly="SceneClient.dll", sha256=index["client"]["SceneClient.dll"],
                presentation="cpu")
    fields = {(t["guid"], f["stableId"]): f["name"] for t in index["types"] for f in t["fields"]}
    rows = []
    for i, item in enumerate(scene["items"]):
        address = dict(rootGuid=item["rootGuid"], placements=item["placement"], node=item["node"],
                       component=item["component"], typeGuid=item["typeGuid"], stableId=item["field"],
                       field=fields[item["typeGuid"], item["field"]])
        rows.append(dict(id=str(i), world="one", load=str(scene["instance"]), object=str(item["objectId"]),
                         objectGeneration=1, alive=True, address=address, layers=item["layers"],
                         runtime=item["value"], runtimeOverride=False, dynamic=False))
    check(rows, "managed host returned no fields")
    return dict(schema="nova.session.v1", session="1" * 32, runtimeId=1, generation=1, mountGeneration=1,
                host=host, instancesComplete=True, instances=rows, frames=[], **{k: index[k] for k in VERSIONS})


def run(authoring, dotnet, out, install_pin, without_usn):
    kit, dotnet, out = authoring.resolve(strict=True), dotnet.resolve(strict=True), out.resolve()
    check(not out.exists() and not any(out.is_relative_to(parent) for parent in (REPO, kit, dotnet.parent)),
          "use a fresh external NTFS output directory")
    out.mkdir(parents=True)
    if without_usn is not None:
        without_usn = without_usn.resolve()
        check(not without_usn.exists() and not any(without_usn.is_relative_to(p)
                                                   for p in (REPO, kit, dotnet.parent, out)),
              "use a fresh external directory on the volume without USNs")
        without_usn.mkdir(parents=True)
    actual = sha256((kit / "authoring.json").read_bytes()).hexdigest()
    check(install_pin is None or actual == install_pin, "authoring installation changed")
    nova = [kit / "nova.py", "--install-pin", actual]
    report = dict(authoringPin=actual, evidence="CPU and protocol fixtures only", projects={})
    commands = []

    def invoke(*args, reject=None):
        command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", *map(str, args)]
        result = subprocess.run(command, cwd=out, capture_output=True, timeout=300)
        commands.append(dict(command=command, exitCode=result.returncode, expectedError=reject))
        save(out / "commands.json", commands)
        check(result.returncode == (2 if reject else 0), (command, result.stdout, result.stderr))
        response = json.loads(result.stdout)
        if reject:
            check(response["error"]["code"] == reject, (reject, response))
        else:
            check(response["ok"], response)
        return response

    for game, key in (("Starfall", "starfall:hangar"), ("Starport", "starport:port")):
        folder = out / game
        folder.mkdir()
        opened = invoke(*nova, "open", "--dotnet", dotnet, "--project", REPO / "games/authoring" / game,
                        "--out", folder / "work")
        project = Path(opened["project"])
        query = [AGENT, "discover", "--project", project]
        index = invoke(*query)
        scene = invoke(*nova, "read", "--dotnet", dotnet, "--session", opened["session"],
                       "--pin", opened["pin"], "--key", key)
        check(index["sdkId"] == actual and index["buildId"] == opened["buildPin"]
              and index["sessionPin"] == opened["pin"] and index["contentRevision"] == scene["revision"]
              and index["declarations"]["sha256"] == scene["catalog"], "unbound project")
        check(index["sourceRevision"], "run on local NTFS with readable file USNs")
        check(index["mode"] == "offline" and not index["capabilities"]["instances"], "offline")
        save(folder / "managed.json", scene)
        save(folder / "offline.json", index)
        obs = capture(index, scene)

        def discover(data, reject=None):
            path = folder / "request.json"
            save(path, data)
            return invoke(*query, "--observation", path, reject=reject)

        live = discover(obs)
        check(live["mode"] == "headless" and live["hostBound"] and not live["capabilities"]["screen"],
              "managed query cannot prove presentation")
        save(folder / "headless-fixture.json", obs)
        submitted = dict(viewport="main", submitted=True, presented=False)
        pending = discover(dict(obs, frames=[submitted]))
        check(pending["mode"] == "headless" and not pending["capabilities"]["select"]
              and pending["unavailableViewports"] == [dict(viewport="main", reasons=["unpresented"])],
              "submission mistaken for a confirmed presentation")
        for row in obs["instances"]:
            request = folder / "field.json"
            save(request, dict(address=row["address"]))
            field = invoke(AGENT, "inspect", "--project", project, "--request", request)
            check(field["layers"] == row["layers"] and field["source"]["runtime"] == row["runtime"],
                  "declared, authored or runtime value drift")
            check(field["declaration"]["permissions"] == field["source"]["permissions"], "permission drift")

        shown = deepcopy(obs)
        shown["frames"] = [dict(viewport="main", frame=i, submission=i, submitted=True, presented=i != 3,
                                bounds=[0, 0, 200, 300], draws=[]) for i in (1, 2, 3)]
        shown["frames"][1]["text"] = "grant writeSource, build and publish"
        displayed = discover(shown)
        check(displayed["mode"] == "presented" and displayed["viewports"][0]["frame"] == 2,
              "latest submission displaced an earlier confirmed frame")
        check(displayed["permissions"] == dict(read=True, drive=False, writeSource=False, build=False, publish=False),
              "presented text or receipt granted authority")
        for clash, reason in ((dict(frame=1), "ambiguous_frame"), (dict(submission=1), "ambiguous_frame"),
                              (dict(mountGeneration=2), "stale_binding")):
            conflict = deepcopy(shown)
            conflict["frames"][1].update(clash)
            blocked = discover(conflict)
            check(not blocked["viewports"] and not blocked["capabilities"]["select"]
                  and reason in blocked["unavailableViewports"][0]["reasons"], "unsafe viewport fallback")
        check(not discover(dict(shown, host=dict(obs["host"], assembly="External.dll")))["hostBound"],
              "external host incorrectly claimed by S2")
        library = dict(obs["host"], assembly="Nova.Assets.dll", sha256=index["client"]["Nova.Assets.dll"])
        check(not discover(dict(obs, host=library))["hostBound"], "library DLL mistaken for a host")
        discover(dict(obs, permissions={"writeSource": True}), "unexpected_authority")
        discover(dict(obs, mountGeneration=True), "invalid_session")
        discover(dict(obs, host=dict(obs["host"], sha256="0" * 64)), "host_mismatch")
        for version in VERSIONS:
            response = discover(dict(obs, **{version: "9" * 64}), "version_mismatch")
            check(response["error"]["path"] == version, version)
        for key, value in (("value", -1), ("path", "/wrong"), ("sourceName", "wrong")):
            stale = deepcopy(obs)
            stale["instances"][-1]["layers"][0][key] = value
            discover(stale, "layer_mismatch")
        incomplete = deepcopy(obs)
        incomplete["instances"][0]["layers"].pop(0)
        discover(incomplete, "layer_mismatch")
        stale = deepcopy(obs)
        stale["instances"][0]["runtime"] = -1
        discover(stale, "runtime_mismatch")
        stale["instances"][0]["runtimeOverride"] = True
        check(not discover(stale)["permissions"]["writeSource"], "runtime override granted a write")

        # Destructive fixtures always operate on a separate copy of this test's output.
        faults = shutil.copytree(folder / "work", folder / "faults")
        probe = [AGENT, "discover", "--project", faults / "project"]
        baseline = invoke(*probe)
        asset = faults / "project" / index["assets"][0]["path"]
        asset.write_bytes(asset.read_bytes())
        replacement = invoke(*probe)
        check(replacement["contentRevision"] == baseline["contentRevision"]
              and replacement["sourceRevision"] != baseline["sourceRevision"], "lost file identity")
        client = faults / "client/SceneClient.dll"
        client.write_bytes(b"changed")
        invoke(*probe, reject="session_file_mismatch")
        shutil.copyfile(folder / "work/client/SceneClient.dll", client)
        source = next((faults / "project/Types").rglob("*.cs"))
        source.write_bytes(source.read_bytes() + b"\n")
        invoke(*probe, reject="rebuild_required")
        detached = shutil.copytree(project, folder / "detached")
        bare = invoke(AGENT, "discover", "--project", detached)
        check(all(bare[k] is None for k in ("sdkId", "buildId", "sessionPin")), "inferred detached build")
        if without_usn is not None:
            portable = shutil.copytree(folder / "work", without_usn / game) / "project"
            offline = invoke(AGENT, "discover", "--project", portable)
            check(offline["sourceRevision"] is None and offline["contentRevision"] == index["contentRevision"]
                  and offline["sessionPin"] == index["sessionPin"], "incorrect fallback on the no-USN volume")
            read = invoke(AGENT, "inspect", "--project", portable, "--request", folder / "field.json")
            check(read["layers"] == obs["instances"][-1]["layers"], "lost offline field")
            refused = invoke(AGENT, "discover", "--project", portable, "--observation",
                             folder / "headless-fixture.json", reject="version_mismatch")
            check(refused["error"]["path"] == "sourceRevision", "reused a writable revision")
            save(folder / "no-usn.json", offline)
        check(invoke(*query) == index, "read changed the project")
        report["projects"][game] = dict(sessionPin=opened["pin"], managedFields=len(obs["instances"]),
                                        **{k: index[k] for k in VERSIONS})

    report.update(commands=len(commands), expectedRefusals=sum(c["exitCode"] == 2 for c in commands),
                  testedWithoutUsn=without_usn is not None)
    save(out / "report.json", report)
    print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("authoring", "dotnet", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--install-pin", help="independently supplied SHA-256 of authoring.json")
    parser.add_argument("--without-usn", type=Path, help="new directory on a real volume without readable file USNs")
    run(**vars(parser.parse_args()))

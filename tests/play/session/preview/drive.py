"""A fixed acceptance script shared by the CPU fixture and the window owner.

Use only disposable session copies. The grants and review approvals in this
script are controlled test inputs, never credentials for somebody's project.
"""
import base64
from functools import cache
from hashlib import sha256
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from types import SimpleNamespace

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
EDITOR = ROOT / "tools/asset_baker/nova_edit.py"
AGENT = ROOT / "tools/qa_cli/nova_agent.py"
GAMES = ("Starfall", "Starport")


def require(verified, detail):
    if not verified:
        raise RuntimeError(str(detail))


def save(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    raw = json.dumps(value, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode()
    with path.open("xb") as stream:
        stream.write(raw)
    return sha256(raw).hexdigest()


def _fall(game):
    require(game in GAMES, game)
    return game == "Starfall"


def pick_point(game, label, width, height):
    require(label in ("initial", "edited", "undone"), label)
    if _fall(game):
        require((width, height) == (960, 540), (width, height))
        return (360 if label == "edited" else 340), 126
    return round(.75 * width), round(.85 * height)


@cache
def textures(game):
    """Use the same straight RGBA8 PNG decoder as the engine's sprite builder."""
    sys.path.insert(0, str(EDITOR.parent))
    try:
        from nova_baker.atlas import texture
    finally:
        sys.path.pop(0)
    names = ({1: "ship", 2: "gem", 5: "spark", 6: "sky"} if _fall(game)
             else {i: f"{i:02}" for i in (1, 2, 3, 4, 5, 8, 10, 13)})
    result = {}
    for index, name in names.items():
        path = ROOT / "games" / game / "Assets/p" / (name + ".png")
        result[index] = texture(SimpleNamespace(name=path.name, deps=[], data=path.read_bytes()))
    return result


def masks(game):
    planes = {}
    for index, raw in textures(game).items():
        w, h = struct.unpack_from("<HH", raw, 4)
        alpha = raw[11::4]
        require(len(alpha) == w * h, index)
        if alpha.count(255) == len(alpha):
            w, h, alpha = 1, 1, b"\xff"
        planes[str(index)] = dict(width=w, height=h, alpha=base64.b64encode(alpha).decode("ascii"))
    return planes


def _files(project):
    return {path.relative_to(project).as_posix(): path.read_bytes()
            for path in project.rglob("*") if path.is_file()}


def _address(game):
    fall = _fall(game)
    scene = "c211000000000001" if fall else "c222000000000001"
    return dict(rootGuid=scene, placements=["18"], node="9", component="11",
                typeGuid="f" + scene[1:], stableId="1", field="speed" if fall else "width")


class Commands:
    def __init__(self, project, out, agent=None, agent_pin=None):
        self.project, self.out = project.resolve(strict=True), out.resolve()
        require(agent or not agent_pin, "an agent pin requires the installed launcher")
        self.agent = Path(agent).resolve(strict=True) if agent else AGENT
        self.agent_pin = agent_pin
        require(not self.out.is_relative_to(self.project.parent), self.out)
        self.out.mkdir(parents=True)

    def call(self, label, action, request=None, *, obs=None, grant=None,
             approved=None, error=None, refused=None, editor=None):
        tool, pin = editor or (self.agent, self.agent_pin)
        argv = [sys.executable, "-I", "-B", "-S", "-X", "utf8", tool]
        if pin:
            argv += ["--install-pin", pin]
        argv += [action, "--project", self.project]
        folder = self.out / label
        folder.mkdir()
        if request is not None:
            save(folder / "request.json", request)
            argv += ["--request", folder / "request.json"]
        if obs:
            argv += ["--observation", obs[0], "--observation-pin", obs[1]]
        if grant:
            argv += ["--grant", grant[0], "--grant-pin", grant[1]]
        if approved:
            argv += ["--approve", approved]
        result = subprocess.run(argv, cwd=folder, capture_output=True, timeout=60)
        (folder / "reply.json").write_bytes(result.stdout)
        save(folder / "execution.json", dict(argv=list(map(str, argv)), exit=result.returncode,
                                             stderr=result.stderr.decode("utf8", "replace")))
        reply = json.loads(result.stdout)
        detail = (folder, result.returncode, str(reply)[:1500])
        require(result.returncode == (2 if error else 3 if refused else 0), detail)
        require(reply.get("ok") == (not error and not refused), detail)
        if error:
            require(reply.get("error", {}).get("code") == error, detail)
        if refused:
            require(reply["status"] == "refused" and refused in reply["reasons"], detail)
        return reply


def prepare(game, source, target, out, *, agent=None, agent_pin=None):
    """Clone one complete installed preview session and prepare the two frozen starting scenes."""
    address = _address(game)
    source, target = source.resolve(strict=True), target.resolve()
    require(not target.is_relative_to(source) and not target.is_relative_to(ROOT), target)
    require(not out.resolve().is_relative_to(source), out)
    session = json.loads((source / "session.json").read_bytes())
    require((session["profile"], session["namespace"]) == ("preview", game.lower()), source)
    require({p.name for p in source.iterdir()} == {"session.json", "client", "project"}, source)
    authoring = source.parent / "RuntimeSDK/Authoring"
    if authoring.exists():
        raw = (authoring / "authoring.json").read_bytes()
        require(sha256(raw).hexdigest() == session["installPin"], "wrong authoring SDK")
        manifest = json.loads(raw)
        for name in ("EditSDK/nova_edit.py", "SceneClient/ProjectScene.cs"):
            require(sha256((authoring / name).read_bytes()).hexdigest() == manifest["files"][name], name)
        editor = authoring / "EditSDK/nova_edit.py", manifest["editPin"]
    else:
        require(not agent, "installed test requires RuntimeSDK/Authoring")
        editor = EDITOR, None
    shutil.copytree(source, target)
    project = target / "project"
    cli = Commands(project, out / "prepare", agent, agent_pin)
    cli.call("inspect-session", "discover")
    scene = address["rootGuid"]
    if _fall(game):
        steps = [dict(op="add", scene=scene, prefab="ship"),
                 dict(op="reorder", scene=scene, order=["18", "16", "17"])]
    else:
        binding = dict(scene=scene, prefab="launch", prefab_guid=scene[:-1] + "2", node="9",
                       component="11", type_guid=address["typeGuid"], selector="state",
                       selector_id="2", field="width", field_id="1")
        steps = [dict(op="split", state=1, binding=binding, expected=dict(effective=378, overrideExists=False))]
    for step in steps:
        proposal = cli.call(step["op"] + "-plan", "plan", step, editor=editor)
        cli.call(step["op"] + "-apply", "commit", step, approved=proposal["plan"]["digest"], editor=editor)
    cli.call("verify-target", "inspect", dict(address=address))
    return project


def _check_view(game, copies, expected, capture):
    """Independent oracle for these two source fixtures, including the hidden load."""
    fall, address = _fall(game), _address(game)
    obs, pick = capture["observation"], capture["selection"]
    view = capture["view"]
    require(obs["instancesComplete"] and obs["contentRevision"] == view["revision"], "incomplete capture")
    require(pick["address"] == address, pick)
    require([entry["placement"] for entry in view["items"]] == (["18", "16", "17"] if fall else ["18"]),
            "wrong active placement")
    target = view["items"][0]
    require((target["id"], target["value"], target["dx"]) ==
            (pick["instance"], expected, .5 * expected if fall else 0), target)
    if fall:
        require({item["placement"]: item["dx"] for item in view["items"]} ==
                {"16": 20, "17": 20, "18": .5 * expected}, view["items"])
    frame, = [f for f in obs["frames"] if f["presented"]]
    require(all(pick[k] == frame[k] for k in ("viewport", "frame", "submission")), pick)
    draw, = [d for d in frame["draws"] if d.get("instance") == pick["instance"]]
    require(draw["texture"] == (1 if fall else 13) and draw["objectId"] == 18, "wrong texture/placement")
    w, h = frame["bounds"][2:]
    a, b, c, d, tx, ty = draw["transform"]
    require(abs(tx + (a + c) / 2 - (320 + .5 * expected if fall else .75 * w)) < .001 and
            abs(ty + (b + d) / 2 - (126 if fall else .85 * h)) < .001, "wrong control center")
    if not fall:
        require(abs(a - expected * min(w / 1080, h / 1800)) < .001, "wrong button width")
    loads, rows = set(), set()
    for row in obs["instances"]:
        addr = row["address"]
        placement, = addr["placements"]
        ident = row["load"], placement, addr["stableId"]
        require(ident not in rows and row["alive"] and not row["runtimeOverride"] and not row["dynamic"], ident)
        if addr["stableId"] == "1":
            value = expected if placement == "18" else 40 if fall else 378
        else:
            require(not fall and addr["stableId"] == "2", ident)
            value = {"16": 0, "17": 2, "18": 1}[placement]
        require(row["runtime"] == value == row["layers"][-1]["value"], row)
        rows.add(ident)
        loads.add(row["load"])
    require(len(loads) == copies and rows == {(load, local, field) for load in loads
            for local in ("16", "17", "18") for field in (("1",) if fall else ("1", "2"))}, rows)


def _review(project, report, request, reviewed, before, after, copies, name):
    plan = report["plan"]
    require(not report["committed"] and plan["requireRecheck"] and plan["scope"] == "source", "unsafe review")
    require(plan["address"] == request["address"] and len(plan["frame"]["shared"]) == copies, "wrong scope")
    require(plan["before"]["effective"] == before and plan["after"]["effective"] == after and
            plan["after"]["overrideExists"] == (request["op"] == "set"), "wrong value or inheritance")
    require(plan["reload"]["automatic"] is False and plan["reload"]["mode"] == "explicit_reopen" and
            plan["reload"]["progressLoss"] == "unsaved_instance_state",
            "missing explicit reload")
    require(plan["readSet"]["files"][name]["sha256"] == sha256(reviewed[name]).hexdigest()
            and plan["references"]["placement"] == 1 and plan["dynamicUsers"] == "unknown" and
            plan["target"]["file"] == name and plan["target"]["placements"] == ["18"],
            "missing read set or wrong target")
    patch = plan["change"]
    raw = reviewed[name]
    start, end = patch["start"], patch["end"]
    require(patch["file"] == name and 0 <= start <= end <= len(raw), patch)
    candidate = raw[:start] + patch["replacement"].encode() + raw[end:]
    if request["op"] == "set":
        expected = json.loads(raw)
        item, = [entry for entry in expected["children"] if entry["localId"] == "18"]
        item.setdefault("overrides", []).append(dict(placements=[], node="9", component="11",
                                                    field=request["address"]["field"], value=after))
        require(start == end and json.loads(candidate) == expected, "proposal touches more than field 18")
    require(plan["writeSet"] == {name: sha256(candidate).hexdigest()} and _files(project) == reviewed,
            "review wrote the project or changed the write set")
    return reviewed | {name: candidate}


def exercise(game, project, out, render, copies=2, *, agent=None, agent_pin=None):
    """Run the fixed source approval, reselection and inverse in one live host.

    render(discovery, copies, label) must load the supplied revision, advance it
    by exactly half a second and return {observation, selection, view}. The
    caller controls actual input and receipts. This script only drives tools.
    """
    project = project.resolve(strict=True)
    cli = Commands(project, out / "exercise", agent, agent_pin)
    evidence = project.parent.with_name(project.parent.name + "-observations")
    evidence.mkdir()
    fall, address = _fall(game), _address(game)
    old, new = (40, 80) if fall else (378, 420)
    scene = "Assets/hangar.json" if fall else "Assets/port.json"
    original = _files(project)
    captures, approved = [], []
    undo = None
    expected_revision = None
    for label, value in (("initial", old), ("edited", new), ("undone", old)):
        def run(action, *args, tag="", **kw):
            return cli.call(label + "-" + action + tag, action, *args, **kw)

        discovery = run("discover")
        require(discovery["sdkId"] and discovery["buildId"] and not discovery["permissions"]["writeSource"]
                and discovery["mode"] == "offline" and not discovery["capabilities"]["select"],
                "expected installed preview with read-only discovery")
        if expected_revision:
            require(discovery["sourceRevision"] == expected_revision, "source changed after commit")
        inspected = run("inspect", dict(address=address))
        require(inspected["source"]["authored"] == value, "unexpected source")
        capture = render(dict(discovery, textureMasks=masks(game)), copies, label)
        _check_view(game, copies, value, capture)
        obs, selection = capture["observation"], capture["selection"]
        require(all(obs[k] == discovery[k] for k in ("sdkId", "buildId", "contentRevision", "sourceRevision")),
                "loaded a different project revision")
        path = evidence / (label + ".json")
        observed = path, save(path, obs)
        save(cli.out / (label + "-capture.json"), capture)
        selected = run("select", selection, obs=observed)
        require(selected["address"] == address and selected["selected"]["id"] == selection["instance"] and
                selected["layers"] == inspected["layers"] == selected["selected"]["layers"] and
                selected["selected"]["runtime"] == value and len(selected["shared"]) == copies and
                selected["mode"] == "presented" and selected["capabilities"]["select"] and
                not selected["permissions"]["writeSource"] and not selected["writesAuthorized"],
                "viewport and CLI disagree")
        if captures:
            previous = captures[-1]
            require(obs["session"] == previous["session"] and obs["runtimeId"] == previous["runtimeId"] and
                    obs["mountGeneration"] > previous["mountGeneration"] and
                    obs["generation"] > previous["generation"] and
                    selection["instance"] != previous["instance"], "reloaded instance was reused")
            run("select", dict(selection, instance=previous["instance"]), obs=observed,
                tag="-expired", refused="instance_mismatch")
        captures.append(dict(label=label, presentation=obs["host"]["presentation"],
                             contentRevision=obs["contentRevision"], sourceRevision=obs["sourceRevision"],
                             session=obs["session"], runtimeId=obs["runtimeId"], generation=obs["generation"],
                             mountGeneration=obs["mountGeneration"], frame=selection["frame"],
                             instance=selection["instance"], shared=len(selected["shared"]), value=value,
                             observation=str(path), sha256=observed[1]))
        if label == "undone":
            break

        def authorize(scope):
            grant = dict(schema="nova.agent.grant.v1", actor="isolated-preview-test", project=str(project),
                         address=address, scope=scope, observationPin=observed[1], permissions=["editSource"])
            file = evidence / (label + "-" + scope + "-grant.json")
            return file, save(file, grant)

        reviewed = _files(project)
        if label == "initial":
            request = dict(op="set", selection=selection, address=address, scope="source",
                           expected=dict(effective=old, overrideExists=False), value=new)
            if copies > 1:
                run("select", {k: v for k, v in selection.items() if k != "instance"}, obs=observed,
                    tag="-ambiguous", refused="shared_source")
                run("plan", dict(request, scope="instance"), obs=observed, grant=authorize("instance"),
                    tag="-instance", error="shared_instance")
            run("plan", request, obs=observed, tag="-no-grant", error="grant_required")
        else:
            request = dict(undo, selection=selection)
        permission = authorize("source")
        proposal = run("plan", request, obs=observed, grant=permission)
        candidate = _review(project, proposal, request, reviewed, value, new if label == "initial" else old,
                            copies, scene)
        if label == "edited":
            require(candidate == original, "inverse did not restore all original bytes")
            run("commit", request, obs=observed, grant=permission, approved=approved[-1],
                tag="-old-approval", error="already_submitted")
        else:
            run("commit", request, obs=observed, grant=permission, approved="0" * 64,
                tag="-wrong-approval", error="approval_required")
        require(_files(project) == reviewed, "refusal changed the project")
        operation = proposal["plan"]["digest"]
        committed = run("commit", request, obs=observed, grant=permission, approved=operation)
        require(committed["committed"] and committed["plan"]["digest"] == operation and
                _files(project) == candidate, "commit differs from review")
        receipt = run("status", dict(operation=operation))["receipt"]
        require(receipt["state"] == "committed" and receipt["after"] == committed["snapshot"], receipt)
        run("plan", request, obs=observed, grant=permission, tag="-expired", error="stale")
        undo = committed["undo"]
        expected_revision = committed["snapshot"]
        approved.append(operation)
    require(_files(project) == original, "round trip changed the source")
    require(captures[0]["contentRevision"] == captures[2]["contentRevision"] != captures[1]["contentRevision"]
            and len({capture["sourceRevision"] for capture in captures}) == 3, "incorrect source generations")
    report = dict(game=game, sdkId=discovery["sdkId"], buildId=discovery["buildId"],
                  sessionPin=discovery["sessionPin"], captures=captures, operations=approved, restored=True)
    save(cli.out / "summary.json", report)
    return report

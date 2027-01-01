"""Run only the published entry points. This file is copied out before it executes."""
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time


ROOT = Path(__file__).resolve().parent
KIT = ROOT / "统一 SDK"
RUNTIME = ROOT / "runtime" / "dotnet.exe"
LOG = ROOT / "evidence"
GAMES = ("Starfall", "Starport")
COMMANDS = []


def require(condition, message):
    if not condition:
        raise ValueError(message)


def save(path, payload):
    with path.open("x", encoding="utf8") as stream:
        json.dump(payload, stream, ensure_ascii=False, indent=2, allow_nan=False)
        stream.write("\n")


def files(folder):
    return {f.relative_to(folder).as_posix(): f.read_bytes() for f in folder.rglob("*") if f.is_file()}


def hashes(folder):
    return {name: sha256(raw).hexdigest() for name, raw in files(folder).items()}


def changed(pin):
    return ("1" if pin[0] != "1" else "0") + pin[1:]


def runtime_environment():
    env = dict(os.environ, DOTNET_ROOT=str(RUNTIME.parent), DOTNET_ROOT_X64=str(RUNTIME.parent))
    env["PATH"] = os.pathsep.join([str(RUNTIME.parent), *env["PATH"].split(os.pathsep)[1:]])
    return env


def prove_runtime():
    evidence = {}
    for option in ("--list-sdks", "--list-runtimes"):
        response = subprocess.run([RUNTIME, option], env=runtime_environment(), capture_output=True,
                                  check=True, timeout=30)
        evidence[option] = response.stdout.decode("utf8").splitlines()
    save(LOG / "runtime-only.json", evidence)
    require(not evidence["--list-sdks"], evidence)
    runtimes = evidence["--list-runtimes"]
    require(len(runtimes) == 1 and runtimes[0].startswith("Microsoft.NETCore.App 10.0.16 "), evidence)
    return evidence


def execute(label, command, *, error=None, cwd=ROOT):
    """Retain inputs and both streams even for an unexpected rejection."""
    command = list(map(str, command))
    path = LOG / f"{len(COMMANDS):03}-{label}.json"
    start = time.monotonic()
    env = os.environ if label in ("open", "export") else runtime_environment()
    proc = subprocess.Popen(command, cwd=cwd, env=env, stdin=subprocess.DEVNULL,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    stdout, stderr = proc.communicate()
    output = stdout.decode("utf8", "replace")
    details = dict(argv=command, cwd=str(cwd), pid=proc.pid, status=proc.returncode,
                   seconds=round(time.monotonic() - start, 3), expectedError=error,
                   stdout=output, stderr=stderr.decode("utf8", "replace"))
    save(path, details)
    try:
        data = json.loads(output)
    except ValueError as exc:
        raise ValueError(f"{path}: expected one JSON response") from exc
    code = data.get("code") or data.get("error", {}).get("code")
    if error is None:
        valid = proc.returncode == 0 and data.get("ok") is True
    else:
        valid = proc.returncode == 2 and data.get("ok") is False and code in error
    require(valid, f"{path}: status={proc.returncode}, expected={error}, actual={data}")
    COMMANDS.append(dict(record=path.name, pid=proc.pid, seconds=details["seconds"], rejected=code))
    print(path.stem, code or "OK", flush=True)
    return data


def nova(command, *args, error=None, pin=None):
    return execute(command, [sys.executable, "-I", "-B", "-S", "-X", "utf8", KIT / "nova.py",
                             "--install-pin", pin or INSTALL, command, *args], error=error)


def create(command, source, out):
    before = hashes(source)
    response = nova(command, "--project", source, "--out", out, "--dotnet", DOTNET)
    branch = "project" if command == "open" else "delivery"
    require(hashes(source) == before, f"{command} modified the source project")
    require(Path(response["session"]) == out and Path(response[branch]) == out / branch, response)
    raw = (out / "session.json").read_bytes()
    require(sha256(raw).hexdigest() == response["pin"] and response["installPin"] == INSTALL, response)
    require(set(p.name for p in out.iterdir()) == {"client", branch, "session.json"}, "unexpected session data")
    return response


def read(session, key, *, error=None, pin=None):
    return nova("read", "--session", session["session"], "--pin", pin or session["pin"],
                "--key", key, "--dotnet", RUNTIME, error=error)


class Author:
    def __init__(self, game):
        self.game = game
        self.home = ROOT / "work" / game
        self.fall = game == "Starfall"
        self.scene, self.prefab, self.field, self.kind, self.old, self.value = (
            ("hangar", "ship", "speed", "Thruster", 40, 80) if self.fall else
            ("port", "launch", "width", "LaunchButton", 378, 420))
        self.key = game.lower() + ":" + self.scene
        self.scene_file = "Assets/" + self.scene + ".json"
        self.template = "Assets/" + self.prefab + ".json"
        self.root = "c211000000000001" if self.fall else "c222000000000001"
        self.asset = self.root[:-1] + "2"
        self.type = "f" + self.root[1:]
        self.expected = dict(effective=self.old, overrideExists=False)
        if self.fall:
            self.target = dict(address=dict(rootGuid=self.root, placements=["18"], node="9", component="11",
                                            typeGuid=self.type, stableId="1", field=self.field))
        else:
            self.target = dict(state=1, binding=dict(scene=self.root, prefab=self.prefab, prefab_guid=self.asset,
                               node="9", component="11", type_guid=self.type, selector="state", selector_id="2",
                               field=self.field, field_id="1"))
        self.set = dict(op="set", **self.target, expected=self.expected, value=self.value)

    def check(self, data, *, third=False, edited=False, factor=0.5, profile="preview"):
        """Independent expectations for every placement and every actual component field."""
        require(data["key"] == self.key and data["profile"] == profile and data["seconds"] == 0.5, data)
        placements = ["16", "17", "18"] if third else ["16", "17"]
        expected = {(p, "1"): (self.value if edited and p == "18" else self.old) for p in placements}
        if not self.fall:
            expected.update({(p, "2"): {"16": 0, "17": 2, "18": 1}[p] for p in placements})
        seen, objects, result = set(), {}, []
        for item in data["items"]:
            chain = item["placement"]
            require(isinstance(chain, list) and len(chain) == 1, item)
            local, field = chain[0], item["field"]
            address = local, field
            require(address in expected and address not in seen, item)
            seen.add(address)
            require((item["rootGuid"], item["assetGuid"], item["typeGuid"], item["node"], item["component"])
                    == (self.root, self.asset, self.type, "9", "11"), item)
            require(objects.setdefault(local, item["objectId"]) == item["objectId"], item)
            actual = expected[address]
            require(item["value"] == item["resolved"] == actual, item)
            require(item["dx"] == (actual * factor if self.fall else 0), item)
            selector = field == "2"
            overridden = (local != "16" if selector else edited and local == "18")
            name = "state" if selector else self.field
            require(item["type"] == self.kind and item["member"] == name.capitalize(), item)
            catalog = "catalog:" + data["catalog"]
            default = 0 if selector else 15 if self.fall else 378
            # Packed paths use GUIDs. Verify the concrete source and delivery paths
            # independently before comparing the provenance of each layer by ID.
            owners = {"default": catalog, "field": self.asset, "placement": self.root}
            layers = [dict(layer="default", file=catalog, value=default, sourceName=None,
                           path=f"/types/{self.type}/fields/{field}/defaultText")]
            if not selector:
                template = self.template if profile == "preview" else f"assets/{self.asset}.json"
                layers.append(dict(layer="field", file=template, value=self.old, sourceName=name,
                                   path=f"/children/0/components/0/fields/{name}"))
            if overridden:
                scene = self.scene_file if profile == "preview" else f"assets/{self.root}.json"
                index = 0 if selector or self.fall else 1
                layers.append(dict(layer="placement", file=scene, value=actual, sourceName=name,
                                   path=f"/children/{placements.index(local)}/overrides/{index}/value"))
            require(item["layers"] == layers and all(item[k] == v for k, v in layers[-1].items()), item)
            # Instance handles are local to each launch. Retain all source positions and values.
            record = {k: v for k, v in item.items() if k not in ("objectId", "componentId", "file")}
            record["origin"] = owners[item["layer"]]
            record["layers"] = [dict({k: v for k, v in row.items() if k != "file"}, origin=owners[row["layer"]])
                                for row in item["layers"]]
            result.append(record)
        require(seen == set(expected) and len(set(objects.values())) == len(placements), data)
        return result

    def edit(self, command, request=None, *args, error=None):
        options = ["--project", self.project]
        if request is not None:
            path = LOG / f"{len(COMMANDS):03}-request.json"
            save(path, request)
            options.extend(["--request", path])
        before = hashes(self.project)
        reply = nova(command, *options, *args, error=error)
        if command != "commit" or error:
            require(hashes(self.project) == before, f"{command} mutated an unapproved project")
        return reply

    def review(self, candidate, *, edited):
        """Independently derive the allowed third placement and ledger from the original game."""
        scene = json.loads((self.home / "原稿" / self.scene_file).read_bytes())
        history = json.loads((self.home / "原稿/assets.ids.json").read_bytes())
        history["events"].append(dict(addLocal=self.root, localId="18"))
        node = dict(localId="18", prefab=dict(key=self.prefab))
        rows = [] if self.fall else [("state", 1)]
        if edited:
            rows.append((self.field, self.value))
        if rows:
            node["overrides"] = [dict(placements=[], node="9", component="11", field=name, value=value)
                                 for name, value in rows]
        scene["children"].append(node)
        require(json.loads(candidate[self.scene_file]) == scene, "refusing changes outside the approved placement")
        require(json.loads(candidate["assets.ids.json"]) == history, "unauthorized identity change")

    def apply(self, request, *, structural=False):
        """Review exact touched paths and reconstruct the candidate before granting approval."""
        before = files(self.project)
        revision = self.edit("inspect")["snapshot"]
        guard = "--if-snapshot", revision
        reviewed = self.edit("plan", request, *guard)
        plan = reviewed["plan"]
        names = {self.scene_file} | ({"assets.ids.json"} if structural else set())
        require(not reviewed["committed"] and set(plan["changes"]) == set(plan["writeSet"]) == names, reviewed)
        if structural:
            require(plan["identity"] == dict(addLocal=self.root, localId="18"), plan)
        candidate = before.copy()
        for name, patch in plan["changes"].items():
            raw = before[name]
            left, right = patch["start"], patch["end"]
            require(0 <= left <= right <= len(raw), patch)
            candidate[name] = raw[:left] + patch["replacement"].encode() + raw[right:]
            require(sha256(candidate[name]).hexdigest() == plan["writeSet"][name], patch)
        self.review(candidate, edited=request["op"] == "set")
        approved = plan["digest"]
        committed = self.edit("commit", request, *guard, "--approve", approved)
        require(committed["committed"] and committed["plan"] == plan and committed["undo"] == reviewed["undo"],
                committed)
        require(files(self.project) == candidate, "committed bytes differ from reviewed edit")
        return committed

    def open(self):
        self.dev = create("open", self.home / "原稿", self.home / "开发")
        self.project = Path(self.dev["project"])
        self.client = self.project.parent / "client"
        self.initial_client = hashes(self.client)
        index = self.edit("inspect")
        require(index["namespace"] == self.game.lower() and index["groups"]["startup"] == [self.key], index)
        require(index["declarations"]["sha256"] == self.dev["digest"], index)
        require({row["guid"] for row in index["types"]} == {self.type}, index)
        require(index["dynamicUsers"] == "unknown" and index["scope"] == "source", index)
        require(set(index["readSet"]) == {"nova.project.json", "assets.ids.json", "types.json",
                                         self.scene_file, self.template}, index)
        read(self.dev, self.key, pin=changed(self.dev["pin"]), error=("session_pin_mismatch",))
        self.check(read(self.dev, self.key))

    def cross_check(self, other):
        """Only damage fresh control copies, never either author's active directory."""
        read(self.dev, self.key, pin=other.dev["pin"], error=("session_pin_mismatch",))
        target = self.home / "错配"
        shutil.copytree(self.project.parent, target, copy_function=shutil.copyfile)
        control = self.dev | {"session": str(target)}
        self.check(read(control, self.key))
        binary = "Game.Types.dll"
        require(self.initial_client[binary] != other.initial_client[binary], "the games share project assembly bytes")
        shutil.copyfile(other.client / binary, target / "client" / binary)
        read(control, self.key, error=("session_file_mismatch",))
        shutil.copyfile(self.client / binary, target / "client" / binary)
        shutil.copyfile(other.project / "types.json", target / "project/types.json")
        read(control, self.key, error=("catalog_digest_mismatch",))

    def revoke_after_review(self, committed):
        """Source authorization must not outlive the C# declaration used for review."""
        change = dict(self.set, expected=dict(effective=self.value, overrideExists=True), value=self.old)
        pending = self.edit("plan", change)
        receipt = dict(op="status", operation=committed["plan"]["digest"])
        saved = self.edit("inspect", receipt)["receipt"]
        require(saved["state"] == "committed" and saved["after"] == committed["snapshot"], saved)
        path = self.project / "Types" / (self.kind + ".cs")
        original = path.read_bytes()
        revoked = original.replace(b', "update"', b"", 1)
        require(revoked != original, f"failed to revoke {self.kind} permission")
        try:
            path.write_bytes(revoked)
            error = ("rebuild_required",)
            read(self.dev, self.key, error=error)
            self.edit("inspect", error=error)
            self.edit("plan", change, error=error)
            self.edit("commit", change, "--approve", pending["plan"]["digest"],
                      "--if-snapshot", pending["snapshot"], error=error)
            require(self.edit("inspect", receipt)["receipt"] == saved, "historical receipt unavailable")
            refused = dict(op="status", operation=pending["plan"]["digest"])
            require(self.edit("inspect", refused)["receipt"]["state"] == "missing", "refused write was staged")
        finally:
            path.write_bytes(original)
        # Identical source bytes restored after the review are still a new file revision.
        self.edit("commit", change, "--approve", pending["plan"]["digest"],
                  "--if-snapshot", pending["snapshot"], error=("stale",))

    def edit_project(self):
        if self.fall:
            structural = dict(op="add", scene=self.root, prefab=self.prefab)
        else:
            initial = self.edit("inspect", dict(op="inspect", **self.target))
            require(initial["shared"] and initial["placement"] == "16", initial)
            self.edit("plan", self.set, error=("shared_state",))
            structural = dict(op="split", **self.target, expected=self.expected)
        self.apply(structural, structural=True)
        self.check(read(self.dev, self.key), third=True)
        view = self.edit("inspect", dict(op="inspect", **self.target))
        source = view["source"]
        require(source["override"]["placements"] == ["18"] and not source["override"]["supplied"], view)
        require(source["runtime"] == self.old and source["references"]["inRoot"] == 3, view)
        self.edit("plan", self.set | {"value": -1}, error=("field_out_of_range",))
        self.edit("plan", self.set | {"expected": dict(self.expected, effective=0)}, error=("value_mismatch",))
        unmodified = files(self.project)
        first = self.apply(self.set)
        after = self.check(read(self.dev, self.key), third=True, edited=True)
        self.edit("plan", first["undo"], "--if-snapshot", view["snapshot"], error=("stale",))
        self.apply(first["undo"])
        require(files(self.project) == unmodified, "undo did not restore the prior project exactly")
        self.check(read(self.dev, self.key), third=True)
        second = self.apply(self.set)
        require(first["plan"]["digest"] != second["plan"]["digest"], "reused authorization after undo")
        self.edit("plan", first["undo"], error=("stale",))
        self.revoke_after_review(second)

        # Bypass the editor once to exercise rejection in the actual C# reader.
        path = self.project / self.scene_file
        valid = path.read_bytes()
        scene = json.loads(valid)
        target = next(node for node in scene["children"] if node["localId"] == "18")
        row = next(item for item in target["overrides"] if item["field"] == self.field)
        row["value"] = -1
        try:
            path.write_bytes(json.dumps(scene, ensure_ascii=False).encode())
            bad = read(self.dev, self.key, error=("field_out_of_range",))
            where = bad.get("error", bad)
            require(where["file"] == self.scene_file and where["path"].endswith("/value"), where)
        finally:
            path.write_bytes(valid)
        repaired = read(self.dev, self.key)
        require(repaired["catalog"] == self.dev["digest"], "unexpected catalog after editing")
        self.preview = self.check(repaired, third=True, edited=True)
        require(after == self.preview, "repair or redo changed the projection")
        require(hashes(self.client) == self.initial_client, "read changed executable inputs")
        self.edited = hashes(self.project)

    def build(self):
        """Rebuild from the edited copy, including a code change invisible to the old catalog."""
        source = self.project / "Types" / (self.kind + ".cs")
        original = source.read_bytes()
        if self.fall:
            patch = original.replace(b"Speed * dt", b"Speed * dt * 0.5f")
        else:
            patch = original.replace(b"public const int Independent = 2;",
                                     b"public const int Independent = 2;\n    public const int Revision = 2;")
        require(patch != original, f"script control is inapplicable to {self.kind}")
        try:
            source.write_bytes(patch)
            read(self.dev, self.key, error=("rebuild_required",))
            rebuilt = create("open", self.project, self.home / "重建")
            require(rebuilt["digest"] == self.dev["digest"], "body-only code change altered the field catalog")
            compiled = hashes(Path(rebuilt["session"]) / "client")
            require(compiled["Game.Types.dll"] != self.initial_client["Game.Types.dll"], "stale game code")
            built = files(Path(rebuilt["project"]))
            for name, expected in self.edited.items():
                if name.startswith("Assets/") or name == "assets.ids.json":
                    require(sha256(built[name]).hexdigest() == expected, f"rebuild lost edit: {name}")
            self.check(read(rebuilt, self.key), third=True, edited=True, factor=0.25)
        finally:
            source.write_bytes(original)
        require(hashes(self.project) == self.edited, "code control changed author inputs")
        require(hashes(self.client) == self.initial_client, "rebuild overwrote the open client")
        self.ship = create("export", self.project, ROOT / "交付" / self.game)
        folder = Path(self.ship["session"])
        require(self.ship["digest"] == self.dev["digest"], "export changed the catalog")
        require(not any(f.suffix.lower() in {".cs", ".pdb", ".py", ".csproj"} or f.name.startswith(".nova-edit-")
                        for f in folder.rglob("*")), "source, debug data or journal in delivery")
        self.delivery = hashes(folder)
        require(self.delivery["delivery/catalog.json"] == self.ship["contentRevision"], "wrong content revision")
        require(self.delivery["client/Game.Factory.dll"] == self.ship["buildId"], "wrong factory")
        require(self.initial_client["Nova.Assets.dll"] != self.delivery["client/Nova.Assets.dll"],
                "export retained the preview reader")

    def verify_pack(self, other, *, standalone):
        folder = ROOT / "独立 启动" / self.game
        if standalone:
            def launch(content, build, error=None):
                return execute("runtime", [RUNTIME, "client/SceneClient.dll", "--key", self.key,
                               "--delivery", "delivery", "--pin", content, "--build-id", build],
                               cwd=folder, error=error)

            content, build = self.ship["contentRevision"], self.ship["buildId"]
            launch(other.ship["contentRevision"], build, ("delivery_digest_mismatch",))
            launch(content, other.ship["buildId"], ("factory_build_mismatch",))
            result = launch(content, build)
        else:
            shutil.copytree(self.ship["session"], folder, copy_function=shutil.copyfile)
            require(hashes(folder) == self.delivery, "relocated package changed")
            relocated = self.ship | {"session": str(folder)}
            result = read(relocated, self.key)
            read(relocated, self.key, pin=self.dev["pin"], error=("session_pin_mismatch",))
        require(result["catalog"] == self.ship["digest"] and result["revision"] == self.ship["contentRevision"],
                "reader did not report the approved delivery")
        require(self.check(result, third=True, edited=True, profile="pack") == self.preview,
                "delivery differs from the edited preview")
        require(hashes(folder) == self.delivery, "reader wrote into the delivery")


def move_aside(folder):
    """Move only a staged, known immediate child to a fresh sibling on the same volume."""
    target = ROOT / ("封存-" + folder.name)
    require(folder.resolve(strict=True).parent == ROOT and target.resolve().parent == ROOT and not target.exists(),
            f"unsafe staging path {folder}")
    folder.rename(target)
    require(not folder.exists(), f"original path still accessible {folder}")
    return target


def run():
    require(ROOT == Path.cwd().resolve() and (ROOT / "inputs.json").is_file(), "invoke run.py first")
    LOG.mkdir()
    runtime = prove_runtime()
    doctor = nova("doctor")
    require(doctor["installPin"] == INSTALL, doctor)
    nova("doctor", pin=changed(INSTALL), error=("invalid_input",))
    authors = [Author(game) for game in GAMES]
    for author in authors:
        author.open()
    for author, other in zip(authors, reversed(authors)):
        author.cross_check(other)
    for author in authors:
        author.edit_project()
        author.build()
    inputs = json.loads((ROOT / "inputs.json").read_bytes())
    for author in authors:
        require(hashes(author.home / "原稿") == inputs["games"][author.game], "source copy changed")
        require(hashes(author.project) == author.edited, "one game modified the other project")

    move_aside(ROOT / "work")
    move_aside(ROOT / "cache")
    for key in ("TEMP", "USERPROFILE", "APPDATA", "LOCALAPPDATA", "DOTNET_CLI_HOME",
                "NUGET_PACKAGES", "NUGET_HTTP_CACHE_PATH", "NUGET_SCRATCH"):
        Path(os.environ[key]).mkdir(parents=True)
    for author, other in zip(authors, reversed(authors)):
        author.verify_pack(other, standalone=False)
    hidden = move_aside(KIT)
    try:
        for author, other in zip(authors, reversed(authors)):
            author.verify_pack(other, standalone=True)
    finally:
        hidden.rename(KIT)
    rejected = sum(record["rejected"] is not None for record in COMMANDS)
    save(ROOT / "summary.json", dict(ok=True, doctor=doctor, commands=COMMANDS, runtime=runtime,
         counts=dict(total=len(COMMANDS), accepted=len(COMMANDS) - rejected, refused=rejected),
         games={author.game: dict(preview=author.dev["pin"], ship=author.ship, items=author.preview,
                                  project=author.edited, delivery=author.delivery) for author in authors},
         records=hashes(LOG), sourceAvailableAtOriginalPath=False, runtimeStartedWithoutKit=True))


if __name__ == "__main__":
    DOTNET, INSTALL = sys.argv[1:]
    run()

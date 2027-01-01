"""PLTYPE-02/03. Reject incomplete or mixed project builds, then rebuild and load both games."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
PROJECTS = ROOT / "games/authoring"
CONSUMER = HERE.parent.relative_to(ROOT) / "consumer"
GENERATOR = Path("tools/binding_generator/project_types.py")
GAMES = {
    "Starfall": ("Thruster", "f211000000000001", "Assets/ship.json", "c211000000000002"),
    "Starport": ("LaunchButton", "f222000000000001", "Assets/launch.json", "c222000000000002"),
}
READERS = ("Nova.Assets.dll", "Nova.SceneAssets.dll")
COMPONENTS = ("Game.Factory.dll", "Game.Types.dll")
PROFILES = ("preview", "pack")
SPEED = dict(rootGuid="c211000000000001", placements=["16"], node="9", component="11",
             typeGuid=GAMES["Starfall"][1], stableId="1", field="speed")


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def files(directory):
    return {p.relative_to(directory).as_posix(): p.read_bytes()
            for p in directory.rglob("*") if p.is_file()}


def inventory(directory):
    return {name: sha256(raw).hexdigest() for name, raw in files(directory).items()}


def freeze_consumer(target):
    """A receipt comparison must use the same probe sources for every consumer build."""
    sources = [CONSUMER / name for name in ("Probe.csproj", "Consumer.cs", "Program.cs", "probe.py")]
    sources.append(Path("sdk/packaging/authoring/SceneClient/ProjectScene.cs"))
    inputs = {name.as_posix(): digest(ROOT / name) for name in sources}
    for name in inputs:
        (target / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / name, target / name)
    require(inventory(target) == inputs, "consumer changed while copying")
    return inputs


def response(output, status, expected):
    value = json.loads(output)
    if expected is None:
        require(status == 0 and value.get("ok") is True, f"unexpected build failure: {value}")
        return value
    require(status == 2 and value.get("ok") is False and value["error"]["code"] == expected,
            f"expected exit 2 and {expected}, got {status} and {value}")
    return value["error"]


def verify_fault(error, category, game, project):
    typename, guid, asset, _ = GAMES[game]
    reason = error["reason"]
    if category == "conflict":
        require(all(token in reason for token in ("duplicate type GUID", guid, "Types/Other.cs",
                                                  f"Types/{typename}.cs")), reason)
    elif category == "factory":
        require("missing scene factory" in reason and f"{typename}[{guid}]" in reason, reason)
    elif category == "constructor":
        require(all(token in reason for token in ("CS0310", typename, "ProjectFactory.g.cs")), reason)
    else:
        token = f'"{typename}"'.encode()
        raw = (project / asset).read_bytes()
        require(error["file"] == asset and error["path"] == ["children", 0, "components", 0, "type"]
                and raw.count(token) == 1 and error["offset"] == raw.index(token), str(error))


def mutate(project, game, category):
    """Change a single copied declaration. Leave the authored scene and its prefab untouched."""
    typename, guid, _, _ = GAMES[game]
    source = project / "Types" / (typename + ".cs")
    raw = source.read_bytes()
    other = raw.replace(typename.encode(), b"Other")
    if category == "conflict":
        # A different C# class name isolates a duplicate declared GUID from a CS0101 error.
        with (source.parent / "Other.cs").open("xb") as stream:
            stream.write(other)
        return
    if category == "absent":
        # Keep a valid, nonempty catalog while removing the one type required by the prefab.
        changed = other.replace(guid.encode(), b"f999000000000001")
    elif category == "factory":
        # Value-type declarations are legal, but cannot be attached as a scene Component.
        changed = raw.replace(f"sealed class {typename} : Behaviour".encode(), f"struct {typename}".encode())
        if game == "Starfall":
            changed = changed[:changed.index(b"    protected override void Update")] + b"}\n"
    elif category == "constructor":
        start = f"class {typename} : Behaviour".encode()
        index = raw.index(b"{", raw.index(start)) + 1
        changed = raw[:index] + f"\n    public {typename}(int value) {{ }}".encode() + raw[index:]
    elif category == "restricted":
        require(raw.count(b', "update"') == 1, "expected one editable field")
        changed = raw.replace(b', "update"', b"")
    else:
        raise ValueError(category)
    require(changed != raw, f"failed to inject {category}")
    source.write_bytes(changed)


def permissions(normal, restricted):
    """Compare the same typed placement with and without the declaration's update right."""
    from nova_baker.asset_impact import analyze_source
    from nova_baker.placement_edit import restore_candidate
    from nova_baker.placement_patch import PatchError, plan_patch

    writable, readonly = files(normal), files(restricted)
    expected_catalog = json.loads(writable["types.json"])
    expected_catalog["types"][0]["fields"][0]["permissions"].remove("update")
    require(json.loads(readonly["types.json"]) == expected_catalog, "more than the update permission changed")
    original = analyze_source(writable, SPEED)
    actual = analyze_source(readonly, SPEED)
    for field in (original, actual):
        require(field["runtime"] == 40 and field["file"] == "Assets/ship.json"
                and field["path"] == "/children/0/components/0/fields/speed", str(field))
    require(original["permissions"] == ["create", "prefab", "read", "update"]
            and actual["permissions"] == original["permissions"][:-1], "wrong edit permissions")
    inherited = dict(effective=40, overrideExists=False)
    overridden = dict(effective=80, overrideExists=True)
    explicit, edit = plan_patch(writable, SPEED, expected=inherited, raw_value=b"80")
    restored, _ = restore_candidate(explicit, SPEED, expected=overridden)
    require(edit["after"]["runtime"] == 80 and restored == writable, "control patch/restore failed")

    # The same existing override remains readable. Exercise update and restore independently.
    scene = edit["file"]
    existing = readonly | {scene: explicit[scene]}
    require(analyze_source(existing, SPEED)["runtime"] == 80, "existing override is unreadable")
    failures = {}
    for stage, action, snapshot, expected, kwargs in (
        ("create", plan_patch, readonly, inherited, dict(raw_value=b"80")),
        ("change", plan_patch, existing, overridden, dict(raw_value=b"120")),
        ("restore", restore_candidate, existing, overridden, {}),
    ):
        before = snapshot.copy()
        try:
            action(snapshot, SPEED, expected=expected, **kwargs)
        except PatchError as exc:
            require((exc.code, exc.path) == ("read_only", "address.field"), str(exc))
            failures[stage] = dict(code=exc.code, path=exc.path)
        else:
            raise ValueError(f"read-only declaration allowed {stage}")
        require(snapshot == before, f"{stage} changed the input")
    return dict(address=SPEED, effective=actual["runtime"], permissions=actual["permissions"],
                allowed=edit, denied=failures)


def verify_scene(view, game, catalog, profile):
    require(view["ok"] is True and view["active"] is True and view["catalog"] == catalog, str(view))
    items = sorted(view["items"], key=lambda row: row["placement"])
    require([x["placement"] for x in items] == ["16", "17"], str(items))
    _, guid, asset, asset_guid = GAMES[game]
    file = asset if profile == "preview" else f"assets/{asset_guid}.json"
    for item in items:
        require((item["typeGuid"], item["field"], item["node"], item["component"], item["file"], item["assetGuid"])
                == (guid, "1", "9", "11", file, asset_guid), str(item))
        if game == "Starfall":
            require((item["value"], item["dx"], item["layers"][0]["value"]) == (40, 20, 15), str(item))
        else:
            require(item["value"] == 378 and item["state"] == {"16": 0, "17": 2}[item["placement"]], str(item))


def factory_id(result, app):
    """Use the same factory from the pinned pack receipt and the installed client."""
    build = Path(result["out"])
    raw = (build / "build.json").read_bytes()
    require(sha256(raw).hexdigest() == result["pin"], "build receipt changed")
    receipt = json.loads(raw)
    require(receipt["profile"] == result["profile"] == "pack", "expected pack profile")
    factory = receipt["files"]["bin/Game.Factory.dll"]
    require(digest(build / "bin/Game.Factory.dll") == factory == digest(app / "Game.Factory.dll"),
            "factory_build_mismatch")
    return factory


def install_scene(dotnet, result, out):
    from nova_baker.ref_delivery import build_delivery
    from probe import build_probe

    game, profile = result["namespace"], result["profile"]
    build = Path(result["out"])
    dll = build_probe(dotnet, build / "bin", game, profile, out / "consumer")
    request = dict(project=str(build / "project"))
    if profile == "pack":
        target = out / "bundle"
        factory = factory_id(result, dll.parent)
        receipt = build_delivery(build / "project", target, build_id=factory, abi=1,
                                 target="windows", types_sha256=result["digest"])
        require(receipt["buildId"] == factory, "wrong factory in delivery receipt")
        request = dict(pack=str(target / "delivery"), pin=receipt["contentRevision"], buildId=factory)
    return dll, request


def read_scene(dotnet, result, installation, out):
    from probe import Probe

    dll, request = installation
    with Probe(dotnet, dll, out) as session:
        if result["profile"] == "pack":
            require(request["buildId"] == factory_id(result, dll.parent), "wrong installed factory")
            # A build receipt identifies the complete build. It cannot substitute for the factory ID.
            failed = session.request(request | {"buildId": result["pin"]})
            require(failed["ok"] is False and failed["code"] == "incompatible_catalog"
                    and (failed["file"], failed["path"]) == ("catalog.json", "/buildId")
                    and failed["active"] is False and failed["items"] == [] and failed["instance"] is None
                    and failed["generation"] == failed["frame"] == 0, str(failed))
        view = session.request(request)
    verify_scene(view, result["namespace"].capitalize(), result["digest"], result["profile"])
    if result["profile"] == "pack":
        require(view["revision"] == request["pin"] and view["process"] == failed["process"]
                and view["generation"] == view["frame"] == 1, "wrong pack read after repair")
    return view


def switch_project(dotnet, installation, original, other, out):
    """Swap two projects differing only in update rights while the original scene stays live."""
    from probe import Probe

    dll, request = installation
    with Probe(dotnet, dll, out) as session:
        active = session.request(request)
        failed = session.request(dict(project=str(Path(other["out"]) / "project")))
        restored = session.request(request)
    for view in (active, restored):
        verify_scene(view, "Starfall", original["digest"], "preview")
    unchanged = ("process", "world", "generation", "instance", "frame", "active", "catalog", "revision", "items")
    require(failed["ok"] is False and failed["code"] == "catalog_digest_mismatch"
            and (failed["file"], failed["path"]) == ("nova.project.json", "/declarations/sha256")
            and all(failed[key] == active[key] for key in unchanged), str(failed))
    require(restored["generation"] == active["generation"] + 1 and restored["process"] == active["process"]
            and restored["revision"] == active["revision"], str(restored))
    return dict(before=active, rejected=failed, after=restored)


def verify_mixed_client(view, name):
    expected = {
        "Game.Types.dll": ("types_digest_mismatch", "Game.Types.dll", "/Catalog/Digest"),
        "Game.Factory.dll": ("factory_digest_mismatch", None, None),
        "Nova.Assets.dll": ("catalog_digest_mismatch", "nova.project.json", "/declarations/sha256"),
        "Nova.SceneAssets.dll": ("adapter_digest_mismatch", "Nova.SceneAssets.dll", "/Nova.Catalog"),
    }
    require(view["ok"] is False and (view["code"], view["file"], view["path"]) == expected[name]
            and view["active"] is False and view["instance"] is None and view["items"] == []
            and view["generation"] == view["frame"] == 0, str(view))


class Run:
    def __init__(self, out, tool, dotnet, sdk, pin):
        self.out, self.tool, self.dotnet, self.sdk, self.pin = out, tool, dotnet, sdk, pin

    def command(self, *args, expected=None):
        command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", str(self.tool), *map(str, args)]
        proc = subprocess.run(command, cwd=self.out, capture_output=True, encoding="utf-8", timeout=600)
        with (self.out / "commands.jsonl").open("a", encoding="utf-8") as stream:
            row = dict(args=command, expected=expected, status=proc.returncode, stdout=proc.stdout, stderr=proc.stderr)
            stream.write(json.dumps(row) + "\n")
        return response(proc.stdout, proc.returncode, expected)

    def build(self, project, target, profile, expected=None):
        before = inventory(project)
        result = self.command("--project", project, "--sdk", self.sdk, "--sdk-pin", self.pin,
                              "--dotnet", self.dotnet, "--profile", profile, "--out", target, expected=expected)
        require(inventory(project) == before, f"generator modified {project}")
        if expected:
            if expected != "output_exists":
                require(not os.path.lexists(target), f"rejected output published at {target}")
            return result
        manifest = json.loads((target / "build.json").read_bytes())
        require(result["out"] == str(target) and result["pin"] == digest(target / "build.json")
                and result["sdkPin"] == self.pin and result["profile"] == profile
                and result["digest"] == digest(target / "project/types.json")
                and manifest["project"] == before, f"wrong receipt for {target}")
        self.verify(result)
        return result

    def verify(self, original):
        result = self.command("--verify", original["out"], "--pin", original["pin"])
        require(result == original, f"verification differs for {original['out']}")

    def mixed_copy(self, original, donor, name, root):
        """Change exactly one DLL in a fresh copy, retaining the original build pin."""
        base = Path(original["out"])
        before = inventory(base)
        shutil.copytree(base, root)
        rel = "bin/" + name
        if donor:
            shutil.copyfile(Path(donor["out"]) / rel, root / rel)
        else:
            (root / rel).unlink()
        damaged = inventory(root)
        changed = {k for k in before.keys() | damaged.keys() if before.get(k) != damaged.get(k)}
        require(changed == {rel}, f"{root} changed {changed}")
        error = self.command("--verify", root, "--pin", original["pin"], expected="file_mismatch")
        require(error["reason"] == rel and inventory(root) == damaged, str(error))
        return error

    def permission_swap(self, original, donor, installation, out):
        """Also test actual CLR loading. A matching GUID and field ID do not establish equal permissions."""
        from probe import Probe

        swap = switch_project(self.dotnet, installation, original, donor, out / "switch")
        dll, request = installation
        libraries = {}
        for name in COMPONENTS + READERS:
            case = out / name.removesuffix(".dll")
            error = self.mixed_copy(original, donor, name, case / "mixed")
            app = case / "app"
            shutil.copytree(dll.parent, app)
            shutil.copyfile(case / "mixed/bin" / name, app / name)
            with Probe(self.dotnet, app / dll.name, case / "rejected") as session:
                view = session.request(request)
            verify_mixed_client(view, name)
            shutil.copyfile(dll.parent / name, app / name)
            require(inventory(app) == inventory(dll.parent), f"failed to repair {name}")
            repaired = read_scene(self.dotnet, original, (app / dll.name, request), case / "repaired")
            require(repaired["items"] == swap["before"]["items"], str(repaired))
            libraries[name] = dict(verification=error, rejected=view, restored=repaired)
        return dict(project=swap, libraries=libraries)

    def check_permissions(self, normal, restricted, normal_client):
        require(normal["digest"] != restricted["digest"], "unchanged restricted digest")
        root = self.out / "Starfall"
        access = permissions(Path(normal["out"]) / "project", Path(restricted["out"]) / "project")
        client = install_scene(self.dotnet, restricted, root / "restricted")
        observed = read_scene(self.dotnet, restricted, client, root / "restricted/probe")
        writable = self.permission_swap(normal, restricted, normal_client, root / "swap/writable")
        readonly = self.permission_swap(restricted, normal, client, root / "swap/readonly")
        self.verify(restricted)
        return dict(build=restricted, access=access, view=observed, writable=writable, readonly=readonly)

    def replay_permissions(self, previous):
        """Recompile only the consumers when testing a change to the scene client."""
        normal = previous["Starfall"]["preview"]["original"]
        restricted = previous["restricted"]["build"]
        for entry in (normal, restricted):
            require(entry["sdkPin"] == self.pin and entry["profile"] == "preview"
                    and entry["namespace"] == "starfall", "wrong SDK or project")
            self.verify(entry)
        client = install_scene(self.dotnet, normal, self.out / "Starfall/previous/preview")
        result = self.check_permissions(normal, restricted, client)
        self.verify(normal)
        return dict(restricted=result)

    def damage(self, original, peer, other, out):
        base = Path(original["out"])
        before = inventory(base)
        failures = {}
        for case, donor, libraries in (("missing", None, COMPONENTS),
                                       ("cross", peer, COMPONENTS + READERS),
                                       ("profile", other, READERS)):
            for name in libraries:
                tag = case + "-" + name.removesuffix(".dll")
                failures[tag] = self.mixed_copy(original, donor, name, out / tag)
        for tag, donor in (("wrong-game", peer), ("wrong-profile", other)):
            error = self.command("--verify", donor["out"], "--pin", original["pin"], expected="receipt_mismatch")
            require(Path(error["reason"]) == Path(donor["out"]) / "build.json", str(error))
            failures[tag] = error
        require(inventory(base) == before, f"original changed: {base}")
        self.verify(original)
        return failures

    def exercise(self):
        first, saved, clients = {}, {}, {}
        for game in GAMES:
            project = self.out / game / "source"
            shutil.copytree(PROJECTS / game, project)
            for profile in PROFILES:
                target = self.out / game / "original" / profile
                result = self.build(project, target, profile)
                require(result["namespace"] == game.lower(), str(result))
                first[game, profile] = result
                client = self.out / game / "previous" / profile
                clients[game, profile] = install_scene(self.dotnet, result, client)
            require(first[game, "preview"]["digest"] == first[game, "pack"]["digest"], "profile catalog drift")
            for folder in ("original", "previous"):
                saved[game, folder] = inventory(self.out / game / folder)

        records = {}
        for game in GAMES:
            other, = GAMES.keys() - {game}
            root = self.out / game
            project = root / "source"
            failed = {}
            for category, code in (("conflict", "catalog_failed"), ("absent", "unknown_type"),
                                   ("factory", "factory_failed"),
                                   ("constructor", "compilation_failed")):
                path = root / category / "source"
                shutil.copytree(project, path)
                mutate(path, game, category)
                error = self.build(path, path.parent / "rejected", "pack", code)
                verify_fault(error, category, game, path)
                failed[category] = error
            broken = root / "constructor/source"
            failed["occupied"] = self.build(broken, root / "original/pack", "pack", "output_exists")
            if game == "Starfall":
                source = root / "restricted/source"
                shutil.copytree(project, source)
                mutate(source, game, "restricted")
                restricted = self.build(source, root / "restricted/preview", "preview")
                records["restricted"] = self.check_permissions(
                    first[game, "preview"], restricted, clients[game, "preview"])

            record = records[game] = dict(buildFailures=failed)
            for profile in PROFILES:
                opposite, = set(PROFILES) - {profile}
                original = first[game, profile]
                damage = self.damage(original, first[other, profile], first[game, opposite], root / "mixed" / profile)
                # Exercise the already installed client before building a replacement.
                previous = read_scene(self.dotnet, original, clients[game, profile], root / "reopen" / profile)
                # Repair the failed input by restoring its declaration, then rebuild into a new directory.
                repaired = root / "repaired" / profile
                fixed = repaired / "source"
                shutil.copytree(broken, fixed)
                declaration = Path("Types") / (GAMES[game][0] + ".cs")
                shutil.copyfile(project / declaration, fixed / declaration)
                require(inventory(fixed) == inventory(project), "fixture not fully restored")
                rebuilt = self.build(fixed, repaired / "build", profile)
                require(rebuilt["pin"] == original["pin"], f"rebuild mismatch for {game}/{profile}")
                client = install_scene(self.dotnet, rebuilt, repaired)
                scene = read_scene(self.dotnet, rebuilt, client, repaired / "probe")
                require(previous["revision"] == scene["revision"] and previous["items"] == scene["items"],
                        f"repaired client differs from previous client: {game}/{profile}")
                self.verify(rebuilt)
                record[profile] = dict(original=original, failures=damage, previous=previous, rebuilt=rebuilt, view=scene)
                if profile == "pack":
                    record[profile]["buildId"] = client[1]["buildId"]

        for game in GAMES:
            for folder in ("original", "previous"):
                require(inventory(self.out / game / folder) == saved[game, folder], f"{game}/{folder} changed")
            for profile in PROFILES:
                self.verify(first[game, profile])
        return records


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for option in ("sdk", "dotnet", "out"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--sdk-pin", help="Expected project-sdk.json SHA-256")
    parser.add_argument("--permissions-only", type=Path, metavar="RESULT",
                        help="Replay just the two permission variants from a previous local result.json")
    args = parser.parse_args()
    sdk, dotnet = args.sdk.resolve(strict=True), args.dotnet.resolve(strict=True)
    out = args.out.resolve()
    require(not any(out.is_relative_to(p) for p in (ROOT, sdk, dotnet.parent)), "choose an external directory")
    sys.path[:0] = [str(ROOT / "tools/asset_baker"), str(ROOT / "tools/binding_generator")]
    from project_sdk import verify

    installation = verify(sdk, args.sdk_pin)
    tool = (sdk if installation["tools"] else ROOT) / GENERATOR
    pin = installation["installPin"]
    out.mkdir(parents=True)
    inputs = dict(system=platform.platform(), python=sys.version, sdk=str(sdk), sdkPin=pin,
                  tool=str(tool), generator=digest(tool), runner=digest(HERE / "run.py"),
                  consumer=freeze_consumer(out / "consumer"), projects={g: inventory(PROJECTS / g) for g in GAMES})
    sys.path.insert(0, str(out / "consumer" / CONSUMER))
    run = Run(out, tool, dotnet, sdk, pin)
    if args.permissions_only:
        receipt = args.permissions_only.resolve(strict=True)
        raw = receipt.read_bytes()
        previous = json.loads(raw)
        inputs["prior"] = dict(file=str(receipt), sha256=sha256(raw).hexdigest())
        require(previous["inputs"]["projects"]["Starfall"] == inputs["projects"]["Starfall"],
                "prior run used a different Starfall project")
        result = run.replay_permissions(previous["results"])
        label = "PLTYPE-02/03 permission replay"
    else:
        result = run.exercise()
        label = "PLTYPE-02/03"
    verify(sdk, pin)
    require(inputs["generator"] == digest(tool) and inputs["consumer"] == inventory(out / "consumer")
            and inputs["projects"] == {g: inventory(PROJECTS / g) for g in GAMES}, "inputs changed")
    (out / "result.json").write_text(json.dumps(dict(inputs=inputs, results=result), indent=2, sort_keys=True)
                                    + "\n", encoding="utf-8")
    print(f"{label} passed. See {out / 'result.json'}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError, RuntimeError, subprocess.SubprocessError) as error:
        sys.exit(f"PLTYPE-02/03 failed: {error}")

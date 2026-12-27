"""Verify an archived V07 update in its original game instance on Windows and Web."""

import argparse
from collections import Counter
from dataclasses import dataclass
import importlib.util
import json
from pathlib import Path
import sys
from types import SimpleNamespace


HERE = Path(__file__).resolve().parent
TRACE = HERE.parent
QA = TRACE.parents[2] / "tools/qa_cli"
TARGETS = ("windows", "web")


def module(path, name):
    """Load only the local helper, including under python -I and in one-process tests."""
    if name in sys.modules:
        loaded = sys.modules[name]
        if Path(loaded.__file__).resolve() != path:
            raise ImportError(f"unexpected module location for {name}")
        return loaded
    spec = importlib.util.spec_from_file_location(name, path)
    result = importlib.util.module_from_spec(spec)
    sys.modules[name] = result
    try:
        spec.loader.exec_module(result)
    except BaseException:
        del sys.modules[name]
        raise
    return result


base = module(TRACE / "verify.py", "nova_trace_verify_base")
fixtures = module(HERE / "fixtures.py", "nova_trace_update_fixtures")
catalogs = module(QA / "trace_catalog.py", "trace_catalog")
require, match, sha = base.require, base.match, base.sha
obj, checked, write = base.obj, base.checked, base.write
decimal, uint = base.decimal, base.uint


def exact(actual, expected, message):
    """Deep equality, keeping JSON booleans distinct from integers."""
    def canonical(value):
        return json.dumps(value, sort_keys=True, allow_nan=False, separators=(",", ":"))
    require(canonical(actual) == canonical(expected), message)


@dataclass(frozen=True)
class Package:
    expected: dict
    args: list
    catalog: dict | None


def validate_projects(data, inputs):
    require(set(inputs) == set("ABPQ"), "wrong fixture projects")
    for version, hashes in inputs.items():
        require(hashes == base.inventory(data / "projects" / version), f"{version}: changed project")
    for before, after, change in (("A", "B", fixtures.IMAGE), ("P", "Q", fixtures.PLACEMENT)):
        a, b = inputs[before], inputs[after]
        require(a.keys() == b.keys() and {k for k in a if a[k] != b[k]} == {change},
                f"{before} -> {after}: unexpected source change")
    require(inputs["B"][fixtures.IMAGE] == inputs["P"][fixtures.SECOND]
            and inputs["A"][fixtures.IMAGE] == inputs["P"][fixtures.IMAGE],
            "inconsistent red or green input")
    for version, ref in (("P", fixtures.RED_REF), ("Q", fixtures.GREEN_REF)):
        layout = obj((data / "projects" / version / fixtures.PLACEMENT).read_bytes())
        child = dict(guid=fixtures.PREVIEW)
        match(layout, type="Prefab", guid=fixtures.LAYOUT,
              nodes=[dict(localId="10", prefab=child), dict(localId="20", prefab=child, image=ref)])


def development(data, target, version, args, inputs):
    key = f"d/{target}/{version}"
    folder = data / "out" / key
    catalog = catalogs.load(folder, target=target)
    require(args == [key, target, "development", "1", catalog["compatibility"], catalog["delivery"]],
            f"{key}: wrong delivery arguments")
    fixtures.check_catalog(folder, version, catalog["catalog"])
    mapping = catalog["mapping"]
    for row in mapping["assets"].values():
        require(row["sha256"] == inputs[row["path"]] and row["declarationSha256"] == inputs[row["declaredAt"]],
                f"{key}: source or declaration digest")
    for row in mapping["historyFiles"]:
        require(row["sha256"] == inputs[row["path"]], f"{key}: history digest")
    expected = {k: catalog[k] for k in ("buildId", "contentRevision", "delivery", "sourceMap")}
    return Package(dict(expected, platform=target), args, catalog)


def deliveries(data):
    header = obj((data / "summary.json").read_bytes())
    match(header, script=sha((HERE / "fixtures.py").read_bytes()), receipts=base.inventory(data / "logs"),
          helpers={name: sha((TRACE.parent / name).read_bytes())
                   for name in ("trace/fixtures.py", "resources/make_inputs.py")})
    checked(data / "commands.json", header["commands"])
    retained = obj(checked(data / "retained.json", header["retained"]))
    table = obj(checked(data / "argv.json", header["argv"]))
    inputs = obj((data / "inputs.json").read_bytes())["hashes"]
    validate_projects(data, inputs)
    keys = {f"d/{t}/{k}" for t in TARGETS for k in "ABPQ"} | {f"s/{t}/A" for t in TARGETS}
    match(header, inputs=inputs, files=base.inventory(data / "out"), cases=len(keys))
    require(set(table) == set(header["byCase"]) == keys, "wrong delivery matrix")
    packages = {}
    for target in TARGETS:
        branch = {}
        for version in "ABPQ":
            key = f"d/{target}/{version}"
            package = development(data, target, version, table[key], inputs[version])
            branch[version] = package
            cat = package.catalog
            match(header["byCase"][key], buildId=cat["buildId"], revision=cat["contentRevision"],
                  delivery=cat["delivery"], sourceMap=cat["sourceMap"], compatibility=cat["compatibility"],
                  blocks={guid: block["sha256"] for guid, block in cat["catalog"]["assets"].items()})
        for field in ("buildId", "compatibility", "delivery", "sourceMap", "contentRevision"):
            n = len({p.catalog[field] for p in branch.values()})
            require(n == (1 if field in ("buildId", "compatibility") else 4), f"{target}: unexpected {field}")
        control = retained[f"d/{target}"]
        match(control, restored=branch["A"].expected["delivery"])
        unchanged = control["rejected"]
        require(unchanged["before"] and unchanged["before"] == unchanged["after"], "corrupt P recovery evidence")
        key = f"s/{target}/A"
        expected, _ = base.fixture(data, key, table[key], inputs["A"])
        match(header["byCase"][key], buildId=expected["buildId"], revision=expected["contentRevision"],
              delivery=expected["delivery"], sourceMap=None, compatibility=table[key][4])
        branch["ship"] = Package(expected, table[key], None)
        packages[target] = branch
    return packages


def build_profiles(root, target, ordinary):
    inputs = obj((root / "inputs.json").read_bytes())
    header = obj((root / "summary.json").read_bytes()) if target == "windows" else None
    shipping = obj(checked(root / "shipping.json", header["shipping"])) if header else inputs["shipping"]
    require(ordinary == shipping == base.inventory(root / "shipping"), "unexpected shipping sources")
    configured = set()
    for _, item in base.lines(root / "commands.jsonl"):
        args = item["argv"]
        if "-S" not in args or "-B" not in args or item["exit"] != 0:
            continue
        build = Path(args[args.index("-B") + 1])
        profile = build.name.removeprefix("build-")
        if profile not in base.PROFILES or build.name != "build-" + profile:
            continue
        active = profile != "ship"
        project = ("app" if target == "windows" else "project") if active else "shipping"
        require(profile not in configured and Path(args[args.index("-S") + 1])
                == build.parent / project / "tests/library/trace", f"{target}/{profile}: wrong input tree")
        for key in ("WORLD_UPDATES", "TRACE_UPDATES"):
            flag = f"-DNOVA_{key}="
            require([arg for arg in args if arg.startswith(flag)] == [flag + ("ON" if active else "OFF")],
                    f"{target}/{profile}: wrong {key} flag")
        configured.add(profile)
    require(configured == set(base.PROFILES), f"{target}: missing application builds")


def applications(windows, web):
    apps = {}
    common = []
    additions = {"tests/library/trace/updates/" + name
                 for name in ("game.hpp", "game.cpp", "placement.cpp", "sprite.cpp", "observations.cpp", "proof.cpp")}
    for root, target in zip((windows, web), TARGETS, strict=True):
        app = base.build(root, target)
        sdk = obj(checked(root / "sdk.json", app["sdk"]))
        components = {"trace", "updates", "world", "resources", "graphics", "runtime"}
        app["headers"] = {name: pin for name, pin in sdk.items()
                          if name.endswith(".hpp") and name.partition("/")[0] in components}
        for name in ("world/include/nova/world_update.hpp", "resources/include/nova/world_update_bridge.hpp"):
            require(name not in sdk and "updates/" + name in sdk, f"{target}: wrong optional SDK isolation")
        sources = app["source"]
        common.append({path: pin for path, pin in sources.items() if path not in additions})
        require(additions <= sources.keys(), f"{target}: missing update source files")
        build_profiles(root, target, common[-1])
        apps[target] = app
    base.compare_sources(*common)
    exact(apps["windows"]["headers"], apps["web"]["headers"], "different public application headers")
    for name in additions:
        require(apps["windows"]["source"][name] == apps["web"]["source"][name], f"source drift: {name}")
    return apps


def check_scripts(headers):
    base.same_scripts(headers["windows"]["scripts"], headers["web"]["scripts"])
    scripts = headers["windows"]["scripts"]
    locations = {path.name: path for path in (HERE / "session.py", HERE / "exercise.py", TRACE / "browser.py")}
    locations.update({name: QA / name for name in ("nova_trace.py", "trace_images.py", "trace_sources.py",
                                                 "trace_catalog.py", "trace_assignments.py", "trace_suggestions.py")})
    require(set(scripts) == set(locations), "incomplete or unexpected driver evidence")
    for name, path in locations.items():
        checked(path, scripts[name])
    return scripts


def launch_arguments(build, profile, packages, branch, run, read_only):
    binary = build / ("build-" + profile) / "nova_trace_app.exe"
    if profile == "ship":
        return [str(binary), "--play", *packages["ship"].args]
    return [str(binary), "--update-read" if read_only else "--update", run,
            *packages[branch[0]].args, *packages[branch[1]].args]


def web_transport(folder, info, build, data, profile, run, branch, read_only):
    deployment = module(HERE / "deployment.py", "nova_trace_update_deployment")
    checked(folder / "results.json", info["browser"])
    web, exchanges = deployment.verify(folder, build, data, profile, run, branch, read_only=read_only)
    rows = [] if profile == "ship" else [row for _, row in base.lines(folder / "events.jsonl")]
    for i, (event, raw) in enumerate(zip(rows, exchanges, strict=True), 1):
        match(raw, id=i, request=event["wire"])
        exact(raw["response"], event["reply"], f"browser reply {i} differs from events")
        exact(obj(raw["responseRaw"]), event["reply"], f"browser raw reply {i} differs from events")
    # The fault build rejects one upload with the original WebGL context intact.
    log = base.app_evidence(web["stdout"], "ship" if profile == "ship" else "dev", "web")
    require(len(log["late"]) == int(profile == "dev" and not read_only), "unexpected delayed work count")
    receipt = {k: web[k] for k in ("agent", "renderer", "chrome", "chromePath", "pid", "userDataDir",
                                    "run", "runner", "replies", "exchanges")}
    receipt["statistics"] = {k: log[k] for k in ("ticks", "games", "submitted", "presented")}
    receipt["browser"] = info["browser"]
    receipt["late"] = log["late"]
    return receipt, rows


CASES = {
    "devAB": ("dev", "AB"), "devPQ": ("dev", "PQ"),
    "faultAB": ("fault", "AB"), "faultPQ": ("fault", "PQ"),
    "readOnly": ("dev", "AB"), "ship": ("ship", "A"),
}
TRANSITIONS = ("A->B", "B->A", "P->Q")


def suggestions(root, header, data, target):
    helper = module(QA / "trace_suggestions.py", "trace_suggestions")
    proposals = obj(checked(root / "suggestions.json", header["suggestions"]))
    require(set(proposals) == set(TRANSITIONS), f"{target}: incomplete proposals")
    for transition in TRANSITIONS:
        inputs = []
        for letter in (transition[0], transition[-1]):
            inputs.extend((data / "projects" / letter, data / "out" / "d" / target / letter))
        helper.verify(proposals[transition], *inputs, target=target, transition=transition)
    return proposals


def transport(folder, info, app, build, data, target, case, packages):
    profile, branch = CASES[case]
    read_only = case == "readOnly"
    match(info, ok=True)
    run = info["run"]
    if case == "ship" and target == "windows":
        require(run == "", "unexpected Windows shipping identifier")
    else:
        require(type(run) is str and base.RUN.fullmatch(run) and int(run, 16), "invalid process run identifier")
    if target == "windows":
        evidence = module(HERE / "evidence.py", "nova_trace_update_evidence")
        args = launch_arguments(build, profile, packages, branch, run, read_only)
        pin = app["artifacts"][profile]["nova_trace_app.exe"]
        receipt, rows = evidence.windows_evidence(folder, info, argv=args, cwd=data / "out", executable=pin)
        require(not receipt["recovery"], "unexpected recovery")
    else:
        receipt, rows = web_transport(folder, info, build, data, profile, run, branch, read_only)
    if case == "ship":
        require(not rows and not (folder / "events.jsonl").exists() and not any(folder.glob("*.png")),
                "unexpected capture evidence in shipping application")
        require(not {"events", "published", "commands", "images", "exchangesNs"}.intersection(info),
                "shipping application reported development commands")
        match(receipt["statistics"], games=1, submitted=1, presented=1)
    else:
        checked(folder / "events.jsonl", info["events"])
        match(info, commands=len(rows))
        receipt.update(events=info["events"], commands=len(rows))
    return receipt, rows


def nanoseconds(value):
    require(type(value) is int and 0 <= value < 1 << 64, "invalid elapsed nanoseconds")
    return value


def check_schedule(subject, rows, info):
    """Run only the pinned scenario's request generator against the independently checked transcript."""
    driver = module(HERE / "exercise.py", "nova_trace_update_exercise")

    class Schedule(driver.Trial):
        def __init__(self):
            self.client = SimpleNamespace(run=subject.run)
            self.profile, self.branch = subject.profile, subject.branch
            self.controller, self.proposals = "c", subject.proposals
            self.events = self.published = 0
            self.last = None

        def call(self, op, expected="ok", *, reason=None, session=None, polling=False, **fields):
            request = dict(op=op, **fields)
            if op != "hello":
                request["session"] = session or self.controller
            self.events += 1
            where = f"{subject.folder}/events.jsonl:{self.events}"
            require(self.events <= len(rows), f"{where}: missing {op}")
            row = rows[self.events - 1]
            exact(row["request"], request, f"{where}: wrong trial action or precondition")
            reply = row["reply"]
            match(reply, result=expected)
            if reason is not None:
                match(reply, reason=reason)
            keys = {"request", "wire", "reply", "roundTripNs"}
            if polling:
                keys.add("polling")
                match(row, polling=True)
            if reply["current"] is not None:
                keys.add("live")
                self.last = reply
            if op == "region" and expected == "ok":
                keys.add("sources")
            if op == "image" and expected == "ok":
                keys.update(("sha256", "image", "metadata"))
                require(type(row["metadata"]) is dict, f"{where}: missing capture metadata")
            require(row.keys() == keys, f"{where}: wrong envelope fields")
            return reply

    trial = Schedule()
    trial.drive(subject.case)
    require(len(rows) == trial.events, "extra commands after the approved trial")
    exchanges = sum(nanoseconds(row["roundTripNs"]) for row in rows)
    match(info, commands=trial.events, published=trial.published, exchangesNs=exchanges)
    require(exchanges <= nanoseconds(info["durationNs"]), "exchanges exceed the recorded process duration")


# Preserve the live project state and the state sampled for each actual submission separately.
FIELD_KEYS = (
    "store world worldGen collection collectionGen entity entityGen type component componentGen "
    "revision localId field root asset node siteCount site lease guid slice variant"
).split()
STATE_KEYS = ("mainState", "previewState", "siblingState")
FROZEN_KEYS = (*FIELD_KEYS, "write", "layer", *STATE_KEYS)
TICKET_FIELDS = ("hFrame", "hSubmission", "hTarget", "hTargetGen", "hDevice", "hEpoch", "hValue")
USE_KEYS = ("firstTexture", "firstMain", "firstPreview")
MAIN_KEYS = ("mainWorld mainWorldGen mainEntity mainEntityGen mainComponent mainComponentGen "
             "mainCollection mainCollectionGen").split()
LIVE = {*FROZEN_KEYS, *MAIN_KEYS, "mainLease", "siblingLease", "nested", "visible", "device",
        "generation", "owner", "accepted", "prepared", "published", "failedStage", "failedGuid",
        "acceptedSession", "acceptedSeq", *(k + suffix for k in USE_KEYS for suffix in ("", "Submission", "Presented"))}
HISTORY = {"h" + key[0].upper() + key[1:]: key for key in FROZEN_KEYS}
STABLE = {*MAIN_KEYS, "store", "world", "worldGen", "collection", "collectionGen", "entity", "entityGen",
          "mainLease", "siblingLease", "device",
          "type", "component", "componentGen", "localId", "field", "root", "asset", "node", "siteCount", "site"}
SCENES = ("none", "main", "both")


def properties(reply, saved):
    fields = LIVE | HISTORY.keys() | set(TICKET_FIELDS) if saved else LIVE
    project = reply["project"]
    require(set(project) == fields, f"missing or extra project fields: {fields ^ project.keys()}")
    live = {k: decimal(project[k], positive=False) for k in LIVE}
    require(live["visible"] < len(SCENES), "unknown visible layers")
    if saved:
        for key, original in zip(TICKET_FIELDS, base.KEY[:7], strict=True):
            require(project[key] == saved.frame[original], f"{key}: wrong historical ticket")
        for key, original in HISTORY.items():
            require(project[key] == saved.step["project"][original], f"{key}: changed after submission")
    return live


def check_instance(live, version, initial):
    nested = version in ("P", "Q")
    changed = version == "Q"
    match(live, nested=int(nested), root=int(fixtures.LAYOUT if nested else fixtures.PREVIEW, 16),
          asset=int(fixtures.PREVIEW, 16), node=1, siteCount=int(nested), site=20 if nested else 0,
          type=0xb720000000000010, localId=11, field=1, variant=0,
          guid=int(fixtures.GREEN if changed else fixtures.BLADE, 16), slice=8 if changed else 7,
          mainState=0xa5010001, previewState=0xa5010002, siblingState=0xa5010003 if nested else 0)
    require(bool(live["siblingLease"]) == nested, "sibling lease")
    require(live["world"] != live["mainWorld"] and live["layer"] in (1, 2, 3), "wrong instance or layer")
    require(len({live["mainLease"], live["lease"], live["siblingLease"]}) == 3, "aliased live leases")
    for key in (*STABLE, "revision", "write", "generation", "lease"):
        if key.endswith("Gen") or key in ("device", "store", "revision", "write", "generation", "lease", "mainLease"):
            require(live[key] > 0, f"invalid {key}")
        if key in STABLE:
            require(initial.setdefault(key, live[key]) == live[key], f"{key} changed in the original instance")


@dataclass(frozen=True)
class Snapshot:
    step: dict
    version: str
    scene: str
    index: int

    @property
    def frame(self):
        return self.step["frames"][self.index]


def assignment(reply, package, record=None):
    resolver = module(QA / "trace_assignments.py", "trace_assignments")
    if record is None:
        result = resolver.resolve_live(reply["current"], reply["project"], package.catalog)
    else:
        result = resolver.resolve(reply["frames"][0], record, reply["project"], package.catalog)
    match(result, status="resolved", reason="ok")
    source = result["assignment"]
    template = source["template"]
    main = record is not None and record["index"] == 0
    match(template, source=fixtures.MAIN if main else fixtures.PREVIEW, nodeLocalId="1",
          target=fixtures.BLADE, localId="7", field="nodes[0].image")
    if source["layer"] == "runtime":
        require(not result["candidates"] and not main, "live override attributed to static author")
    else:
        author, = result["candidates"]
        if source["layer"] == "placement":
            match(source["include"], source=fixtures.LAYOUT, nodeLocalId="20", target=fixtures.PREVIEW)
            match(author, source=fixtures.LAYOUT, nodeLocalId="20", field="nodes[1].image",
                  target=result["texture"]["guid"], localId=result["texture"]["localId"])
        else:
            match(source, layer="template", include=None)
            exact(author, template, "wrong template author")
    return result


def overlay_left(version):
    # AB covers main. PQ covers the assigned preview without rebinding the batch.
    return 16 if version in ("P", "Q") else 0


def batch_source(record, index, saved, package, owners):
    # Reuse the original V07 layer checks in button-local coordinates. The batch
    # moves in view 1, whereas the HUD stays local to the moving clip in view 2.
    local = record
    left = overlay_left(saved.version)
    if left and index == 2:
        matrix = list(record["transform"])
        require(type(matrix[2]) in (int, float), "invalid batch translation")
        matrix[2] -= left
        local = dict(record, transform=matrix)
    elif left:
        match(record["clip"], x=left + 4)
        local = dict(record, clip=dict(record["clip"], x=4))
    base.validate_layer(base.Layout("overlay"), index, local, owners)
    resolver = module(QA / "trace_sources.py", "trace_sources")
    result = resolver.resolve(saved.frame, record, package.catalog)
    source = package.catalog["mapping"]["assets"][fixtures.BLADE]
    texture = dict(guid=fixtures.BLADE, localId="7", slice=source["slices"][0],
                   **{k: source[k] for k in ("key", "path", "declaredAt", "sha256", "declarationSha256")})
    exact(result, dict(status="resolved", reason="ok", owner=record, texture=texture, candidates=[]),
          "unverified batch texture or owner")
    return result


def region(row, package, saved):
    reply = row["reply"]
    x, y, width, height, start, limit = map(int, row["wire"].split(" ")[19:])
    count = saved.frame["records"]
    require(0 <= x and 0 <= y and 0 < width <= base.WIDTH - x and 0 < height <= base.HEIGHT - y
            and 0 <= start <= count and 0 < limit <= 16, "invalid region request")
    overlay = saved.scene == "overlay"
    layout = base.Layout("overlay" if overlay else "plain")
    hits = base.Layout("plain").hits((x, y, width, height))
    if overlay:
        local = (x - overlay_left(saved.version), y, width, height)
        hits.extend(name for name in layout.hits(local) if name in ("business", "hud"))
    layers = list(layout.layers())
    indices = []
    while start < count and len(indices) < limit:
        if layers[start][0] in hits:
            indices.append(start)
        start += 1
    match(reply, next=start, truncated=start < count, rgba=None)
    results, owners = [], {}
    for index, record in zip(indices, reply["records"], strict=True):
        if index >= 2:
            results.append(batch_source(record, index, saved, package, owners))
            continue
        match(record, index=index, span=index)
        if not index or saved.version in ("A", "B"):
            base.validate_layer(layout, index, record, owners)
        else:
            # The nested preview's owner and texture change independently of its screen position.
            match(record, viewport="1", order="2", rgba=0xffffffff, opacityField="0", batch=None,
                  tag="0", **{"pass": 0})
            match(record["clip"], x=0, y=0, width=64, height=32)
            match(record["group"], canvas="1", canvasCreation="1", canvasOrder=0, sortingLayer=0,
                  zIndex=0, groupOrder=0, mode="painter")
            values = [*record["transform"], record["opacity"], record["depth"]]
            require(all(type(v) in (int, float) for v in values)
                    and values == [16, 0, 16, 0, 16, 0, 1, 0], "wrong preview transform or opacity")
        results.append(assignment(reply, package, record))
    return results


def check_overlay(receipt):
    """Require scene, direct and UI overlap on this same submission before and after a swap."""
    center = overlay_left(receipt["version"]) + 8
    point = [center, 8, 1, 1]
    pages = receipt["regions"]
    images = receipt["images"]
    require(len({image["rgbaSha256"] for image in images}) == 1, "overlay readback changed")
    original = None
    for historical in (False, True):
        queries = [p for p in pages if p["historical"] == historical]
        captures = [p for p in images if p["historical"] == historical]
        if historical and not queries and not captures:
            return False
        require(len(captures) == 1 and len(queries) == 2, "incomplete overlay evidence")
        full, hit = queries
        match(full, area=[0, 0, 32, 16])
        match(hit, area=point)
        sources = full["sources"]
        require(len(sources) == 4, "missing submitted layer")
        exact(hit["sources"], [sources[i] for i in (center // 16, 2, 3)], "changed overlap candidates")
        if historical:
            exact(sources, original, "historical overlay sources changed")
        original = sources
    return True


def uses(target, observations, version, frame, submission, visible):
    """Derive first-use counters from actual draws in a single mount."""
    if visible:
        observations.setdefault("firstMain", (frame, submission))
        if visible == 2:
            observations.setdefault("firstPreview", (frame, submission))
        if visible == 2 or version != "Q":
            observations.setdefault("firstTexture", (frame, submission))
    expected = {}
    for key in USE_KEYS:
        first, serial = observations.get(key, (0, 0))
        expected[key] = first
        expected[key + "Submission"] = serial
        expected[key + "Presented"] = first if target == "windows" else 0
    return expected


NO_REPORT = dict(frame="0", entered=False, closed=False, submitted=False, firstError=0)
NO_CHANGE = dict(phase="none", serial="0", base="0", before="0", after="0", effective="0",
                 status=0, fault=0, payload="0", bindings=0, placeholders=0)


class Session:
    """Reconcile one process. All counters, historical tickets and permissions start empty."""

    def __init__(self, target, case, folder, packages, run, proposals):
        self.target, self.case, self.folder = target, case, folder
        self.profile, self.branch = CASES[case]
        self.packages, self.proposals, self.run = packages, proposals, run
        self.sequence = "ABA" if self.branch == "AB" else "PQ"
        self.mount = 1
        self.games = self.submitted = self.last_value = 0
        self.previous = self.last_live = None
        self.initial, self.first = {}, {}
        self.history, self.pictures = {}, []
        self.delayed, self.ready = [], set()
        self.receipts = {}
        self.counts, self.timeline = Counter(), []
        self.controller, self.sessions = None, {}
        self.pending = None
        self.candidates = []
        self.edit = self.arm_fault = False
        self.client = module(QA / "nova_trace.py", "nova_trace").Client(self.exchange, run=run, target=target)
        self.pixels = module(HERE / "pixels.py", "nova_trace_update_pixels")

    def exchange(self, command):
        match(self.row, wire=command)
        return self.row["reply"]

    def original(self, reply, op):
        if op not in ("image", "region") or not reply["frames"]:
            return None
        frame, = reply["frames"]
        saved = self.history.get(base.identity(frame))
        require(saved, "unknown or retired frame")
        ready = frame["submission"] in self.ready
        readback = "ready" if ready else saved.frame["readback"]
        exact(frame, dict(saved.frame, readback=readback), "changed query result or readback state")
        return saved

    def progress(self, request, reply, live, version, entry):
        games = decimal(reply["games"])
        match(reply, lastFrame=str(games), input=[], suspended=False, pressed="0", captured="0")
        visible = live["visible"]
        stepping = request["op"] == "step" and reply["result"] == "ok"
        if stepping:
            require(self.previous and self.previous["state"] == "paused" and games == self.games + 1,
                    "step did not advance exactly one frame")
            match(reply["report"], entered=True, closed=True, frame=str(games), firstError=0, submitted=bool(visible))
            require(request["mode"] in ("plain", "overlay"), "unexpected update mode")
            scene = SCENES[visible]
            if request["mode"] == "overlay":
                require(visible == 2 and request["capture"] == "pixels", "incomplete overlay capture")
                scene = "overlay"
                self.counts["overlay_steps"] += 1
            entry.update(scene=scene, capture=request["capture"])
            if not visible:
                self.pixels.check_hidden(reply, version=version, expected=self.packages[version].expected)
                self.counts["without_draw"] += 1
            else:
                self.submitted += 1
                self.observe(request, reply, version, live, scene)
        else:
            exact(reply["report"], NO_REPORT, "non-step frame report")
            match(reply, elapsedNs=None)
            if self.previous and self.previous["state"] == "paused":
                require(games == self.games, "paused game advanced")
            else:
                require(games >= self.games, "automatic frame counter regressed")
                if games > self.games:
                    require(visible == 2, "unexpected automatic display mode")
                    self.submitted += games - self.games
                    uses(self.target, self.first, version, self.games + 1, self.submitted - (games - self.games) + 1, 2)
        self.games = games
        expected = uses(self.target, self.first, version, games, self.submitted, visible if stepping else 0)
        match(live, **expected)
        if stepping:
            # A host timer can have two identical readings, in particular for hidden Web frames.
            elapsed = reply["elapsedNs"]
            entry.update(frame=games, submitted=self.submitted if visible else None, first=expected,
                         elapsedNs=None if elapsed is None else decimal(elapsed))

    def observe(self, request, reply, version, live, scene):
        frame, = reply["frames"]
        capture = request["capture"]
        require(capture in ("pixels", "delay", "records"), "uncaptured update step")
        base.ticket(frame)
        match(frame, **reply["current"], frame=reply["lastFrame"], submission=str(self.submitted),
              width=64, height=32, records=4 if scene == "overlay" else live["visible"],
              presented=True, device=str(live["device"]),
              readback={"pixels": "ready", "delay": "pending", "records": "not_requested"}[capture])
        for key in ("target", "targetGeneration", "device", "epoch"):
            require(frame[key] == self.initial.setdefault(key + "Id", frame[key]), "display or queue changed")
        value = decimal(frame["value"])
        require(value > self.last_value, "repeated completion token")
        self.last_value = value
        key = base.identity(frame)
        require(key not in self.history, "duplicate submission")
        if len(self.history) == 8:
            del self.history[next(iter(self.history))]
        self.history[key] = Snapshot(reply, version, scene, 0)
        self.receipts[frame["submission"]] = dict(version=version, scene=scene, frame=frame, images=[], regions=[])
        if capture == "delay":
            self.delayed.append(dict(submission=frame["submission"], status=0))
        self.counts["visible_steps"] += 1

    def query(self, saved, entry):
        row = self.row
        reply = row["reply"]
        op = row["request"]["op"]
        package = self.packages[saved.version]
        mark = saved.frame["submission"]
        record = self.receipts[mark]
        historical = saved.frame["mount"] != reply["current"]["mount"]
        entry.update(sourceVersion=saved.version, sourceMount=saved.frame["mount"], submission=mark,
                     historical=historical, readback=reply["frames"][0]["readback"])
        if op == "region":
            match(reply, result="ok")
            sources = region(row, package, saved)
            exact(row["sources"], sources, "wrong source or assignment for historical submission")
            entry["hits"] = [source["owner"]["index"] for source in sources]
            area = [row["request"][k] for k in ("x", "y", "width", "height")]
            record["regions"].append(dict(line=entry["line"], sources=sources, historical=historical, area=area))
            self.counts["historical_regions" if historical else "regions"] += 1
            return
        if entry["readback"] == "pending":
            match(reply, result="pending", reason="readback")
            self.counts["pending"] += 1
            return
        match(reply, result="ok")
        name = row["image"]
        match(row, image=f"image-{entry['line']:04d}.png")
        file = (self.folder / name).resolve(strict=True)
        require(file.parent == self.folder and file.name == name and file.suffix == ".png", "image location")
        metadata = dict(wire=row["wire"], expected=package.expected, png=row.get("metadata"))
        receipt = self.pixels.check_image(saved.step, reply, file, metadata, version=saved.version, scene=saved.scene)
        if "sha256" in row:
            match(row, sha256=receipt["pngSha256"])
        self.pictures.append(receipt)
        record["images"].append(dict(line=entry["line"], file=name, historical=historical,
                                     sha256=receipt["pngSha256"], rgbaSha256=receipt["rgbaSha256"]))
        entry["image"] = name
        self.counts["historical_images" if historical else "images"] += 1

    def authority(self, request, reply):
        op, session = request["op"], reply["session"]
        expected = "ok", "none"
        if request.get("run", self.run) != self.run:
            expected = "expired", "run"
        elif op == "hello":
            if request.get("protocol", 2) != 2:
                expected = "incompatible", "protocol"
            elif request["role"] == "control" and self.case == "readOnly":
                expected = "denied", "control_disabled"
            elif request["role"] == "control" and self.controller:
                expected = "conflict", "controller"
            else:
                require(session != "0" and session not in self.sessions, "reused session")
                self.sessions[session] = 0
                if request["role"] == "control":
                    self.controller = session
        elif session == "0":
            require(self.row["wire"].split(" ")[1] not in self.sessions, "live session rejected")
            expected = "expired", "session"
        else:
            require(session in self.sessions, "expired session used")
            seq = decimal(reply["seq"])
            if seq <= self.sessions[session]:
                expected = "expired", "sequence"
            else:
                self.sessions[session] = seq
                current = self.previous["current"]
                if any(request.get(k, reply[k]) != reply[k] for k in ("id", "generation")):
                    expected = "expired", "runtime"
                elif op in ("region", "image"):
                    return
                elif request.get("buildId", current["buildId"]) != current["buildId"]:
                    expected = "incompatible", "build"
                elif any(str(request.get(k, current[k])) != current[k] for k in ("contentRevision", "mount")):
                    expected = "expired", "catalog"
                elif op == "detach":
                    del self.sessions[session]
                    if self.controller == session:
                        self.controller = None
                        self.history.clear()
                elif op != "query" and self.controller != session:
                    expected = "denied", "read_only"
                elif op in ("step", "project") and self.previous["state"] != "paused":
                    expected = "conflict", "not_paused"
                elif (op == "move" or (op == "resume" and self.last_live["visible"] != 2)
                      or (op == "step" and self.last_live["visible"] != 2 and request["mode"] != "plain")
                      or (op == "step" and request["capture"] == "delay" and len(self.delayed) != len(self.ready))):
                    expected = "conflict", "execute"
                elif op == "project":
                    require(reply["reason"] in ("none", "project"), "unexpected project refusal")
                    return
        match(reply, result=expected[0], reason=expected[1])
        if op == "hello" and expected[0] != "ok":
            match(reply, session="0")

    def version(self, request, reply):
        current = reply["current"]
        mount = decimal(current["mount"])
        if mount != self.mount:
            require(mount == self.mount + 1 and request["op"] == "step" and reply["result"] == "ok",
                    "publication outside the next accepted frame")
            require(self.previous["change"]["phase"] == "ready", "published without complete preparation")
            self.mount = mount
            self.first.clear()
        version = self.sequence[mount - 1]
        exact(current, dict(self.packages[version].expected, mount=str(mount)), "wrong active delivery")
        return version

    def consume(self, line, row):
        self.row = row
        request, reply = row["request"], row["reply"]
        op = request["op"]
        # Reconstruct aliases, per-session sequence numbers and the exact line sent to the Host.
        self.client.command(request)
        self.authority(request, reply)
        ok = reply["result"] == "ok"
        entry = {k: reply[k] for k in ("result", "reason", "session", "seq", "role", "state", "games")}
        entry.update(line=line, op=op, alias=request.get("session") or request.get("as"),
                     roundTripNs=nanoseconds(row["roundTripNs"]))
        require(type(row.get("polling", False)) is bool, "invalid polling flag")
        if row.get("polling"):
            match(request, op="query", session="r")
            match(reply, role="read", result="ok", state="paused")
            require(self.pending, "unexpected polling outside resource preparation or settlement")
            entry["polling"] = True
        self.timeline.append(entry)
        self.counts[f"{op}:{reply['result']}:{reply['reason']}"] += 1
        if not (ok and op == "image"):
            require(row.get("image") is None and row.get("sha256") is None, "unexpected image")
        if not (ok and op == "region"):
            require(row.get("sources") is None, "unexpected sources")
        if reply["session"] == "0":
            require("project" not in reply, "unbound project properties")
            match(reply, games="0", lastFrame="0", pressed="0", captured="0",
                  elapsedNs=None, state="running", focus="1", focused=False, suspended=False)
            exact(reply["report"], NO_REPORT, "unbound frame report")
            exact(reply["change"], NO_CHANGE, "unbound change")
            return
        version = self.version(request, reply)
        state = self.previous["state"] if self.previous else "running"
        if ok and reply["role"] == "control":
            state = {"pause": "paused", "resume": "running", "detach": "running",
                     "stop": "stopping"}.get(op, state)
        stopping = state == "stopping"
        focus = decimal(self.previous["focus"]) if self.previous else decimal(reply["focus"])
        match(reply, state=state, focused=not stopping, focus=str(focus + int(stopping)))
        saved = self.original(reply, op)
        live = properties(reply, saved)
        check_instance(live, version, self.initial)
        entry.update(version=version, mount=self.mount, change=reply["change"], live=live)
        self.progress(request, reply, live, version, entry)
        self.transaction(request, reply, live, entry)
        if saved:
            self.query(saved, entry)
        elif op in ("image", "region"):
            require(not ok and reply["result"] != "pending", "missing submitted frame")
        if ok and op == "pump":
            require(len(self.delayed) == 1 and not self.ready, "pump without an outstanding delayed image")
            for ticket in self.delayed:
                record = self.receipts[ticket["submission"]]
                require(record["frame"]["mount"] != str(self.mount), "old readback released before publication")
                self.ready.add(ticket["submission"])
        self.previous, self.last_live = reply, live

    def accept(self, request, reply, live, entry):
        previous = self.previous
        prior = previous["project"]
        source = previous["current"]
        transition = self.sequence[self.mount - 1] + "->" + self.sequence[self.mount]
        proposal = self.proposals[transition]
        before, after = proposal["before"], proposal["after"]
        match(source, delivery=before["delivery"], sourceMap=before["sourceMap"])
        words = ["publish", after["delivery"], after["sourceMap"], before["delivery"], before["sourceMap"]]
        words.extend(prior[k] for k in ("device", "generation", "write", "layer"))
        if self.branch == "PQ":
            match(prior, layer="2", siteCount="1", site="20")
            words.extend(prior[k] for k in FIELD_KEYS)
        require(request["text"] == " ".join(words), "accepted proposal differs from prior live proof or target")
        serial = live["accepted"]
        require(not self.pending and serial > self.last_live["accepted"], "reused or concurrent update")
        match(reply, session=self.controller, role="control", state="paused")
        match(reply["change"], phase="directory")
        self.pending = dict(serial=serial, session=reply["session"], seq=reply["seq"],
                            accepted=entry["line"], transition=transition, proposal=proposal["digest"],
                            fault=self.arm_fault, before=self.mount, stages=[])
        self.arm_fault = False
        self.candidates.append(self.pending)

    def refusal(self, text):
        """Translate the rejected command into its specific failed precondition."""
        if text.split(" ")[0] != "publish":
            if text in ("edit", "discard", "override", "clear", "revoke"):
                return "conflict"
            if text == "fault" and self.profile == "fault":
                return "conflict"
            return "invalid"
        if self.pending or self.last_live["layer"] == 3:
            return "conflict"
        if self.branch == "PQ" and self.mount != 1:
            return "incompatible"
        after = self.packages[self.branch[self.mount % 2]].expected
        args = text.split(" ")[1:]
        if args[:2] != [after["delivery"], after["sourceMap"]]:
            return "incompatible"
        current = self.previous["current"]
        gates = self.previous["project"]
        expected = [current["delivery"], current["sourceMap"]]
        expected.extend(gates[k] for k in ("device", "generation", "write", "layer"))
        if self.branch == "PQ":
            expected.extend(gates[k] for k in FIELD_KEYS)
        if args[2:2 + len(expected)] != expected:
            return "expired"
        if len(args) != len(expected) + 2:
            return "invalid"
        require(self.edit, "unexpected refusal of valid proposal")
        return "conflict"

    def action(self, request, reply, live, entry):
        text = request["text"]
        action = text.partition(" ")[0]
        entry["action"] = text if action == "show" else action
        if reply["result"] != "ok":
            if reply["reason"] == "project":
                match(reply, result=self.refusal(text))
            return
        match(reply, session=self.controller, role="control", state="paused")
        if action == "publish":
            self.accept(request, reply, live, entry)
        elif action == "show":
            require(text in {"show " + mode for mode in SCENES}, "invalid visibility setting")
        elif text == "fault":
            require(self.profile == "fault" and not self.arm_fault, "unexpected injection")
            self.arm_fault = True
        elif text == "revoke":
            require(self.pending, "nothing to revoke")
            self.pending["revoked"] = entry["line"]
        elif text in ("edit", "discard"):
            require(self.branch == "PQ" and self.edit == (text == "discard"), "invalid pending edit")
            self.edit = not self.edit
        elif text in ("override", "clear"):
            require(entry["version"] == "P" and (text == "override" or self.last_live["layer"] == 3),
                    "invalid override operation")
            if self.pending:
                self.pending["superseded"] = entry["line"]
        else:
            raise ValueError(f"unknown accepted project operation {text}")

    def lifecycle(self, reply, live, entry):
        change = reply["change"]
        require(change.keys() == NO_CHANGE.keys(), "missing or unexpected change fields")
        phase = change["phase"]
        serial = decimal(change["serial"], positive=False)
        if not self.candidates:
            exact(change, NO_CHANGE, "unexpected resource candidate")
            match(live, accepted=0, prepared=0, published=0, failedStage=0, failedGuid=0,
                  acceptedSession=0, acceptedSeq=0)
            return
        ticket = self.candidates[-1]
        before = ticket["before"]
        require(serial == ticket["serial"], "candidate changed while unsettled")
        match(live, accepted=serial, acceptedSession=int(ticket["session"]), acceptedSeq=int(ticket["seq"]))
        match(change, base=str(before), before=str(before), placeholders=0)
        allocated = decimal(change["payload"], positive=False)
        if allocated:
            # The application also tracks one batch, independently of the two or three scenes.
            match(change, bindings=4 if self.branch == "PQ" else 3,
                  payload="264" if self.branch == "PQ" else "184")
        else:
            require(phase in ("directory", "cancelled", "rejected"), "missing candidate allocation")
            match(change, bindings=0)
        if not self.pending:
            exact(change, ticket["outcome"], "settled update receipt changed")
            match(live, **ticket["observation"])
            return
        if entry["line"] == ticket["accepted"]:
            match(change, phase="directory", bindings=0, payload="0")
        if "prepared" in ticket and phase in ("directory", "rejected"):
            # A final edit or authority check can defer rejection to the next maintenance tick.
            if "invalidated" not in ticket:
                require(self.edit or "revoked" in ticket or "superseded" in ticket,
                        "missing final publication conflict")
                match(entry, op="step", result="ok")
                ticket["invalidated"] = entry["line"]
            require(allocated, "prepared payload vanished before final conflict")
        if "invalidated" in ticket:
            require(phase in ("directory", "rejected"), "invalidated change became eligible again")
        elif phase in ("directory", "startup", "on_demand", "uploading", "ready"):
            order = ("directory", "startup", "on_demand", "uploading", "ready")
            if ticket["stages"]:
                require(order.index(ticket["stages"][-1]["phase"]) <= order.index(phase),
                        "resource preparation regressed")
        if not ticket["stages"] or ticket["stages"][-1]["phase"] != phase:
            ticket["stages"].append(dict(line=entry["line"], phase=phase, frame=self.games))
        if phase == "ready":
            ticket.setdefault("prepared", entry["line"])
        match(live, prepared=serial if "prepared" in ticket else 0)
        if phase != "published":
            match(change, after="0", effective="0")
            match(live, published=0)
            require(self.mount == before, "candidate changed the active catalog without publication")
        if phase != "rejected":
            match(live, failedStage=0, failedGuid=0)
        if phase in ("directory", "startup", "on_demand", "uploading"):
            match(change, status=1, fault=0)
            return
        if phase in ("ready", "published"):
            match(change, status=0, fault=0)
            if phase == "ready":
                return

            require(ticket.get("prepared", 0) and not self.edit and not ticket["fault"]
                    and "revoked" not in ticket and "superseded" not in ticket
                    and self.mount == before + 1 and entry["version"] == ticket["transition"][-1],
                    "ineligible or unprepared publication")
            match(change, after=str(self.mount), effective=reply["lastFrame"])
            match(live, published=self.games)
            ticket["published"] = entry["line"]
        elif phase == "cancelled":
            match(change, status=8, fault=27)
            match(entry, op="detach", role="control", result="ok")
            require("prepared" in ticket and allocated, "controller did not detach from a ready request")
        elif phase == "rejected":
            require(allocated, "rejection lost the original candidate payload")
            if ticket["fault"]:
                match(change, status=9, fault=12)
                image = fixtures.GREEN if self.branch == "PQ" else fixtures.BLADE
                match(live, failedStage=8, failedGuid=int(image, 16))
                require("prepared" not in ticket, "rejected upload reported ready")
            else:
                require("invalidated" in ticket, "unexplained update rejection")
                match(change, status=7, fault=2)
                match(live, failedStage=1, failedGuid=int(fixtures.BLADE, 16) if self.edit else 0)
                gate = "revoked" if "revoked" in ticket else "superseded"
                ticket["conflict"] = "pending_edit" if self.edit else gate
        else:
            raise ValueError(f"lost active change or unknown phase {phase}")
        ticket.update(settled=entry["line"], outcome=change,
                      observation={k: live[k] for k in ("prepared", "published", "failedStage", "failedGuid")})
        self.pending = None

    def transaction(self, request, reply, live, entry):
        op, ok = request["op"], reply["result"] == "ok"
        if op == "project":
            self.action(request, reply, live, entry)
        if self.previous:
            old = self.last_live
            changed = self.previous["current"]["mount"] != str(self.mount)
            visible, write, layer = old["visible"], old["write"], old["layer"]
            action = entry.get("action", "") if ok else ""
            if ok and op == "detach" and reply["role"] == "control":
                visible = 2
                self.edit = self.arm_fault = False
            elif action.startswith("show "):
                visible = SCENES.index(action.split(" ")[1])
            if action in ("override", "clear"):
                write += 1
                layer = 3 if action == "override" else 2
            if changed:
                write += int(self.branch == "PQ")
            match(live, visible=visible, write=write, layer=layer)
            if action == "revoke":
                match(live, generation=old["generation"] + 1)
            else:
                match(live, generation=old["generation"])
            if action in ("override", "clear"):
                require(live["lease"] != old["lease"], "runtime write did not refresh the binding")
                match(live, revision=old["revision"] + 1)
            else:
                match(live, lease=old["lease"], revision=old["revision"] + int(changed and self.branch == "PQ"))
        else:
            match(live, visible=2, write=1, layer=2 if self.branch == "PQ" else 1, generation=1)
        self.lifecycle(reply, live, entry)
        owner = self.last_live["owner"] if self.last_live else 0
        if ok and entry.get("action") == "publish":
            owner = int(reply["session"])
        if ok and op == "detach" and reply["role"] == "control":
            owner = 0
        match(live, owner=owner)
        if reply["current"] is not None:
            resolved = assignment(reply, self.packages[entry["version"]])
            if "live" in self.row:
                exact(self.row["live"], resolved, "changed live source assignment")

    def coverage(self):
        require(not self.pending and not self.arm_fault and not self.edit, "unsettled update, injection or edit")
        if self.case == "readOnly":
            require(not self.candidates and self.counts["hello:denied:control_disabled"]
                    and self.counts["project:denied:read_only"], "missing read-only denials")
            return
        match(self.timeline[-1], op="stop", result="ok", state="stopping")
        published = [item for item in self.candidates if "published" in item]
        require(published and published[0]["transition"] == self.branch[0] + "->" + self.branch[1],
                "missing publication")
        layers = [r for r in self.receipts.values() if r["scene"] == "overlay"]
        previous = {p["before"] for p in published}
        require({int(r["frame"]["mount"]) for r in layers} == previous | {self.mount},
                "missing overlay across publication")
        historical = [int(r["frame"]["mount"]) for r in layers if check_overlay(r)]
        require(set(historical) == previous, "missing historical overlay query")
        self.counts["historical_overlays"] = len(historical)
        for item in published:
            before, after = item["before"], item["before"] + 1
            for mount in (before, after):
                require(any(row["scene"] == "both" and int(row["frame"]["mount"]) == mount
                            for row in self.receipts.values()), f"no dual-world observation at mount {mount}")
        if self.profile == "fault":
            fault, = [c for c in self.candidates if c["fault"]]
            require(fault["outcome"]["phase"] == "rejected" and fault["settled"] < published[0]["accepted"],
                    "missing recovery from last-upload rejection")
            require(any(fault["settled"] <= event["line"] < published[0]["accepted"]
                        and event.get("scene") == "both" and event["version"] == self.branch[0]
                        for event in self.timeline), "no retained image after upload failure")
            require(any(fault["settled"] <= event["line"] < published[0]["accepted"]
                        and event.get("scene") == "overlay" and event["version"] == self.branch[0]
                        for event in self.timeline), "no retained overlay after upload failure")
            return
        require(self.counts["pending"] and self.counts["historical_regions"] and self.counts["historical_images"],
                "missing cross-mount proof")
        delayed, = self.delayed
        capture = self.receipts[delayed["submission"]]
        require(any(row["historical"] for row in capture["images"]), "missing delayed image after publication")

        if self.branch == "AB":
            require([item["transition"] for item in published] == ["A->B", "B->A"], "missing A restoration")
            require(any(row.get("mount") == 3 and row["reason"] == "catalog" for row in self.timeline),
                    "missing rejection of an old generation after rollback")
        else:
            require(any(row.get("live", {}).get("layer") == 3 for row in self.timeline)
                    and any(row.get("action") == "clear" and row["result"] == "ok" for row in self.timeline),
                    "missing assignment conflict and recovery")

    def reconcile(self, receipt, info):
        require(self.previous, "no bound application session")
        match(info, images=len(self.pictures))
        match(info, published=sum("published" in ticket for ticket in self.candidates))
        archived = {Path(row["path"]) for row in self.pictures}
        require(len(archived) == len(self.pictures) and archived == set(self.folder.glob("*.png")),
                "unreferenced or reused capture")
        stats = receipt["statistics"]
        match(stats, submitted=stats["presented"])
        require(stats["ticks"] >= len(self.timeline), "missing application ticks")
        if self.case == "readOnly":
            require(stats["games"] == stats["submitted"] >= self.games and not self.pictures,
                    "inconsistent read-only frame counts")
        else:
            match(stats, games=self.games, submitted=self.submitted)
        expected = int(self.case in ("devAB", "devPQ"))
        require(len(self.delayed) == len(self.ready) == self.counts["pump:ok:none"] == expected,
                "missing or extra delayed image completion")
        exact(receipt["late"], self.delayed, "delayed completion does not belong to the original submission")
        for number, value in self.receipts.items():
            require(value["images"] and value["regions"], f"missing picture or region for submission {number}")
            require(any(row["area"] == [0, 0, 32, 16] for row in value["regions"]),
                    f"missing combined viewport query {number}")
            observed = {source["owner"]["index"] for page in value["regions"] for source in page["sources"]}
            require(observed == set(range(value["frame"]["records"])), f"incomplete scene records {number}")
        self.coverage()

    def report(self):
        return dict(run=self.run, target=self.target, case=self.case, branch=self.branch, profile=self.profile,
                    id=self.previous["id"], generation=self.previous["generation"], handles=self.initial,
                    counts=self.counts, candidates=self.candidates, submissions=self.receipts,
                    images=self.pictures, events=self.timeline)

    def replay(self, rows, info, receipt):
        for i, row in enumerate(rows, 1):
            try:
                self.consume(i, row)
            except (ValueError, TypeError, KeyError, IndexError) as exc:
                raise ValueError(f"{self.folder}/events.jsonl:{i}: {exc}") from exc
        check_schedule(self, rows, info)
        self.reconcile(receipt, info)
        return self.report()


def run_target(root, build, data, target, app, header, packages, out):
    match(header, ok=True, target=target, build=app["manifest"], data=sha((data / "argv.json").read_bytes()),
          fixtures=sha((data / "summary.json").read_bytes()))
    require(header["profiles"].keys() == CASES.keys(), f"{target}: missing or unexpected session")
    elapsed = sum(nanoseconds(info["durationNs"]) for info in header["profiles"].values())
    require(elapsed + nanoseconds(header["proposalNs"]) <= nanoseconds(header["durationNs"]),
            f"{target}: recorded process durations exceed the run")
    proposals = suggestions(root, header, data, target)
    receipts, sessions = {}, {}
    for case in CASES:
        folder = (root / case).resolve(strict=True)
        require(folder == root / case, f"{target}/{case}: redirected session")
        info = header["profiles"][case]
        receipt, rows = transport(folder, info, app, build, data, target, case, packages)
        receipt["durationNs"] = info["durationNs"]
        receipts[case] = receipt
        if case == "ship":
            continue
        session = Session(target, case, folder, packages, info["run"], proposals)
        sessions[case] = session
        output = out / f"{target}-{case}.json"
        write(output, session.replay(rows, info, receipt))
        receipt.update(report=output.name, sha256=sha(output.read_bytes()), counts=session.counts,
                       pictures=len(session.pictures), submissions=len(session.receipts),
                       exchangesNs=info["exchangesNs"], published=info["published"],
                       polling=sum(bool(event.get("polling")) for event in session.timeline))
    if target == "web":
        for key in ("chromePath", "chrome", "renderer", "agent"):
            require(len({item[key] for item in receipts.values()}) == 1, f"browser changed {key}")
        require(len({Path(item["userDataDir"]) for item in receipts.values()}) == len(CASES),
                "browser profile reused between processes")
        for item in receipts.values():
            match(item, runner=header["scripts"]["browser.py"])
    else:
        require(all(item["adapter"] == receipts["devAB"]["adapter"] for item in receipts.values()),
                "Windows adapter changed")
        require(receipts["faultAB"]["diagnostics"][0]["renderer"] == receipts["faultPQ"]["diagnostics"][0]["renderer"],
                "different Windows validation devices")
    return receipts, sessions


def semantics(event):
    keys = ("op", "result", "reason", "state", "role", "version", "mount", "action", "scene", "capture",
            "historical", "sourceVersion", "sourceMount", "hits", "readback")
    return {k: event[k] for k in keys if k in event}


def compare(left, right):
    # Both sequences have been replayed, including every read-only readiness poll.
    def actions(session):
        return [semantics(event) for event in session.timeline if not event.get("polling")]
    exact(actions(left), actions(right), f"{left.case}: different operation results")
    pairs = []
    for a, b in zip(left.pictures, right.pictures, strict=True):
        left.pixels.align(a, b)
        pairs.append(dict(version=a["version"], scene=a["scene"], mount=a["frame"]["mount"],
                          windows=base.ticket(a["frame"]), web=base.ticket(b["frame"]), rgbaSha256=a["rgbaSha256"]))
    return dict(pairs=pairs, images=len(pairs), commands=[len(left.timeline), len(right.timeline)])


def verify(windows, windows_build, web, web_build, data, out):
    roots = {"windows": windows, "web": web}
    builds = {"windows": windows_build, "web": web_build}
    manifests = {t: (root / "results.json").read_bytes() for t, root in roots.items()}
    headers = {t: obj(raw) for t, raw in manifests.items()}
    scripts = check_scripts(headers)
    packages = deliveries(data)
    apps = applications(windows_build, web_build)
    reports, sessions = {}, {}
    for t in TARGETS:
        reports[t], sessions[t] = run_target(roots[t], builds[t], data, t, apps[t], headers[t], packages[t], out)
    runs = [report["run"] for target in reports.values() for report in target.values() if report["run"]]
    require(len(set(runs)) == len(runs) == 2 * len(CASES) - 1, "reused application run identifier")
    cross = {name: compare(left, sessions["web"][name]) for name, left in sessions["windows"].items()}
    files = (Path(__file__), HERE / "deployment.py", HERE / "evidence.py", HERE / "pixels.py", HERE / "fixtures.py",
             TRACE / "verify.py", TRACE / "fixtures.py", TRACE.parent / "resources/make_inputs.py")
    tools = {p.resolve().relative_to(base.ROOT).as_posix(): sha(p.read_bytes()) for p in files}
    return dict(ok=True, schema="nova-trace-updates-check-1", verifier=sha(Path(__file__).read_bytes()),
                tools=tools, scripts=scripts, inputs={t: sha(raw) for t, raw in manifests.items()},
                runs={t: {k: h[k] for k in ("python", "durationNs", "proposalNs", "suggestions")}
                      for t, h in headers.items()},
                fixtures=sha((data / "summary.json").read_bytes()), applications=apps, reports=reports, cross=cross)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    names = ("windows", "windows-build", "web", "web-build", "data")
    for name in (*names, "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    inputs = [getattr(args, name.replace("-", "_")).resolve() for name in names]
    out = args.out.resolve()
    if not args.out.is_absolute() or out.exists() or any(out.is_relative_to(root) for root in (*inputs, base.ROOT)):
        parser.error("select a new absolute output directory outside the repository and archives")
    out.mkdir(parents=True, exist_ok=False)
    try:
        result = verify(*inputs, out)
    except (OSError, RuntimeError, ImportError, ValueError, TypeError, KeyError, IndexError, AttributeError,
            OverflowError, RecursionError) as exc:
        write(out / "failure.json", dict(ok=False, error=repr(exc), verifier=sha(Path(__file__).read_bytes())))
        print(f"V07 update evidence rejected: {exc}", file=sys.stderr)
        return 1
    write(out / "summary.json", result)
    print(f"V07 update evidence passed: {out / 'summary.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

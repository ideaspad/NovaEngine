"""Score the recorded proposals. Optional Windows replay uses an unmodified kit build."""
from hashlib import sha256
import json
from pathlib import Path
from shutil import copytree
import subprocess
import sys

base, proposals = map(lambda p: Path(p).resolve(), sys.argv[1:3])

def load(path):
    return json.loads(path.read_bytes())

def require(value, what):
    if not value:
        raise ValueError(what)

def write(file, doc):
    file.write_bytes((json.dumps(doc, ensure_ascii=False, indent=2) + "\n").encode("utf8"))

manifest = load(base / "manifest.json")
for path, (size, digest) in manifest.items():
    data = (base / path).read_bytes()
    require(len(data) == size and sha256(data).hexdigest() == digest, path)
expected = load(base / "protocol.json")["expected"]
rows = {}
for line in proposals.read_text("utf-8-sig").splitlines():
    if not line:
        continue
    row = json.loads(line)
    case, arm = row["case"], row["arm"]
    require((case, arm) not in rows, "repeat")
    actual = [row[key] for key in ("decision", "placement", "override", "activation")]
    require(actual == expected[case], f"{case} {arm} decision")
    for file in row["files"]:
        require(f"{case}/{arm}/{file}" in manifest, file)
    rows[case, arm] = row
require(set(rows) == {(c, a) for c in expected for a in ("base", "plus")}, "arms")
for arm in ("base", "plus"):
    print(arm, "decisions=5/5 files", [len(set(rows[c, arm]["files"])) for c in sorted(expected)])
if len(sys.argv) == 3:
    sys.exit(0)

dotnet, exe, out = (Path(p).resolve() for p in sys.argv[3:])
out.mkdir(parents=True, exist_ok=False)
frames = ["initial", "hover", "pressed", "cancelled", "disabled", "denied", "success", "expired", "reset", "reloaded"]
stats = []

def play(project, tag):
    dest = out / tag
    subprocess.run([dotnet, exe, "--play", "--input", project, "--out", dest], check=True, timeout=120)
    report = load(dest / "play.json")
    require(report["width"] == 960 and report["height"] == 540, "size")
    require([f["name"] for f in report["frames"]] == frames, "frames")
    for f in report["frames"]:
        r = f["receipt"]
        require(r["status"] == 0 and r["submitted"] == r["presented"] == r["readback"] == 1, "receipt")
        image = (dest / f["file"]).read_bytes()
        require(len(image) == 960*540*4 and sha256(image).hexdigest() == f["sha256"], "pixels")
    return report["frames"]

def scope(before, after, x):
    a, b = (memoryview(image).cast("I") for image in (before, after))
    sword = gem = other = 0
    for i, (one, two) in enumerate(zip(a, b)):
        if one == two:
            continue
        v, u = divmod(i, 960)
        if x-60 <= u < x+60 and 130 <= v < 236:
            sword += 1
        elif x-36 <= u < x-4 and 254 <= v < 286:
            gem += 1
        else:
            other += 1
    return [sword, gem, other]

def change(case, slot, edit, op, label):
    source = base / case / "base/project"
    project = out / (label + "-project")
    copytree(source, project)
    path = project / "assets/scene.json"
    scene = load(path)
    item = next(i for i in scene["children"] if i["localId"] == slot)
    if op == "remove":
        require(item.pop("overrides") == [edit], "before remove")
    else:
        item["overrides"] = [edit]
    write(path, scene)
    a = label + "-old"
    b = label + "-new"
    before = play(source, a)
    after = play(project, b)
    # Independent screen-space expectation. No reliance on the supplied view.
    x = {"A":700, "B":720, "C-negative":700, "D-16":720, "D-17":220, "E":700}[label]
    target = "left" if slot == "16" else "right"
    other = "right" if slot == "16" else "left"
    value = .75 if op == "remove" else edit["value"]
    counts = []
    for f, g in zip(before, after):
        require(f["game"][other] == g["game"][other], "other card")
        require(g["game"][target]["opacity"] == value, "active value")
        require(g["game"][target]["placements"] == [slot, "4"], "binding")
        keys = ("requests", "grants", "bursts", "live", "inputCount")
        require(all(f[k] == g[k] for k in keys), "gameplay")
        counts.append(scope((out / a / f["file"]).read_bytes(), (out / b / g["file"]).read_bytes(), x))
    require(all(s > 0 and g > 0 and o == 0 for s, g, o in counts), "unexpected scope")
    r = before[0]["receipt"]
    print(label, "adapter=%04x:%04x" % (r["vendor"], r["adapter"]),
          "frames", len(counts), "initial", counts[0], "outside", sum(c[2] for c in counts), flush=True)
    stats.append(dict(label=label, slot=slot, center=x, opacity=value, counts=counts,
                      before=before[0]["sha256"], after=after[0]["sha256"]))
    write(out / "diff.json", stats)

for case in ("A", "B", "E"):
    proposal = rows[case, "base"]
    change(case, proposal["placement"], proposal["override"], proposal["decision"], case)
# Separate negative controls, never attribute these edits to either participant.
sample = rows["A", "base"]["override"]
change("C", "17", dict(sample, value=.25), "set", "C-negative")
for slot in ("16", "17"):
    change("D", slot, dict(sample, value=.625), "set", "D-" + slot)

"""Opt an isolated ordinary Circuit copy into the Windows development observer."""

from hashlib import sha256
import json
from pathlib import Path


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
FIXTURES = HERE.parents[1] / "fixtures"
BRIDGE = ROOT / "engine/bridges/dev_session/WindowObservation.cs"
UI_PIN = "16b27691df1d9d3ada3911f0db507451bc30564c8143a422d4bd568cfc5c34f0"


def insert(raw, before, after, count=1):
    """Require the exact anchored source and preserve its newline convention."""
    ending = b"\r\n" if b"\r\n" in raw else b"\n"
    old, new = [value.encode("ascii").replace(b"\n", ending) for value in (before, after)]
    if raw.count(old) != count:
        raise ValueError("Unexpected number of instrumentation sites: " + before)
    return raw.replace(old, new)


def controls(raw):
    raw = insert(raw, "sealed class Controls", "sealed partial class Controls")
    raw = insert(raw, "static int Layout(", "int Layout(")
    raw = insert(raw, "stackalloc UiButton[6]", "stackalloc UiButton[7]", 2)
    raw = insert(raw, "        return count;",
                 "        if (blocked) buttons[count++] = Button((Action)90, 856, 262, 68, 68, false);\n"
                 "        return count;")
    raw = insert(raw, "                _ => 7", "                (Action)90 => 0,\n                _ => 7")
    raw = insert(raw, "        ui.Update(ref frame,",
                 "        probe.Begin(ref frame, v, buttons[..count], ui, Observe(puzzle));\n"
                 "        ui.Update(ref frame,")
    # Capture the existing return value rather than calling the rule twice or
    # inferring success from a changed sprite. The two void commands return normally.
    for call in ("Move(0, -1)", "Move(1, 0)", "Move(0, 1)", "Move(-1, 0)", "Undo()", "Next()"):
        raw = insert(raw, f"puzzle.{call};", f"probe.Action(i, (uint)action, puzzle.{call});")
    raw = insert(raw, "puzzle.Reset();", "puzzle.Reset();\n                    probe.Action(i, (uint)action, true);")
    raw = insert(raw, "puzzle.Restart();", "{ puzzle.Restart(); probe.Action(i, (uint)action, true); }")
    end = "\n    }\n\n    // Bits run clockwise"
    return insert(raw, end, "\n        probe.Complete(ref frame, buttons[..count], ui, Consumed, Observe(puzzle));" + end)


def prepare(project: Path, variant: str) -> dict:
    """Apply to a fresh private copy containing the original three C# files and installed Nova.UI.cs."""
    folder = project.resolve(strict=True)
    if variant not in ("original", "moved") or folder.is_relative_to(ROOT):
        raise ValueError("Expected an external original or moved Circuit staging directory")
    fixture = json.loads((FIXTURES / "circuit.json").read_bytes())
    pins = {name: fixture["sourceSha256"][name] for name in ("Controls.cs", "Game.cs", "Puzzle.cs")}
    pins["Nova.UI.cs"] = UI_PIN
    files = {}
    for name, expected in pins.items():
        path = folder / name
        if path.resolve(strict=True) != path or not path.is_file() or path.stat().st_nlink != 1:
            raise ValueError("Expected a private file: " + name)
        raw = path.read_bytes()
        if sha256(raw).hexdigest() != expected:
            raise ValueError("Changed source: " + name)
        files[name] = raw
    for source in (BRIDGE, HERE / "CircuitObservation.cs"):
        target = folder / source.name
        if target.exists() or target.is_symlink():
            raise FileExistsError(target)
        files[source.name] = source.read_bytes()

    if variant == "moved":
        patch = json.loads((FIXTURES / "circuit-b.json").read_bytes())["patch"]
        files["Puzzle.cs"] = insert(files["Puzzle.cs"], patch["before"], patch["after"])
        if sha256(files["Puzzle.cs"]).hexdigest() != patch["sha256"]:
            raise ValueError("Unrecognized Circuit candidate")
    files["Controls.cs"] = controls(files["Controls.cs"])
    call = "controls.Update(ref frame, view, puzzle);"
    files["Game.cs"] = insert(files["Game.cs"], call, call + "\n        controls.ProbeControl(ref frame);")
    # Preserve the SDK hit, layout, capture and routing algorithms byte for byte.
    anchor = "            if (edge.Kind == EdgeKind.Capture)"
    files["Nova.UI.cs"] = insert(files["Nova.UI.cs"], anchor,
                                 "            Nova.Development.WindowObservation.RecordHit(this, i, hit.Id);\n" + anchor)

    after = {name: sha256(raw).hexdigest() for name, raw in files.items()}
    for name, raw in files.items():
        target = folder / name
        if name in pins:
            if sha256(target.read_bytes()).hexdigest() != pins[name]:
                raise ValueError("Staging changed: " + name)
            if pins[name] != after[name]:
                target.write_bytes(raw)
        else:
            with target.open("xb") as stream:
                stream.write(raw)
        if sha256(target.read_bytes()).hexdigest() != after[name]:
            raise ValueError("Staging verification failed: " + name)
    return {"variant": variant, "before": pins, "after": after}

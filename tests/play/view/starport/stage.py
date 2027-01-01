"""Build a private copy of Starport. Keep the original simulation, PNG slots and flight controls."""
from pathlib import Path


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
GAME = ROOT / "games/Starport/Scripts/Game.cs"
BUTTONS = ROOT / "tests/play/edit/portplay/Buttons.cs"
PLUME = HERE.parent / "plume/Plume.cs"
UI = ROOT / "sdk/presentation/ui/Nova.Ui.cs"


def _replace(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"Review Starport adapter after source change at {old!r}")
    return source.replace(old, new)


def stage_plume(source: str) -> str:
    """Also used by the standalone plume regression, without installing a skin."""
    source = _replace(source, "internal sealed class Port : Game2D",
                      "internal sealed partial class Port : Game2D")
    return _replace(source, """        exhaust.Update(dt);
        if (launched) nozzleEmitter.Emit(exhaust, 0, 66, elapsedNs, 92, Flare);
        exhaust.Draw(ref frame, 100, 48, scale, x, nozzle);""",
                    """        StepPlume(elapsedNs);
        DrawPlume(ref frame, scale, x, nozzle);""")


def stage(destination: Path, game: Path = GAME, *, ui_source: bool = True) -> list[Path]:
    """Compile the returned sources alongside the matching ProjectScene.cs and six S2 DLLs.

    Use ui_source=False only when linking a matching Nova.Ui.dll from the runtime SDK.
    """
    source = stage_plume(game.read_text("utf-8"))
    source = _replace(source, "    private readonly UiContext ui = new();\n", "")
    source = _replace(source, """        UiRect left = new(w * .25f - 189 * scale, h * .85f - 76 * scale, 378 * scale, 152 * scale);
        UiRect right = left with { X = left.X + w / 2 };
        ui.Update(ref frame, [new UiButton(1, left), new UiButton(2, right)]);""",
                      "        RouteInput(ref frame);")
    source = _replace(source, "ui.Clicked(1)", "Activated(1)")
    source = _replace(source, "ui.Clicked(2)", "Activated(2)")
    source = _replace(source, "Math.Min(125_000_000UL, frame.ElapsedNs)",
                      "Math.Min(125_000_000UL, resuming ? 0UL : frame.ElapsedNs)")
    source = _replace(source, """        frame.Draw(9, left.X, left.Y, left.Width, left.Height, texture: chinese ? 10u : 9u);
        uint label = (chinese ? 13u : 11u) + (launched ? 1u : 0u);
        frame.Draw(11, right.X, right.Y, right.Width, right.Height, texture: label);""",
                      """        uint label = (chinese ? 13u : 11u) + (launched ? 1u : 0u);
        PaintButtons(ref frame, scale, label);""")
    # Share S2's scene load, binding checks and immutable values. Its old Port
    # companion routes via UiContext and must not also receive this frame.
    bindings, marker, _ = BUTTONS.read_text("utf-8").partition("// Companion of the staged copy")
    if not marker or "internal sealed partial class Port" in bindings:
        raise ValueError("Review the S2 Starport binding boundary")
    files = {"Game.cs": source, "Buttons.cs": bindings.rstrip() + "\n",
             "PortView.cs": (HERE / "PortView.cs").read_text("utf-8"),
             "Plume.cs": PLUME.read_text("utf-8")}
    if ui_source:
        files[UI.name] = UI.read_text("utf-8")
    destination.mkdir(parents=True, exist_ok=True)
    if any((destination / name).exists() for name in files):
        raise FileExistsError(f"A staged file already exists in {destination}")
    for name, text in files.items():
        with (destination / name).open("xb") as stream:
            stream.write(text.encode("utf-8"))
    return [destination / name for name in files]

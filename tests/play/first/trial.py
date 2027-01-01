"""PLFIRST-02. Apply the SDK guide's one visible change to a fresh game copy."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools/project_builder"), str(ROOT / "tools/asset_baker")]

from nova_baker.registry import CookError
from nova_builder import platform
from nova_builder.library_export import writable_output
from nova_builder.managed_game import load_project


FEATURE = "Scripts/Features/TrialChange.cs"


@dataclass(frozen=True)
class Change:
    caller: str
    line: bytes
    token: bytes
    kind: str
    method: str
    value: str


CHANGES = {
    "starfall": Change("Scripts/Hud.cs", b"Screen.Title   => (7u, 8u, Mint),",
                       b"Mint", "uint", "TitleAccent", "0xff7a45ffu"),
    "starport": Change("Scripts/Game.cs",
                       b"float y = floor - h * .2f * lift + scale * 6 * MathF.Sin(time * 3);",
                       b".2f", "float", "LiftRatio", ".18f"),
}


def edit(source: bytes, change: Change):
    # Preserve even mixed line endings and a missing final newline in the caller.
    lines = source.splitlines(keepends=True)
    matches = [i for i, line in enumerate(lines) if line.strip() == change.line]
    if len(matches) != 1:
        raise ValueError(f"{change.caller}: expected exactly one original line: {change.line.decode()}")
    index = matches[0]
    eol = lines[index][len(lines[index].rstrip(b"\r\n")):] or b"\n"
    call = f"TrialChange.{change.method}()"
    lines[index] = lines[index].replace(change.token, call.encode(), 1)
    feature = f"""using System.Runtime.CompilerServices;

namespace Desktop;

internal static class TrialChange
{{
    [MethodImpl(MethodImplOptions.NoInlining)]
    internal static {change.kind} {change.method}()
    {{
        return {change.value};
    }}
}}
""".encode().replace(b"\n", eol)
    breakpoint_line = feature.splitlines().index(f"        return {change.value};".encode()) + 1
    details = dict(caller=f"{change.caller}:{index + 1}", original=change.token.decode(),
                   call=call, value=change.value, breakpoint=f"{FEATURE}:{breakpoint_line}",
                   eol={b"\n": "LF", b"\r\n": "CRLF", b"\r": "CR"}[eol])
    return {change.caller: b"".join(lines), FEATURE: feature}, details


def destination(path: Path, source: Path) -> Path:
    out = writable_output(path, ROOT)
    if os.path.lexists(out):
        raise CookError("output_exists", reason=f"Choose a new output directory: {out}")
    if out.is_relative_to(source) or any((p / name).is_file() for p in out.parents
                                         for name in ("nova.project.json", "sdk.json", "kit.json")):
        raise CookError("output_overlap", reason="Choose a directory outside projects and SDKs.")
    return out


def trial(project: Path, out: Path):
    game = load_project(project)
    out = destination(out, game.root)
    if game.namespace not in CHANGES:
        raise ValueError(f"Expected an original starfall or starport project, got {game.namespace!r}")
    change = CHANGES[game.namespace]
    before = platform._files(game.root)
    if any(name.casefold() == FEATURE.casefold() for name in before):
        raise ValueError(f"Start from an original project without {FEATURE}")
    out.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=out.parent) as temp:
        ready = Path(temp) / "project"
        shutil.copytree(game.root, ready, copy_function=shutil.copyfile)
        if platform._files(ready) != before:
            raise CookError("source_changed", reason="Inputs changed while copying the project.")
        writes, details = edit((ready / change.caller).read_bytes(), change)
        after = before.copy()
        for name, data in writes.items():
            target = ready / name
            target.parent.mkdir(exist_ok=True)
            target.write_bytes(data)
            after[name] = sha256(data).hexdigest()
        copied = load_project(ready)
        if ready / FEATURE not in copied.sources or platform._files(ready) != after:
            raise ValueError(f"Expected only a new {FEATURE} and an edit to {change.caller}")
        if platform._files(game.root) != before:
            raise CookError("source_changed", reason="Project changed during the trial.")
        ready.rename(destination(out, game.root))
    files = {name: dict(before=before.get(name), after=after[name]) for name in writes}
    return dict(namespace=game.namespace, project=str(out), files=files, **details)


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise CookError("invalid_arguments", reason=message)


def main():
    parser = Parser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--project", type=Path, required=True, help="original Starfall or Starport root")
    parser.add_argument("--out", type=Path, required=True, help="new project root outside the checkout")
    try:
        args = parser.parse_args()
        result = trial(args.project, args.out)
    except (OSError, ValueError) as exc:
        error = exc.diagnostic if isinstance(exc, CookError) else {"code": "invalid_trial"}
        error.setdefault("reason", str(exc))
        print(json.dumps(dict(ok=False, stage="trial", error=error)))
        return 2
    print(json.dumps(dict(ok=True, stage="trial", result=result)))
    return 0


if __name__ == "__main__":
    sys.exit(main())

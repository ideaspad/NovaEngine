"""Extract one original PLCASE-01 project alongside a separately maintained Application/."""
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import check


def inventory(project, names):
    # Application may contain a different build and is never traversed. The
    # offline checker still rejects it if presented as part of the original.
    check.local(project, directory=True)
    excluded = set()
    if os.path.lexists(project / "Application"):
        check.local(project / "Application", directory=True)
        excluded.add("Application")
    check.inventory(project, names | excluded)
    return excluded


def export(game, project, out):
    record = check.fixture(game)
    names = set(record["projectLfSha256"]) | set(record["sourceLfSha256"])
    names.update(f"Assets/{theme}/{slot['name']}.png"
                 for theme in record["offlineInputs"]["themes"] for slot in record["textures"])
    excluded = inventory(project, names)
    check.require(not os.path.lexists(out), "output_exists", str(out))
    out = out.resolve()
    protected = [project.resolve(strict=True), HERE]
    protected.extend(p for p in HERE.parents if (p / "AGENTS.md").is_file())
    check.require(not any(out.is_relative_to(p) for p in protected), "output_overlap", str(out))
    out.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=out.parent) as work:
        stage = Path(work) / "original"
        for name in sorted(names):
            dest = stage / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(check.read(project / name))
        result = check.check_project(stage, record)
        check.require(inventory(project, names) == excluded, "source_changed", str(project))
        actual = {name: check.digest(check.read(project / name)) for name in sorted(names)}
        check.require(check.table_digest(actual) == result["projectSha256"], "source_changed", str(project))
        check.require(not os.path.lexists(out), "output_exists", str(out))
        stage.rename(out)
    return dict(game=game, out=str(out), files=len(names), excluded=sorted(excluded),
                projectSha256=result["projectSha256"], fixtureSha256=result["fixtureSha256"])


def main():
    parser = check.Parser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--game", action=check.Once, required=True, type=str.lower, choices=check.PINS)
    parser.add_argument("--project", action=check.Once, required=True, type=Path)
    parser.add_argument("--out", action=check.Once, required=True, type=Path)
    args = parser.parse_args()
    return export(args.game, args.project, args.out)


if __name__ == "__main__":
    try:
        print(json.dumps(dict(ok=True, stage="export-original", result=main())))
    except (check.Mismatch, OSError, ValueError, TypeError, KeyError, RecursionError) as exc:
        print(json.dumps(dict(ok=False, stage="export-original",
                              error=dict(code=getattr(exc, "code", "invalid_input"), reason=str(exc)))))
        sys.exit(2)

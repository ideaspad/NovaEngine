"""Compare the source inputs of two clean builds and a release engineering run.

Run after verify.py --verify-archive. This only checks source identity. It
does not certify suite results, performance, or a release.
"""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path, PureWindowsPath
import runpy
import sys


ROOT = Path(__file__).resolve().parents[2]
CLEAN = runpy.run_path(str(ROOT / "ci" / "verify_clean_build.py"))


# Keep in sync with verify.freeze. A relocation may change tool locations only.
RELOCATABLE = {f"tests/{name}/verify.py" for name in ("bundle", "diagnostics", "export", "reload")}
RELOCATABLE.add("tools/project_builder/nova_builder/pipeline.py")
TOOL_DIRS = {"F:/emsdk/upstream/emscripten", "F:/emsdk/upstream/bin", "F:/ninja-win"}


def read(path: Path) -> dict:
    data = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(data, dict):
        raise ValueError(f"object required in {path}")
    return data


def sources(folder: Path) -> dict[str, str]:
    if not folder.is_dir():
        raise ValueError(f"missing source directory {folder}")
    files, excluded = CLEAN["scan_source_tree"](folder)
    if not files or excluded:
        raise ValueError(f"missing files or unexpected exclusions in {folder}: {excluded[:5]}")
    return {key: value[0] for key, value in files.items()}


def clean_inputs(folder: Path, chrome: bool) -> dict[str, str]:
    report = read(folder / "clean_build_report.json")
    tree = report["source_tree"]
    if (report["ok"] is not True or tree["post_run_clean"] is not True
            or tree["post_run_drift"] != [] or report["evidence_errors"] != []):
        raise ValueError(f"failed or dirty build in {folder}")
    rt = report["runtime2d_integration"]
    if rt["enabled"] is not chrome or (chrome and (
            rt["skip_chrome"] is not False or rt["status"] != "pass")):
        raise ValueError(f"wrong integration mode in {folder}")
    files = sources(folder / "src")
    if (tree["file_count"] != len(files)
            or tree["combined_sha256"] != CLEAN["combined_tree_sha256"](files)):
        raise ValueError(f"clean source changed in {folder}")
    return files


def compare(base: Path, integration: Path, review: Path) -> dict:
    original = clean_inputs(base, False)
    if clean_inputs(integration, True) != original:
        raise ValueError("Chrome integration used different source files")
    inputs, plan = read(review / "inputs.json"), read(review / "plan.json")
    if inputs["source"] != original:
        raise ValueError("final review used different source files")
    frozen = sources(review / "s" / "ge")
    revision = sha256(json.dumps(frozen, sort_keys=True).encode()).hexdigest()
    if (frozen != inputs["relocated"] or revision != inputs["revision"]
            or revision != plan["revision"] or original.keys() != frozen.keys()):
        raise ValueError("relocated source or its revision changed")
    # Derive all file paths from a local scan. Never open a path from the report.
    changed = {key for key in original if original[key] != frozen[key]}
    if changed != set(inputs["paths"]):
        raise ValueError("unreported source relocation")
    if not changed <= RELOCATABLE:
        raise ValueError("unexpected relocation target")
    locations = {}
    for key in changed:
        data = (base / "src" / key).read_bytes()
        for old, new in inputs["paths"][key].items():
            tool = old.replace("\\", "/")
            if (tool not in TOOL_DIRS or old not in {tool, tool.replace("/", "\\")}
                    or old.encode() not in data or not isinstance(new, str)
                    or not (Path(new).is_absolute() or PureWindowsPath(new).is_absolute())
                    or any(c in new for c in "\r\n\0\\\"")
                    or ".." in PureWindowsPath(new).parts or locations.setdefault(tool, new) != new):
                raise ValueError(f"unexpected tool relocation in {key}")
            data = data.replace(old.encode(), new.encode())
        if sha256(data).hexdigest() != frozen[key]:
            raise ValueError(f"relocation does not explain the change in {key}")
    return dict(source_sha256=CLEAN["combined_tree_sha256"](original), file_count=len(original),
                relocated_files=sorted(changed), revision=revision, batch_id=plan["batch_id"])


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("base", "integration", "review"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    try:
        print(json.dumps(compare(args.base, args.integration, args.review), indent=2))
    except (OSError, ValueError, KeyError, AttributeError, TypeError) as exc:
        print(f"input comparison failed: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

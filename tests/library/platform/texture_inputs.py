"""Generate two detached 16-texture deliveries for shared application tests."""

import argparse
from pathlib import Path
import shutil
import sys

LIBRARY = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(LIBRARY / "build"), str(LIBRARY / "resources")]
from test_delivery import Delivery
from make_inputs import change_pixel, read, texture, write


def generate(output):
    if output.is_relative_to(LIBRARY.parents[1]):
        raise ValueError("use a new directory outside the repository")
    output.mkdir(parents=True)
    fixture = Delivery()
    try:
        fixture.setUp()
        project = fixture.root
        config = read(project / "nova.project.json")
        ids = read(project / "assets.ids.json")
        for i in range(1, 16):
            key = f"texture-{i:02d}"
            texture(project, ids["events"], f"d8{i:014x}", key)
            config["groups"]["startup"].append("game:gear/" + key)
        write(project / "assets.ids.json", ids)
        write(project / "nova.project.json", config)
        args = []
        for index in range(2):
            if index:
                change_pixel(project)
            result = fixture.build(target="windows", profile="development")
            path = output / str(index)
            shutil.copytree(fixture.out / result["directory"], path)
            args.extend([str(path), result["compatibility"], result["delivery"]["sha256"]])
        (output / "argv.txt").write_text("\n".join(args) + "\n", encoding="utf-8")
    finally:
        fixture.doCleanups()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    generate(parser.parse_args().out.resolve())

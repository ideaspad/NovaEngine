"""Install just the optional mapping between Nova.Assets and Nova.Scene."""
import argparse
import os
from pathlib import Path
import tempfile

HERE = Path(__file__).resolve().parent
PROPS = "Nova.SceneAssets.props"


def install(prefix: Path) -> Path:
    if os.path.lexists(prefix):
        raise FileExistsError(f"prefix already exists: {prefix}")
    prefix.parent.mkdir(parents=True, exist_ok=True)
    share = Path("share/NovaSceneAssets")
    with tempfile.TemporaryDirectory(dir=prefix.parent) as temp:
        stage = Path(temp) / "package"
        target = stage / share
        target.mkdir(parents=True)
        for name in (PROPS, "Nova.SceneAssets.cs", "Nova.Preview.cs"):
            source = HERE / name
            if source.resolve(strict=True) != source or not source.is_file():
                raise ValueError(f"expected a sibling source: {name}")
            (target / name).write_bytes(source.read_bytes())
        stage.rename(prefix)
    return prefix / share / PROPS


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", type=Path, required=True)
    try:
        print(install(parser.parse_args().prefix))
    except (OSError, ValueError) as error:
        parser.error(str(error))

"""Install the optional managed effect adapter under a fresh, relocatable prefix."""
import argparse
import os
from pathlib import Path
import tempfile

HERE = Path(__file__).resolve().parent
FILES = ("Nova.Effects.props", "Nova.Effects.cs")


def install(prefix: Path) -> Path:
    if os.path.lexists(prefix):
        raise FileExistsError(f"prefix already exists: {prefix}")
    files = {}
    for name in FILES:
        source = HERE / name
        if not source.is_file() or source.resolve(strict=True) != source:
            raise ValueError(f"missing or redirected input: {source}")
        files[name] = source.read_bytes()

    relative = Path("share/NovaEffects")
    prefix.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=prefix.parent) as temporary:
        stage = Path(temporary) / "package"
        (stage / relative).mkdir(parents=True)
        for name, data in files.items():
            (stage / relative / name).write_bytes(data)
        if any((HERE / name).read_bytes() != data for name, data in files.items()):
            raise ValueError("effect inputs changed during installation")
        stage.rename(prefix)
    return prefix / relative / "Nova.Effects.props"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", type=Path, required=True)
    try:
        print(install(parser.parse_args().prefix))
    except (OSError, ValueError) as error:
        parser.error(str(error))

"""Install the optional managed composition adapter under a fresh, relocatable prefix."""
import argparse
import os
from pathlib import Path
import tempfile

HERE = Path(__file__).resolve().parent
FILES = ("Nova.Composition.props", "Nova.Composition.cs", "Nova.Glyphs.cs")


def install(prefix: Path) -> Path:
    prefix = Path(os.path.abspath(prefix))
    if os.path.lexists(prefix):
        raise FileExistsError(f"prefix already exists: {prefix}")
    if prefix.parent.resolve() != prefix.parent:
        raise ValueError(f"redirected prefix parent: {prefix.parent}")
    files = {}
    for name in FILES:
        source = HERE / name
        if not source.is_file() or source.resolve(strict=True) != source:
            raise ValueError(f"missing or redirected input: {source}")
        files[name] = source.read_bytes()
        if not files[name].strip():
            raise ValueError(f"empty input: {source}")

    relative = Path("share/NovaComposition")
    prefix.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=prefix.parent) as temporary:
        stage = Path(temporary) / "package"
        (stage / relative).mkdir(parents=True)
        for name, data in files.items():
            (stage / relative / name).write_bytes(data)
        if any((HERE / name).read_bytes() != data for name, data in files.items()):
            raise ValueError("composition inputs changed during installation")
        stage.rename(prefix)
    return prefix / relative / "Nova.Composition.props"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", type=Path, required=True)
    try:
        print(install(parser.parse_args().prefix))
    except (OSError, ValueError) as error:
        parser.error(str(error))

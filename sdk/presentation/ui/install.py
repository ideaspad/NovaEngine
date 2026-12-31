"""Install only the optional UI managed sources. The native bridge and
the game's Nova.Assets library are separate dependencies of the consumer.
"""
import argparse
import os
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
FILES = ("Nova.Ui.props", "Nova.Ui.cs")


def install(prefix: Path) -> Path:
    prefix = Path(os.path.abspath(prefix))
    share = prefix / "share"
    target = share / "NovaUi"
    if os.path.lexists(target):
        raise FileExistsError(f"UI package already exists: {target}")
    for folder in (prefix, share):
        if folder.is_symlink() or folder.resolve() != folder.absolute():
            raise ValueError(f"expected a direct installation directory: {folder}")

    sources = {}
    for name in FILES:
        path = HERE / name
        if not path.is_file() or path.resolve(strict=True) != path:
            raise ValueError(f"missing or redirected UI input: {path}")
        sources[name] = path.read_bytes()
        if not sources[name].strip():
            raise ValueError(f"empty UI input: {path}")

    # The prefix can already contain the asset reader or native libraries.
    # Publish the new component together, without rewriting the shared root.
    share.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=share) as temporary:
        stage = Path(temporary) / target.name
        stage.mkdir()
        for name, raw in sources.items():
            (stage / name).write_bytes(raw)
        if any((HERE / name).read_bytes() != raw for name, raw in sources.items()):
            raise ValueError("UI inputs changed during installation")
        stage.rename(target)
    return target / "Nova.Ui.props"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", type=Path, required=True)
    try:
        print(install(parser.parse_args().prefix))
    except (OSError, ValueError) as error:
        parser.error(str(error))

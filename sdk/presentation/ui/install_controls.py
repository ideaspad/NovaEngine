"""Add the optional control bindings to a matching installed UI source package."""
import argparse
import os
from pathlib import Path
from tempfile import TemporaryDirectory


HERE = Path(__file__).resolve().parent
FILES = ("Nova.Ui.Controls.props", "Nova.Ui.Controls.cs")
BASE = ("Nova.Ui.props", "Nova.Ui.cs")


def read(path: Path) -> bytes:
    if not path.is_file() or path.resolve(strict=True) != path:
        raise ValueError(f"missing or redirected input: {path}")
    data = path.read_bytes()
    if not data.strip():
        raise ValueError(f"empty input: {path}")
    return data


def install(prefix: Path) -> Path:
    share = Path(os.path.abspath(prefix)) / "share"
    target = share / "NovaUiControls"
    if os.path.lexists(target):
        raise FileExistsError(f"controls package already exists: {target}")
    inputs = {name: read(HERE / name) for name in (*BASE, *FILES)}

    def verify_base():
        for name in BASE:
            if read(share / "NovaUi" / name) != inputs[name]:
                raise ValueError(f"mismatched UI source: {name}")

    verify_base()
    with TemporaryDirectory(dir=share) as temp:
        stage = Path(temp) / target.name
        stage.mkdir()
        for name in FILES:
            (stage / name).write_bytes(inputs[name])
        verify_base()
        if any(read(HERE / name) != data for name, data in inputs.items()):
            raise ValueError("UI sources changed during installation")
        stage.rename(target)
    return target / FILES[0]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", type=Path, required=True)
    try:
        print(install(parser.parse_args().prefix))
    except (OSError, ValueError) as error:
        parser.error(str(error))

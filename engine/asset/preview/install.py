"""Install the optional Nova.Assets source package under a new relocatable prefix."""
import argparse
import os
from pathlib import Path
import tempfile

HERE = Path(__file__).resolve().parent
ENGINE = HERE.parents[1]
FILES = (
    HERE / "Nova.Assets.props",
    HERE / "SourceStore.cs",
    HERE / "SourceIdentity.cs",
    HERE / "FieldCatalog.cs",
    HERE / "AssetReader.cs",
    HERE / "AssetGraph.cs",
    HERE / "PackReader.cs",
    ENGINE / "bridges/resources/PreviewLoader.cs",
    ENGINE / "reflection/managed/Nova.Declarations.cs",
)


def install(prefix: Path) -> Path:
    if os.path.lexists(prefix):
        raise FileExistsError(f"prefix already exists: {prefix}")
    relative = Path("share/NovaAssets")
    prefix.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=prefix.parent) as temp:
        stage = Path(temp) / "package"
        target = stage / relative
        target.mkdir(parents=True)
        for source in FILES:
            if source.resolve(strict=True) != source or not source.is_file():
                raise ValueError(f"expected a regular source file: {source}")
            (target / source.name).write_bytes(source.read_bytes())
        stage.rename(prefix)
    return prefix / relative / "Nova.Assets.props"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", type=Path, required=True)
    try:
        print(install(parser.parse_args().prefix))
    except (OSError, ValueError) as error:
        parser.error(str(error))

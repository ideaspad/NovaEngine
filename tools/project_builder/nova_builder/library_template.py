"""Create an editable project from a verified, installed Nova Library SDK."""
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from nova_baker.registry import CookError, digest, document


_TEMPLATE = Path("templates/library/v05")
_FILES = ("art/blade.png", "art/blade.png.meta", "assets.ids.json", "nova.project.json",
          "prefabs/main.json", "prefabs/preview.json", "src/game.cpp")


def _host_project(raw):
    project = document(raw, "nova.project.json")
    if "groups" not in project:
        raise CookError("invalid_template", path="nova.project.json", field="groups")
    project.update(host="custom", modules=["RuntimeCore"], assetRoots=[], identityFiles=[])
    del project["groups"]
    return (json.dumps(project, ensure_ascii=False, indent=2) + "\n").encode("utf-8")


def create_project(sdk: Path, destination: Path, *, variant: str) -> dict:
    """Stage the complete V05 project beside a new destination and publish once."""
    from .library_export import writable_output

    if variant not in ("content", "host"):
        raise CookError("invalid_variant", field="variant", value=variant)
    try:
        sdk = Path(sdk).resolve()
        destination = writable_output(Path(destination), sdk)
        if os.path.lexists(destination):
            raise CookError("output_exists", path=str(destination))

        files = {}
        destination.parent.mkdir(parents=True, exist_ok=True)
        with TemporaryDirectory(prefix=".nova-init-", dir=destination.parent) as temp:
            staged = Path(temp) / "project"
            for name in _FILES:
                source = sdk / _TEMPLATE / name
                if not source.is_file() or not source.resolve().is_relative_to(sdk):
                    raise CookError("invalid_template", path=(_TEMPLATE / name).as_posix())
                data = source.read_bytes()
                if not data:
                    raise CookError("invalid_template", path=(_TEMPLATE / name).as_posix())
                if name == "nova.project.json" and variant == "host":
                    data = _host_project(data)
                path = staged / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
                files[name] = digest(data)
            writable_output(destination, sdk)
            if os.path.lexists(destination):
                raise CookError("output_exists", path=str(destination))
            staged.rename(destination)
        return {"variant": variant, "files": files}
    except OSError as error:
        raise CookError("template_io", path=error.filename or str(destination), reason=str(error)) from error

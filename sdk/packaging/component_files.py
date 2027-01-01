"""Production sources for the installed managed-game inspector and preparer."""
from pathlib import Path
import stat


# Keep this set explicit. Adjacent SDK builders, tests and sample tools are not
# inputs. game_content stages the two generators by path, outside the import graph.
_SOURCES = (
    "engine/bridges/registration/generate.py",
    "tools/binding_generator/library_metadata.py",
    "tools/project_builder/nova_game.py",
    *(f"tools/project_builder/nova_builder/{name}.py" for name in (
        "__init__", "cmake_work", "game_content", "library_artifact", "library_distribution",
        "library_export", "library_project", "managed_game", "path_safety", "platform",
    )),
    *(f"tools/asset_baker/nova_baker/{name}.py" for name in (
        "__init__", "atlas", "library_cache", "library_catalog", "library_diagnostics",
        "library_graph", "library_groups", "library_impact", "library_provenance",
        "library_types", "registry", "source_index",
    )),
)


def source_files(repo: Path) -> list[str]:
    """Validate the inputs under a single prefix and return their installation paths."""
    names = sorted(_SOURCES)
    for name in names:
        source = repo / name
        # lstat each component to reject junctions as well as file symlinks on Windows.
        path = repo
        for part in name.split("/"):
            path /= part
            info = path.lstat()
            if getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
                raise ValueError(f"Linked SDK source path: {path}")
            if path == source:
                if not stat.S_ISREG(info.st_mode) or not info.st_size:
                    raise ValueError(f"Expected a non-empty SDK source file: {source}")
            elif not stat.S_ISDIR(info.st_mode):
                raise ValueError(f"Expected an SDK source directory: {path}")
    return names

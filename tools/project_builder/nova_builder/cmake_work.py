"""Keep Windows CMake's process directory separate from the caller's build tree."""
from contextlib import contextmanager
import os
from pathlib import Path
import shutil
import tempfile


@contextmanager
def cmake_work(work: Path, *, cache: Path | None = None):
    """Use absolute -S/-B and install paths, even with a Unicode working directory.

    Some Windows CMake builds abort in find_program on the current directory.
    Emscripten also passes its cache to cmake_path(CONVERT). Keep any disposable
    copy outside that input, including when TEMP itself is inside the build.
    """
    if os.name != "nt" or (str(work).isascii() and (cache is None or str(cache).isascii())):
        yield work
        return
    source = cache.resolve() if cache is not None else None
    for base in dict.fromkeys((Path(tempfile.gettempdir()), work, *work.parents)):
        base = base.resolve()
        if not str(base).isascii() or (source and base.is_relative_to(source)):
            continue
        try:
            temporary = tempfile.TemporaryDirectory(dir=base, prefix="nova-cmake-")
        except OSError:
            continue
        with temporary as path:
            yield Path(path)
        return
    raise OSError("No writable temporary directory usable by Windows CMake")


@contextmanager
def cmake_tool_root(work: Path, root: Path):
    """Keep a Windows tool's linker path out of CMake's cmake_path(NORMAL_PATH).

    The same spelling must live through configure, compile and install. Callers
    must not resolve it again. Do not require Windows Developer Mode or mutate
    the original installation when creating directory symlinks is disallowed.
    """
    if os.name != "nt" or str(root).isascii():
        yield root
        return
    with cmake_work(work, cache=root) as scratch:
        local = scratch / "tools"
        try:
            local.symlink_to(root, target_is_directory=True)
        except OSError:
            shutil.copytree(root, local, copy_function=shutil.copyfile)
        yield local

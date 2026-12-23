"""Native compiler and PE inspection for the standalone module verifiers."""

import os
import re
import shutil
import struct

from check_foundation_links import windows_dependencies


MSVC = os.name == "nt" and not shutil.which("g++") and bool(shutil.which("cl"))
CXX = "cl" if MSVC else "g++"


def syntax_probe(compiler, source, *includes, optimize=True):
    if MSVC:
        return [compiler, "/nologo", "/Zs", "/TP", "/std:c++20", "/W4", "/WX", "/GR-",
                "/EHs-c-", "/permissive-", "/utf-8", "/Zc:__cplusplus",
                *(["/O2"] if optimize else []), *(f"/I{path}" for path in includes), source]
    return [compiler, "-std=c++20", *(["-O2"] if optimize else []), "-Wall", "-Wextra",
            "-Werror", "-fno-exceptions", "-fno-rtti",
            *(arg for path in includes for arg in ("-I", path)), "-fsyntax-only", source]


def msvc_imports(binary):
    try:
        imports = windows_dependencies(binary)
    except (OSError, ValueError, struct.error) as error:
        return None, str(error)
    return (sorted(set(imports)), None) if imports else (None, "no DLL imports found")


def msvc_archive_refs(text):
    # LINK lists static archive members as library:member.obj.
    names = re.findall(r"(?:^|\s)([\w.+-]+):\S+\.obj\b", text, re.I)
    return sorted({name if name.lower().endswith(".lib") else name + ".lib" for name in names})

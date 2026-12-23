"""Keep wasm-ld map dependency searches out of hexadecimal offset columns."""
from __future__ import annotations

import re

_HEADER = ("Addr", "Off", "Size", "Out", "In", "Symbol")
_ROW = re.compile(
    r"^[ \t]*(?:-|[0-9a-fA-F]+)[ \t]+(?:-|[0-9a-fA-F]+)[ \t]+"
    r"(?:-|[0-9a-fA-F]+)(?=[ \t]|\r?$)",
    re.MULTILINE,
)


def wasm_link_names(text: str) -> str:
    """Blank only the three numeric columns of recognized wasm-ld rows.

    Keep line and character offsets, including any trailing path or symbol on
    the same row. Unknown formats and unrecognized rows stay fully searchable.
    """
    if tuple(text.partition("\n")[0].split()) != _HEADER:
        return text
    return _ROW.sub(lambda match: " " * len(match[0]), text)

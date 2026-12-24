"""Offline submissions. Only the public packet is passed to this process."""
import json
import os
from pathlib import Path
import re
import stat
import sys

sys.dont_write_bytecode = True

_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x0400)
_MAX_PACKET_FILE_BYTES = 1024 * 1024
_WIN_RESERVED_NAMES = frozenset({
    "CON", "PRN", "AUX", "NUL",
    *(f"COM{i}" for i in range(1, 10)),
    *(f"LPT{i}" for i in range(1, 10)),
})


def _is_reparse_or_symlink(st: os.stat_result) -> bool:
    if stat.S_ISLNK(st.st_mode):
        return True
    attrs = getattr(st, "st_file_attributes", 0)
    return bool(attrs & _FILE_ATTRIBUTE_REPARSE_POINT)


def _check_safe_node(path: Path) -> os.stat_result:
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                raise ValueError(f"junction not allowed: {path}")
        except OSError:
            pass
    st = os.lstat(path)
    if _is_reparse_or_symlink(st):
        raise ValueError(f"symlink or reparse point not allowed: {path}")
    return st


def _safe_read_packet_file(base_dir: Path, filename: str) -> str:
    if not isinstance(filename, str) or not filename or "\x00" in filename:
        raise ValueError("invalid packet filename")
    if "/" in filename or "\\" in filename or ":" in filename or filename in (".", "..") or Path(filename).name != filename:
        raise ValueError(f"path traversal not allowed: {filename!r}")
    if filename.split(".", 1)[0].upper() in _WIN_RESERVED_NAMES:
        raise ValueError(f"reserved filename not allowed: {filename!r}")

    base_st = _check_safe_node(base_dir)
    if not stat.S_ISDIR(base_st.st_mode):
        raise ValueError(f"packet directory is not a directory: {base_dir}")
    base_resolved = base_dir.resolve()
    target = base_resolved / filename
    st = _check_safe_node(target)
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"packet entry is not a regular file: {filename}")
    if st.st_size > _MAX_PACKET_FILE_BYTES:
        raise ValueError(f"packet file exceeds size limit: {filename}")
    if target.resolve().parent != base_resolved:
        raise ValueError(f"packet file escapes packet directory: {filename}")

    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    fd = os.open(target, flags)
    try:
        fd_st = os.fstat(fd)
        if not stat.S_ISREG(fd_st.st_mode) or fd_st.st_size > _MAX_PACKET_FILE_BYTES:
            raise ValueError(f"packet file changed during read: {filename}")
        chunks: list[bytes] = []
        total = 0
        while True:
            chunk = os.read(fd, 65536)
            if not chunk:
                break
            total += len(chunk)
            if total > _MAX_PACKET_FILE_BYTES:
                raise ValueError(f"packet file exceeded size limit: {filename}")
            chunks.append(chunk)
        text = b"".join(chunks).decode("utf-8", errors="strict")
    finally:
        os.close(fd)
    if "\x00" in text:
        raise ValueError(f"NUL byte in packet file: {filename}")
    return text.replace("\r\n", "\n").replace("\r", "\n")


def load_packet_templates(packet_dir: Path | None = None) -> tuple[str, str]:
    base = Path.cwd() if packet_dir is None else Path(packet_dir)
    doc = _safe_read_packet_file(base, "DAS_GAME_API.md")
    brief = _safe_read_packet_file(base, "brief.md")
    if "Relay counter" not in brief:
        raise ValueError("unexpected task")
    das_match = re.search(r"```das\n(.*?)```", doc, re.S)
    if das_match is None:
        raise ValueError("missing das template in DAS_GAME_API.md")
    rml_match = re.search(r"<rml>.*?</rml>", doc)
    if rml_match is None:
        raise ValueError("missing rml template in DAS_GAME_API.md")
    template = das_match.group(1)
    rml = rml_match.group(0)
    if "* 1" not in template:
        raise ValueError("missing baseline multiplier in das template")
    if "{{score}}" not in rml:
        raise ValueError("missing score binding in rml template")
    return template, rml


def _validate_multiplier(value: object) -> str:
    if isinstance(value, bool):
        raise ValueError("multiplier must not be bool")
    if isinstance(value, int):
        return str(value)
    if isinstance(value, str) and value and "\x00" not in value and "\n" not in value and "\r" not in value:
        return value
    raise ValueError(f"invalid multiplier: {value!r}")


def format_attempt(template: str, rml: str, first=3, second=5, left=2, stale=False) -> list[str]:
    if not isinstance(stale, bool):
        raise ValueError("stale must be bool")
    if isinstance(left, bool) or not isinstance(left, int):
        raise ValueError("left must be an integer")
    first_str = _validate_multiplier(first)
    second_str = _validate_multiplier(second)
    return [
        template.replace("* 1", f"* {first_str}"),
        rml.replace("{{score}}", "0") if stale else rml,
        f"#hit {{ left: {left}px; }}",
        template.replace("* 1", f"* {second_str}"),
    ]


def build_attempts(packet_dir: Path | None = None) -> list[list[str] | None]:
    template, rml = load_packet_templates(packet_dir)
    return [
        format_attempt(template, rml, first="true"),
        format_attempt(template, rml),
        format_attempt(template, rml, second=3),
        format_attempt(template, rml, stale=True),
        format_attempt(template, rml, left=29),
        format_attempt(template, rml),
        None,
    ]


def main() -> int:
    print(json.dumps(build_attempts(Path.cwd()), allow_nan=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

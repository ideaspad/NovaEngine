"""RFFLOW-03. Identical literal file tools for both arms, on one private copy per trial."""

from hashlib import sha256
import json
import os
from pathlib import Path
import re
import stat
import tempfile
import threading
import time


_LOCK = threading.Lock()
_RESERVED = re.compile(r"(?:CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|CLOCK\$|(?:COM|LPT)[0-9¹²³])", re.I)


def definitions(arm, case):
    """Keep path choices out of the schema. Only files may enumerate the read list."""
    def text(n=1):
        return dict(type="string", minLength=n)

    def offset():
        return dict(type="integer", minimum=0)

    return {
        "files": dict(help="列出可读路径与写权限。offset 从0开始，按 next 翻页。",
                      params=dict(offset=offset())),
        "read": dict(help="读文本并取 version。offset 为从0起的 UTF-8 字节位置，按 next 翻页。",
                     params=dict(path=text(), offset=offset())),
        "find": dict(help="在文件中按原文查找，返回位置与 version。字节 offset 从0起，按 next 翻页。",
                     params=dict(path=text(), text=text(), offset=offset())),
        "edit": dict(help="用该文件最新 version 将唯一原文 old 替换为 new，可用空串删除。",
                     params=dict(path=text(), version=dict(type="integer", minimum=1), old=text(), new=text(0))),
    }


class _Reject(ValueError):
    pass


def _require(valid, reason):
    if not valid:
        raise _Reject(reason)


def _time(deadline):
    if deadline is not None:
        _require(time.monotonic_ns() < deadline, "timeout")


def _component(part):
    # These are file names, never drive names, alternate streams or Win32 devices.
    _require(part and not part.endswith((" ", ".")) and
             not any(c in '<>:"/\\|?*' or ord(c) < 32 for c in part) and
             not _RESERVED.fullmatch(part.split(".", 1)[0].rstrip()), "invalid_path")
    part.encode("utf-8")


def _scope(case):
    root, read, write = case.get("project"), case.get("read"), case.get("write")
    _require(isinstance(root, Path) and root.is_absolute() and root.parent != root
             and not root.drive.startswith("\\\\"), "invalid_project")
    for part in root.parts[1:]:
        _component(part)
    _require(type(read) is list and type(write) is list and all(type(s) is str for s in read + write),
             "invalid_scope")
    _require(len(set(read)) == len(read) and len(set(write)) == len(write)
             and set(write) <= set(read), "invalid_scope")
    names = {}
    for name in read:
        parent = ""
        for part in name.split("/"):
            _component(part)
            key = parent, part.casefold()
            _require(names.setdefault(key, part) == part, "path_alias")
            parent += part + "/"
    return root, sorted(read), set(write)


def _info(path, folder=False):
    info = path.lstat()
    _require(not stat.S_ISLNK(info.st_mode) and not
             getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT, "indirect_path")
    if folder:
        _require(stat.S_ISDIR(info.st_mode), "invalid_directory")
    else:
        _require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1, "unsafe_file")
    return info


def _inspect(root, path):
    for folder in reversed(path.parents):
        _info(folder, folder=True)
    info = _info(path)
    # Reject case variants and short-name aliases even on a case-insensitive volume.
    if os.name == "nt":
        expected = root.resolve(strict=True) / path.relative_to(root)
        _require(str(path.resolve(strict=True)) == str(expected), "path_alias")
    return info


def _stamp(info):
    return info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_nlink, info.st_mode


def _load(root, path, deadline=None, *, keep=True):
    _time(deadline)
    initial = _inspect(root, path)
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_NONBLOCK", 0)
    digest, blocks = sha256(), []
    with os.fdopen(os.open(path, flags), "rb") as stream:
        def check(info):
            _require(_stamp(info) == _stamp(initial), "changed")

        check(os.fstat(stream.fileno()))
        while block := stream.read(128 * 1024):
            _time(deadline)
            digest.update(block)
            if keep:
                blocks.append(block)
        check(os.fstat(stream.fileno()))
        check(_inspect(root, path))
    _time(deadline)
    return b"".join(blocks), (str(root), _stamp(initial), digest.hexdigest())


def inventory(case: dict) -> dict[str, str]:
    """Hash exactly the public read set, including any authorized binary files."""
    try:
        with _LOCK:
            root, names, _ = _scope(case)
            for folder in [*reversed(root.parents), root]:
                _info(folder, folder=True)
            return {name: _load(root, root / name, keep=False)[1][-1] for name in names}
    except (OSError, UnicodeError, _Reject) as error:
        code = str(error) if isinstance(error, _Reject) else "file_unavailable"
        raise ValueError(code) from None


def _fits(data):
    return len(json.dumps(data, ensure_ascii=False).encode("utf-8")) <= 1900


def _files(names, writable, offset):
    _require(offset <= len(names), "invalid_offset")
    rows = []
    result = dict(files=rows, next=None)
    for index in range(offset, len(names)):
        name = names[index]
        rows.append(dict(path=name, write=name in writable))
        if not _fits(dict(files=rows, next=index + 1)):
            rows.pop()
            _require(rows, "path_too_long")
            result["next"] = index
            break
    return result


def _read(raw, start):
    # Use complete code points. Account for the serialized size of escaped source.
    chunk = raw[start:start + 2000].decode("utf-8", errors="ignore")
    result = dict(start=start, line=raw.count(b"\n", 0, start) + 1)
    low, high = 0, len(chunk)
    while low < high:
        mid = (low + high + 1) // 2
        if len(json.dumps(chunk[:mid], ensure_ascii=False).encode()) <= 1600:
            low = mid
        else:
            high = mid - 1
    text = chunk[:low]
    end = start + len(text.encode())
    return dict(result, text=text, end=end, next=end if end < len(raw) else None)


def _find(raw, needle, start):
    hits = []
    at = raw.find(needle, start)
    while at >= 0:
        stop = at + len(needle)
        context = raw[max(0, at - 40):at + 80].decode("utf-8", errors="ignore")
        hits.append(dict(start=at, end=stop, line=raw.count(b"\n", 0, at) + 1, context=context))
        if len(json.dumps(hits, ensure_ascii=False).encode()) > 1600:
            hits.pop()
            return dict(matches=hits, next=at)
        at = raw.find(needle, at + 1)
    return dict(matches=hits, next=None)


def _record(cache, name, token):
    seen = cache.setdefault("seen", {})
    if name not in seen or seen[name][1] != token:
        cache["serial"] = cache.get("serial", 0) + 1
        seen[name] = cache["serial"], token
    return dict(version=seen[name][0], sha256=token[-1], size=token[1][2])


def _publish(root, path, token, content, deadline):
    """Serialize this adapter's writes; the trial host provides a private single-writer directory."""
    _time(deadline)
    fd, label = tempfile.mkstemp(dir=path.parent, prefix=".edit-")
    staging = Path(label)
    published = False
    created = os.fstat(fd)
    try:
        with os.fdopen(fd, "wb") as output:
            _require(os.path.samestat(created, _inspect(root, staging)), "changed")
            output.write(content)
            output.flush()
            if os.name != "nt":
                os.fchmod(fd, token[1][-1] & 0o777)
            os.fsync(fd)
        staged = _load(root, staging, deadline, keep=False)[1]
        _require(staged[-1] == sha256(content).hexdigest() and
                 staged[1][:2] == (created.st_dev, created.st_ino), "changed")
        # Re-read the complete file immediately before publishing to catch stale edits
        # and same-name replacements even if size and modification time are unchanged.
        _require(_load(root, path, deadline, keep=False)[1] == token, "stale_version")
        _require(_stamp(_inspect(root, staging)) == staged[1], "changed")
        _require(_stamp(_inspect(root, path)) == token[1], "stale_version")
        _time(deadline)
        os.replace(staging, path)
        published = True
        return staged
    finally:
        if not published:
            try:
                if os.path.samestat(created, _inspect(root, staging)):
                    staging.unlink()
            except FileNotFoundError:
                pass


def _edit(root, path, raw, token, old, new, deadline):
    _require(b"\0" not in new, "not_text")
    _require(old != new, "no_change")
    start = raw.find(old)
    _require(start != -1, "not_found")
    _require(raw.find(old, start + 1) == -1, "ambiguous")
    end = start + len(old)
    updated = raw[:start] + new + raw[end:]
    data = dict(before=token[-1], line=raw.count(b"\n", 0, start) + 1,
                start=start, end=end, new_end=start + len(new))
    return data, _publish(root, path, token, updated, deadline)


def _run(action, args, case, state):
    deadline = state.get("deadline_ns")
    _require(type(deadline) is int, "invalid_deadline")
    _time(deadline)
    schema = definitions("", case)
    _require(type(action) is str and action in schema, "invalid_action")
    properties = schema[action]["params"]
    _require(type(args) is dict and args.keys() == properties.keys(), "invalid_arguments")
    for field, rule in properties.items():
        value = args[field]
        if rule["type"] == "string":
            _require(type(value) is str and len(value) >= rule["minLength"], "invalid_arguments")
            value.encode("utf-8")
        else:
            _require(type(value) is int and value >= rule["minimum"], "invalid_arguments")

    root, names, writable = _scope(case)
    if action == "files":
        return _files(names, writable, args["offset"])
    name = args["path"]
    _require(name in (writable if action == "edit" else names), "not_allowed")
    path = root / name
    raw, token = _load(root, path, deadline)
    _require(b"\0" not in raw, "not_text")
    raw.decode("utf-8")
    cache = state.setdefault("files", {})
    if action == "edit":
        _require(cache.get("seen", {}).get(name) == (args["version"], token), "stale_version")
        data, token = _edit(root, path, raw, token, args["old"].encode(), args["new"].encode(), deadline)
    else:
        offset = args["offset"]
        _require(offset <= len(raw) and (offset == len(raw) or raw[offset] & 0xc0 != 0x80), "invalid_offset")
        data = _read(raw, offset) if action == "read" else _find(raw, args["text"].encode(), offset)
        _time(deadline)
    return _record(cache, name, token) | data


def execute(action: str, args: dict, case: dict, state: dict) -> dict:
    try:
        with _LOCK:
            data = _run(action, args, case, state)
        result = dict(ok=True, code="ok", data=data)
        if action == "edit":
            result["counts"] = {"writes": 1}
        return result
    except _Reject as error:
        code = str(error)
    except UnicodeError:
        code = "not_text"
    except OSError:
        code = "file_unavailable"
    return dict(ok=False, code=code, data={})

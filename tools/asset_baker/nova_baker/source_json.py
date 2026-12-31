"""Strict UTF-8 source objects with half-open byte ranges for one revision.

Paths use decoded member names and zero-based array indices. Resolve stable
asset identities to a fresh path before editing. Schema checks and committing
the candidate to disk belong to the owning asset reader.
"""
from collections.abc import Mapping
from dataclasses import dataclass
from decimal import Decimal, InvalidOperation
import json
import re
from types import MappingProxyType

from .registry import MAX_FILE_BYTES

Path = tuple[str | int, ...]
Span = tuple[int, int]

# The byte ceiling alone permits millions of tiny values. Bound both the
# number of entries and the space for path references in deep, wide trees.
# Count the root as one value at container depth 1, with zero path elements.
MAX_DEPTH = 256
MAX_VALUES = 524_288
MAX_PATH_ELEMENTS = 4_194_304

_SPACE = re.compile(rb"[ \t\n\r]*")
_STRING_SPECIAL = re.compile(rb'["\\\x00-\x1f]')
_SURROGATE = re.compile(r"[\ud800-\udfff]")
_ATOM = re.compile(
    rb"(?:true|false|null|-?(?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)"
    rb"(?=[ \t\n\r,\]}]|\Z)"
)
_LITERALS = {b"true": True, b"false": False, b"null": None}


class SourceError(ValueError):
    def __init__(self, code: str, path: Path, offset: int):
        self.code, self.path, self.offset = code, path, offset
        super().__init__(f"{code} at byte {offset}")


@dataclass(frozen=True)
class Document:
    raw: bytes
    value: dict
    spans: Mapping[Path, Span]
    key_spans: Mapping[Path, Span]

    def replace(self, path: Path, raw_value: bytes) -> "Document":
        """Return a reindexed candidate with exactly one existing value changed."""
        # True, 1 and 1.0 compare equal in Python but only 1 is an array index.
        if (type(path) is not tuple or any(type(part) not in (str, int) for part in path)
                or path not in self.spans):
            raise SourceError("invalid_path", path, 0)
        start, end = self.spans[path]
        if not isinstance(raw_value, bytes) or not raw_value:
            raise SourceError("invalid_replacement", path, start)
        if len(self.raw) - (end - start) + len(raw_value) > MAX_FILE_BYTES:
            raise SourceError("source_too_large", path, start)
        source = memoryview(self.raw)
        try:
            candidate = parse(b"".join((source[:start], raw_value, source[end:])))
        except SourceError as exc:
            raise SourceError("invalid_replacement", path, exc.offset) from exc
        # A valid resulting document alone would also admit injected siblings
        # such as '0, "other": 1'. Require the exact extent of one JSON value.
        if candidate.spans.get(path) != (start, start + len(raw_value)):
            raise SourceError("invalid_replacement", path, start)
        return candidate


class _Reader:
    def __init__(self, raw: bytes):
        self.raw = raw
        self.pos = 0
        self.spans = {}
        self.key_spans = {}
        self.values = 0
        self.path_elements = 0

    def space(self):
        self.pos = _SPACE.match(self.raw, self.pos).end()

    def take(self, char):
        if not self.raw.startswith(char, self.pos):
            return False
        self.pos += 1
        return True

    def string(self, path):
        start = self.pos
        if not self.take(b'"'):
            raise SourceError("invalid_json", path, start)
        # Locate the closing quote in bytes. Delegate escape validation and
        # surrogate pair decoding to the standard string decoder.
        while True:
            special = _STRING_SPECIAL.search(self.raw, self.pos)
            if special is None:
                raise SourceError("invalid_json", path, len(self.raw))
            self.pos = special.end()
            if special[0] == b'"':
                break
            if special[0] != b"\\":
                raise SourceError("invalid_json", path, special.start())
            self.pos += 1
        try:
            text = self.raw[start:self.pos].decode("utf-8")
            decoded = json.loads(text)
        except UnicodeDecodeError as exc:
            raise SourceError("invalid_json", path, start + exc.start) from exc
        except json.JSONDecodeError as exc:
            offset = start + len(text[:exc.pos].encode("utf-8"))
            raise SourceError("invalid_json", path, offset) from exc
        if _SURROGATE.search(decoded):
            raise SourceError("invalid_json", path, start)
        return decoded

    def atom(self, path):
        token = _ATOM.match(self.raw, self.pos)
        if token is None:
            raise SourceError("invalid_json", path, self.pos)
        self.pos = token.end()
        raw = token[0]
        if raw in _LITERALS:
            return _LITERALS[raw]
        try:
            if b"." not in raw and b"e" not in raw and b"E" not in raw:
                return int(raw)
            number = Decimal(raw.decode("ascii"))
            if number.is_finite():
                return number
        except (ValueError, InvalidOperation) as exc:
            raise SourceError("invalid_json", path, token.start()) from exc
        raise SourceError("invalid_json", path, token.start())

    def object(self, path):
        result = {}
        self.space()
        if self.take(b"}"):
            return result
        while True:
            start = self.pos
            key = self.string(path)
            child = path + (key,)
            if key in result:
                raise SourceError("duplicate_key", child, start)
            self.key_spans[child] = (start, self.pos)
            self.space()
            if not self.take(b":"):
                raise SourceError("invalid_json", child, self.pos)
            result[key] = self.value(child)
            self.space()
            if self.take(b"}"):
                return result
            if not self.take(b","):
                raise SourceError("invalid_json", child, self.pos)
            self.space()

    def array(self, path):
        result = []
        self.space()
        if self.take(b"]"):
            return result
        while True:
            child = path + (len(result),)
            result.append(self.value(child))
            self.space()
            if self.take(b"]"):
                return result
            if not self.take(b","):
                raise SourceError("invalid_json", child, self.pos)

    def value(self, path):
        self.space()
        start = self.pos
        self.values += 1
        self.path_elements += len(path)
        if self.values > MAX_VALUES or self.path_elements > MAX_PATH_ELEMENTS:
            raise SourceError("index_limit", path, start)
        if self.raw.startswith((b"{", b"["), start) and len(path) >= MAX_DEPTH:
            raise SourceError("depth_limit", path, start)
        if self.take(b"{"):
            result = self.object(path)
        elif self.take(b"["):
            result = self.array(path)
        elif self.raw.startswith(b'"', start):
            result = self.string(path)
        else:
            result = self.atom(path)
        self.spans[path] = (start, self.pos)
        return result


def parse(raw: bytes) -> Document:
    """Parse an object without rewriting source text or rounding decimals."""
    if not isinstance(raw, bytes):
        raise SourceError("invalid_json", (), 0)
    if len(raw) > MAX_FILE_BYTES:
        raise SourceError("source_too_large", (), 0)
    reader = _Reader(raw)
    value = reader.value(())
    reader.space()
    if reader.pos != len(raw):
        raise SourceError("invalid_json", (), reader.pos)
    if not isinstance(value, dict):
        raise SourceError("expected_object", (), reader.spans[()][0])
    return Document(raw, value, MappingProxyType(reader.spans), MappingProxyType(reader.key_spans))

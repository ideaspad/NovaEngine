"""File protocol shared by the local development viewport and command line.

Session identity follows the protocol 2 managed host. A capture describes
one revision and cannot grant control, change project permissions or dispatch
a command. The project reader verifies the four version pins separately.
"""
from decimal import Decimal, InvalidOperation
from hashlib import sha256
import json
from pathlib import Path
import re
import stat

from nova_observe import decode


SCHEMA = "nova.session.v1"
IDENTITY = ("session", "runtimeId", "generation", "mountGeneration")
VERSIONS = ("sdkId", "buildId", "contentRevision", "sourceRevision")
MAX_OBSERVATION = 8 << 20
MAX_REQUEST = 1 << 20
MAX_EVENTS = 8 << 20
MAX_U64 = (1 << 64) - 1


class ProtocolError(ValueError):
    def __init__(self, code, path=""):
        self.code, self.path = code, str(path)
        super().__init__(f"{code} at {self.path}" if self.path else code)


def require(condition, code, path=""):
    if not condition:
        raise ProtocolError(code, path)


def digest(value):
    return type(value) is str and re.fullmatch("[0-9a-f]{64}", value) is not None


def _exact_number(token):
    # S3 sends numeric values through the managed host's JSON number model.
    # Reject values which would silently round before reaching the planner.
    value = float(token)
    require(Decimal(token) == Decimal(str(value)), "lossy_request_number")
    return value


def read_json(path, *, pin=None, limit=MAX_OBSERVATION, exact=False):
    """Read one bounded UTF-8 object and return its exact on-disk SHA-256."""
    path = Path(path).absolute()
    require(not path.drive.startswith(("\\", "/")), "invalid_path", path)
    for part in (*reversed(path.parents), path):
        info = part.lstat()
        require(not stat.S_ISLNK(info.st_mode) and not (
            getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT),
            "unsafe_link", part)
    require(stat.S_ISREG(info.st_mode), "invalid_path", path)
    require(0 < info.st_size <= limit, "invalid_size", path)
    with path.open("rb") as stream:
        raw = stream.read(limit + 1)
    require(len(raw) == info.st_size, "input_changed", path)
    actual = sha256(raw).hexdigest()
    require(pin is None or pin == actual, "pin_mismatch", path)
    try:
        data = decode(raw)
        if exact:
            json.loads(raw, parse_float=_exact_number)
        return data, actual
    except ProtocolError:
        raise
    except (ValueError, RecursionError, InvalidOperation) as exc:
        raise ProtocolError("invalid_json", path) from exc


def _positive(value):
    return type(value) is int and 0 < value <= MAX_U64


def validate_observation(obs):
    """Check the envelope. Field layers and point selection have separate owners."""
    require(type(obs) is dict and obs.get("schema") == SCHEMA, "invalid_schema", "schema")
    for key in (*IDENTITY, *VERSIONS, "host", "instances", "frames"):
        require(key in obs, "missing_field", key)
    for key in ("grant", "permissions", "approved", "approve", "control", "writeSource"):
        require(key not in obs, "unexpected_authority", key)
    for key in ("sdkId", "buildId"):
        require(obs[key] is None or digest(obs[key]), "invalid_version", key)
    require((obs["sdkId"] is None) == (obs["buildId"] is None), "invalid_version", "buildId")
    for key in ("contentRevision", "sourceRevision"):
        require(digest(obs[key]), "invalid_version", key)
    session = obs["session"]
    require(type(session) is str and re.fullmatch(
        r"[0-9a-f]{32}|[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}", session)
        and session.replace("-", "") != "0" * 32, "invalid_session", "session")
    for key in IDENTITY[1:]:
        require(_positive(obs[key]), "invalid_session", key)

    host = obs["host"]
    require(type(host) is dict and host.get("kind") == "managed", "invalid_host", "host.kind")
    name = host.get("assembly")
    require(type(name) is str and name.isprintable() and name.casefold().endswith(".dll")
            and 4 < len(name) <= 255 and not any(c in name for c in '/\\:*?"<>|'),
            "invalid_host", "host.assembly")
    require(digest(host.get("sha256")), "invalid_host", "host.sha256")
    require(host.get("presentation", "unknown") in ("cpu", "device", "unknown"),
            "invalid_host", "host.presentation")
    require(type(obs.get("instancesComplete", False)) is bool, "invalid_instances", "instancesComplete")
    for key, limit in (("instances", 4096), ("frames", 64)):
        rows = obs[key]
        require(type(rows) is list and len(rows) <= limit and all(type(r) is dict for r in rows),
                "invalid_collection", key)
    for i, frame in enumerate(obs["frames"]):
        for key in ("submitted", "presented"):
            require(type(frame.get(key)) is bool, "invalid_receipt", f"frames[{i}].{key}")
        if frame["presented"]:
            require(frame["submitted"] and _positive(frame.get("frame"))
                    and _positive(frame.get("submission")) and type(frame.get("viewport")) is str
                    and frame["viewport"].strip(), "invalid_receipt", f"frames[{i}]")
    return obs


def mode(observation):
    if observation is None:
        return "offline"
    frames = validate_observation(observation)["frames"]
    return "presented" if any(frame["presented"] for frame in frames) else "headless"

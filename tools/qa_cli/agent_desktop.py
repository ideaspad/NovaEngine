"""Read a signed Windows development installation without loading its code.

Only a caller-supplied digest of the original manifest binds the local
signer's public key to a release. Disk-only discovery is still possible
without that digest, but never certifies a running host or its outcomes.
"""
from __future__ import annotations

from base64 import b64decode
import ctypes as c
from hashlib import file_digest, sha256
import os
import re
import stat

from agent_protocol import digest, read_json, require
from nova_observe import decode


HOST = "Nova.Desktop.dll"
MODULE = "Game.Business.dll"
_MODULE_DIR = "business"
_STAGED = re.compile(r"\.nova-edit-[0-9a-f]{64}")
_RECEIPT = re.compile(r"intent\.json|result\.json|payload-(0|[1-9][0-9]{0,3})")
_CLIENT = frozenset(("Nova.Language.dll", "Nova.Assets.dll", "Nova.Scene.dll", "Nova.SceneAssets.dll",
                     "Game.Types.dll", "Game.Factory.dll", "SceneClient.dll"))
_CLIENT_METADATA = {"SceneClient.deps.json", "SceneClient.runtimeconfig.json"}
_PRESENTATION = {"Nova.Ui.dll", "Nova.Effects.dll", "Nova.Composition.dll"}


def _signature(raw, signature, trust):
    """Verify the producer's P-256 / SHA-256 P1363 signature with the Windows provider."""
    require(os.name == "nt", "desktop_platform")
    require(type(trust) is str and 0 < len(trust) <= 512, "manifest_issuer")
    key = b64decode(trust, validate=True)
    require(key and len(signature) == 64, "manifest_signature")
    # Decode the SPKI and import the *public* key using stock system providers.
    # No executable or shared library is resolved relative to the project.
    crypt = c.WinDLL("crypt32.dll", winmode=0x800)
    bcrypt = c.WinDLL("bcrypt.dll", winmode=0x800)
    ptr, dword = c.c_void_p, c.c_uint32
    unpack = crypt.CryptDecodeObjectEx
    unpack.argtypes = (dword, ptr, ptr, dword, dword, ptr, ptr, c.POINTER(dword))
    load = crypt.CryptImportPublicKeyInfoEx2
    load.argtypes = (dword, ptr, dword, ptr, c.POINTER(ptr))
    check = bcrypt.BCryptVerifySignature
    check.argtypes = (ptr, ptr, ptr, dword, ptr, dword, dword)
    release = bcrypt.BCryptDestroyKey
    release.argtypes = (ptr,)
    size = dword()
    # X509_ASN_ENCODING, X509_PUBLIC_KEY_INFO.
    args = (1, 8, key, len(key), 0, None)
    require(unpack(*args, None, c.byref(size)) and 0 < size.value <= 4096, "manifest_issuer")
    data = c.create_string_buffer(size.value)
    require(unpack(*args, data, c.byref(size)), "manifest_issuer")
    handle = ptr()
    require(load(1, data, 0, None, c.byref(handle)), "manifest_issuer")
    try:
        message = sha256(raw).digest()
        require(check(handle, None, message, len(message), signature, len(signature), 0) == 0,
                "manifest_signature")
    finally:
        release(handle)


def _plain(path):
    info = path.lstat()
    require(not stat.S_ISLNK(info.st_mode) and not (
        getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT), "unsafe_link", path)
    if stat.S_ISDIR(info.st_mode):
        return True
    require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1, "unsafe_link", path)
    return False


def _read(path, limit):
    require(not _plain(path), "desktop_file", path)
    with path.open("rb") as stream:
        raw = stream.read(limit + 1)
    require(0 < len(raw) <= limit, "invalid_size", path)
    return raw


def _mutable(name):
    return (name == "project/assets.ids.json" or
            name.startswith("project/Assets/") and name.endswith(".json") or
            name.startswith("art/") and name.count("/") == 1 and name.endswith(".png"))


def _inventory(root, expected):
    """Walk the fixed sibling installation. Manifest entries never supply read paths."""
    require(type(expected) is dict and 0 < len(expected) <= 8192, "desktop_inventory")
    pending, actual = [root], {}
    while pending:
        directory = pending.pop()
        require(len(directory.relative_to(root).parts) < 24, "directory_depth", directory)
        for path in directory.iterdir():
            folder = _plain(path)
            name = path.relative_to(root).as_posix()
            if directory == root and name.casefold().startswith(".nova-edit-"):
                # Cold start reserves the whole prefix, even for empty folders.
                require(folder and _STAGED.fullmatch(name), "invalid_edit_log", path)
                for row in path.iterdir():
                    require(not _plain(row) and _RECEIPT.fullmatch(row.name), "invalid_edit_log", row)
                continue
            if folder:
                if name != _MODULE_DIR:
                    pending.append(path)
                continue
            require(name in expected and digest(expected[name]) and path.name.casefold() != MODULE.casefold(),
                    "desktop_inventory", name)
            with path.open("rb") as stream:
                value = file_digest(stream, "sha256").hexdigest()
            require(value == expected[name] or _mutable(name), "desktop_file_mismatch", name)
            actual[name] = value
    require(actual.keys() == expected.keys(), "desktop_inventory", min(expected.keys() - actual.keys(), default=""))
    return actual


def _manifest(root, pin):
    directory = root / _MODULE_DIR
    require(_plain(directory) and {p.name for p in directory.iterdir()} ==
            {"manifest.json", "manifest.sig", MODULE}, "business_inventory")
    raw = _read(directory / "manifest.json", 2 << 20)
    found = sha256(raw).hexdigest()
    require(pin is None or found == pin, "pin_mismatch", "business/manifest.json")
    doc = decode(raw)
    require(doc.keys() == {"schema", "version", "entry", "moduleSha256", "baselineSha256", "baseline"} and
            doc["schema"] == "nova.business.v1" and doc["entry"] == "Project.Game" and
            type(doc["version"]) is str and re.fullmatch("[a-zA-Z0-9]{1,64}", doc["version"]),
            "manifest_format")
    require(doc["version"] == "A", "baseline_version")
    baseline = doc["baseline"]
    require(type(baseline) is dict and baseline.keys() ==
            {"application", "profile", "target", "runtime", "backend", "sdk", "trust", "files"} and
            baseline["profile"] == "preview" and baseline["target"] == "win-x64" and
            baseline["backend"] == "CoreCLR" and digest(baseline["sdk"]), "desktop_profile")
    _signature(raw, _read(directory / "manifest.sig", 64), baseline["trust"])
    # BusinessFormat serializes the baseline as the final property. Hash the
    # wire bytes, preserving System.Text.Json's escapes and declaration order.
    baseline_raw = raw.partition(b',"baseline":')[2][:-1]
    require(sha256(baseline_raw).hexdigest() == doc["baselineSha256"] and
            decode(baseline_raw) == baseline, "baseline_mismatch")
    module = _read(directory / MODULE, 16 << 20)
    require(sha256(module).hexdigest() == doc["moduleSha256"], "module_mismatch", MODULE)
    return doc, found


def describe(snap, index, manifest_pin):
    """Pair the local source snapshot with exactly one installed preview build."""
    root = snap.root.parent
    require(snap.root.name == "project" and not root.drive.startswith(("\\", "/")), "desktop_project")
    for part in (*reversed(root.parents), root):
        require(_plain(part), "desktop_project", part)
    doc, pin = _manifest(root, manifest_pin)
    baseline = doc["baseline"]
    inventory = _inventory(root, baseline["files"])
    require({HOST, "application.json", "authoring.json"} | _CLIENT | _PRESENTATION <= inventory.keys(),
            "desktop_inventory")
    app, _ = read_json(root / "application.json", pin=inventory["application.json"])
    session, source = read_json(root / "authoring.json", pin=inventory["authoring.json"])
    require(app.get("profile") == "preview" and app.get("project") == baseline["application"] ==
            index["namespace"] == session.get("namespace") and app.get("content") == "project" and
            app.get("contentPin") is None and app.get("buildId") is None and
            app.get("art") == "art" and app.get("sdkId") == baseline["sdk"] and
            app.get("authoringPin") == source, "desktop_session")
    require(session.get("schema") == "nova.scene.client.v1" and session.get("profile") == "preview" and
            session.get("digest") == index["declarations"]["sha256"] and
            index["declarations"]["path"] == "types.json" and
            all(digest(session.get(k)) and session[k] != "0" * 64 for k in ("installPin", "buildPin")),
            "session_mismatch", "authoring.json")
    files = session.get("files")
    require(type(files) is dict and files.keys() == {"client", "code"} and
            type(files["client"]) is dict and files["client"].keys() == _CLIENT | _CLIENT_METADATA and
            all(digest(p) for p in files["client"].values()) and
            all(inventory[name] == files["client"][name] for name in _CLIENT) and
            files["code"] and files["code"] == {name.removeprefix("project/Types/"): p
                                                for name, p in inventory.items() if name.startswith("project/Types/")},
            "session_mismatch", "client")
    for name, raw in snap.files.items():
        require(inventory.get("project/" + name) == sha256(raw).hexdigest(), "source_changed", name)
    slots = app.get("slots")
    require(type(slots) is list and len(slots) == 16 and
            all(type(name) is str and name.endswith(".png") and "/" not in name for name in slots) and
            len(set(slots)) == 16 and {"art/" + n for n in slots} ==
            {name for name in inventory if name.startswith("art/")}, "image_slots")
    host = dict(kind="managed", presentation="device", assembly=HOST, sha256=inventory[HOST],
                moduleSha256=doc["moduleSha256"], manifestSha256=pin, baselineSha256=doc["baselineSha256"],
                imagePins=[inventory["art/" + name] for name in slots])
    desktop = dict(host=host, version=doc["version"], application=baseline["application"],
                   manifestPinned=manifest_pin is not None, authoringId=session["installPin"],
                   sourceIdentity="ntfs" if snap.digest else "unavailable")
    return dict(sessionPin=source, sdkId=baseline["sdk"], buildId=pin, desktop=desktop,
                client={k: v for k, v in inventory.items() if "/" not in k and k.endswith(".dll")})

"""Plan a project with the installed registration and schema tools, then publish its content."""
from contextlib import contextmanager
from decimal import Decimal
from importlib.util import module_from_spec, spec_from_file_location
import json
import os
from pathlib import Path
import re
import stat
from tempfile import TemporaryDirectory
from uuid import uuid4

# Pin importer bytes before loading the catalog. Waiting until the first build
# could attribute an already loaded implementation to a newly installed one.
from nova_baker.library_cache import ImportCache
from nova_baker.library_catalog import read_catalog, write_catalog
from nova_baker.library_diagnostics import explain_error

from nova_baker.library_graph import build_import_graph
from nova_baker.library_groups import resolve_groups
from nova_baker.library_impact import changes
from nova_baker.library_provenance import source_map
from nova_baker.library_types import check_resources
from nova_baker.registry import (CookError, MAX_FILE_BYTES, MAX_MANIFEST_BYTES, _read_bounded,
                                 canonical, digest, document)
from nova_baker.source_index import _check_path, _scan_for_import as scan_project


_PROJECT = "nova.project.json"
_TARGETS = ("windows", "web", "android", "ios")
_MODULES = (
    {"name": "RuntimeCore"},
    {"name": "Resources", "public": ["RuntimeCore"]},
    {"name": "Scene", "public": ["RuntimeCore"]},
    {"name": "Renderer2D", "public": ["RuntimeCore"]},
)
_TOOLS = ("share/NovaModules/generate.py", "share/NovaMetadata/library_metadata.py")


def _resource_types():
    # V05 declares these two resource types separately from project component types.
    return {
        "Texture": {"typeGuid": "b500000000000001", "module": "Resources", "fields": {}},
        "Prefab": {"typeGuid": "b500000000000002", "module": "Scene", "fields": {
            "image": {"stableFieldId": "1", "target": "Texture", "requireLocal": True},
            "prefab": {"stableFieldId": "2", "target": "Prefab", "requireLocal": False},
        }},
    }


def _require(condition, field, code="invalid_project", **details):
    if not condition:
        raise CookError(code, path=_PROJECT, field=field, **details)


def _read(root, name, limit=MAX_MANIFEST_BYTES):
    path = _check_path(root, name)
    if not path.is_file():
        raise CookError("missing_input", path=name)
    return _read_bounded(path, limit, limit, "input_limit", name)


def _application(project, target):
    _require(target in _TARGETS, "target", "unsupported_target", target=target)
    allowed = {"application", "host", "modules", "assetRoots", "identityFiles", "namespace",
               "groups", "collections", "metadata"}
    for name in project.get("collections", {}):
        # A logical collection name also appears in field locations in the
        # exported graph. It must not be a local filename or an array selector.
        _require(not re.search(r"[\x00-\x1f\[\]\\]|^[A-Za-z]:/|^/", name)
                 and not set(name.split("/")) & {"", ".", ".."}, "collections", "invalid_collection")
    for field in sorted(project.keys() - allowed):
        raise CookError("unknown_project_field", path=_PROJECT, field=field)
    app = project.get("application")
    _require(isinstance(app, dict) and {"language", "entry"} <= app.keys()
             <= {"language", "entry", "sources"}, "application")
    _require(app["language"] == "C++", "application.language", "unsupported_language",
             target=target, language=app["language"])
    _require(isinstance(app["entry"], str) and app["entry"].endswith((".cpp", ".cc", ".cxx")),
             "application.entry")
    sources = app.get("sources", [])
    _require(isinstance(sources, list), "application.sources")
    seen = {app["entry"].casefold(): app["entry"]}
    for i, path in enumerate(sources):
        field = f"application.sources[{i}]"
        _require(isinstance(path, str) and path.endswith(
            (".cpp", ".cc", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".inl", ".inc")), field)
        folded = path.casefold()
        if folded in seen:
            raise CookError("duplicate_path", path=_PROJECT, field=field, paths=[seen[folded], path])
        seen[folded] = path
    _require(project.get("host") in ("default", "custom"), "host")
    modules = project.get("modules")
    _require(isinstance(modules, list) and all(isinstance(m, str) for m in modules), "modules")
    _require("RuntimeCore" in modules, "modules", "missing_module", module="RuntimeCore")
    _require(len(set(modules)) == len(modules), "modules", "duplicate_module")
    return dict(app, sources=sorted(sources)) if sources else {"language": app["language"], "entry": app["entry"]}


def _snapshot_tools(tools, snapshot):
    # Bind both imports and their identities to exactly the same bytes. The new
    # tree also cannot reuse timestamp-based bytecode from an earlier SDK.
    checksums = {}
    for name in _TOOLS:
        if not _check_path(tools, name).is_file():
            raise CookError("missing_tool", path=name)
        raw = _read(tools, name)
        checksums[name] = digest(raw)
        path = snapshot / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(raw)
    return checksums


def _load_tools(tools):
    spec = spec_from_file_location("nova_library_metadata", tools / _TOOLS[1])
    metadata = module_from_spec(spec)
    spec.loader.exec_module(metadata)
    return metadata


def _check_providers(index, schema, selected):
    """Locate a missing provider at its actual use even if the SDK lists other references."""
    candidates = {}
    provided = set()
    for item in schema.get("types", []):
        if isinstance(item, dict) and isinstance(item.get("guid"), str):
            provider = item.get("provider")
            if not isinstance(provider, str):
                continue
            guid = item["guid"].lower()
            if provider in selected:
                provided.add(guid)
            else:
                candidates.setdefault(guid, set()).add(provider)
    # A project can contain alternative implementations for the same GUID.
    # Only report a missing provider when no selected implementation exists.
    # The registration generator is authoritative for duplicate selections.
    declared = {guid: sorted(names) for guid, names in candidates.items() if guid not in provided}
    if not declared:
        return
    for source, asset in index.assets.items():
        if asset.kind != "Prefab":
            continue
        for i, node in enumerate(asset.metadata.get("nodes", [])):
            components = node.get("components", [])
            if not isinstance(components, list):
                continue
            for j, component in enumerate(components):
                guid = component.get("typeGuid") if isinstance(component, dict) else None
                if isinstance(guid, str) and guid in declared:
                    raise CookError("missing_provider", path=asset.path, source=source,
                                    field=f"nodes[{i}].components[{j}].typeGuid",
                                    typeGuid=guid, guids=[source],
                                    **({"provider": declared[guid][0]} if len(declared[guid]) == 1
                                       else {"providers": declared[guid]}))


def _source_limit(value):
    """Canonical decimal spelling of an already validated finite float32 bound."""
    if not value:
        return "0"
    text = format(value, "f") if isinstance(value, Decimal) else str(value)
    return text.rstrip("0").rstrip(".") if "." in text else text


def _generate(root, index, project, target, tools, metadata, extra):
    def load(name):
        raw = _read(root, name)
        extra[name] = digest(raw)
        return json.loads(raw.decode("utf-8"), object_pairs_hook=metadata.unique_object,
                          parse_float=Decimal, parse_constant=metadata.reject_constant)

    schema = {"schema": 1, "version": 1, "definitions": [], "types": []}
    history, references = {"types": []}, []
    if "metadata" in project:
        names = project["metadata"]
        _require(isinstance(names, dict) and {"project", "history"} <= names.keys()
                 <= {"project", "history", "references"}, "metadata")
        schema = load(names["project"])
        history = load(names["history"])
        if "references" in names:
            references = load(names["references"])
        _require(isinstance(schema, dict) and isinstance(schema.get("definitions"), list)
                 and isinstance(schema.get("types"), list), "metadata.project")

    # The game project owns module selection. Importing a declaration must never
    # silently enable its provider or overwrite a built-in definition.
    definitions = list(_MODULES)
    seen = set()
    for definition in schema["definitions"]:
        if isinstance(definition, dict) and isinstance(definition.get("name"), str):
            _require(definition["name"] not in seen, "metadata.project.definitions",
                     "duplicate_module", module=definition["name"])
            seen.add(definition["name"])
        if definition not in _MODULES:
            definitions.append(definition)
    selected = {**schema, "modules": project["modules"], "definitions": definitions}
    if schema["types"]:
        registry = metadata.registration_module(tools / _TOOLS[0])
        plan = registry.resolve(selected, selected["modules"], "tool", target)
        _check_providers(index, schema, set(plan["modules"]))
    files = metadata.generate(selected, history, references, target, False, _PROJECT, tools / _TOOLS[0])
    public = json.loads(files["description.json"])
    descriptions = {"resourceTypes": _resource_types(), "types": {t["guid"]: t for t in public["types"]}}
    # The SDK describes rounded binary32 limits. Check source values against
    # the original decimal bounds too, using only the selected provider.
    for declaration in schema["types"]:
        guid = declaration.get("guid")
        desc = descriptions["types"].get(guid.lower()) if isinstance(guid, str) else None
        if not desc or desc["provider"] != declaration["provider"]:
            continue
        fields = {field["id"]: field for field in declaration["fields"]}
        for field in desc["fields"]:
            if field["type"] == "float32":
                bounds = fields[field["id"]]["range"]
                field["sourceRange"] = [_source_limit(v) for v in bounds]
    return files, descriptions


def _fingerprint(root, paths):
    return {name: digest(_read(root, name, MAX_FILE_BYTES)) for name in paths}


def _plan(root, target, tools, index, roots, profile, abi):
    project = index.project
    app = _application(project, target)
    _require(profile in ("development", "shipping"), "profile", "unsupported_profile")
    _require(type(abi) is int and 0 < abi < 2**32, "abi", "invalid_abi")
    entry = app["entry"]
    sources = [entry, *app.get("sources", [])]
    extra = {}
    for path in sources:
        try:
            extra[path] = digest(_read(root, path, MAX_FILE_BYTES))
        except CookError as error:
            field = ("application.entry" if path == entry else
                     f"application.sources[{project['application']['sources'].index(path)}]")
            raise CookError(**dict(error.diagnostic, field=field)) from error
    try:
        with TemporaryDirectory(prefix="nova-schema-") as temp:
            snapshot = Path(temp)
            generators = _snapshot_tools(tools, snapshot)
            metadata = _load_tools(snapshot)
            files, descriptions = _generate(root, index, project, target, snapshot, metadata, extra)
        if generators != _fingerprint(tools, _TOOLS):
            raise CookError("source_changed", path="tools")
    except CookError:
        raise
    except (ValueError, ArithmeticError, RecursionError, ImportError, SyntaxError, AttributeError,
            TypeError, KeyError) as error:
        raise CookError("metadata_error", path=_PROJECT, field="metadata" if "metadata" in project
                        else "modules", reason=str(error)) from error
    tool = json.loads(files["tool/plan.json"])
    game = json.loads(files["game/plan.json"])
    # The generated plans contain logical source names. Every selected file
    # must exist in this project and remain unchanged through publication.
    game_sources = _fingerprint(root, game["sources"])
    tool_sources = _fingerprint(root, tool["sources"])
    for name, source_hash in (*game_sources.items(), *tool_sources.items()):
        if extra.setdefault(name, source_hash) != source_hash:
            raise CookError("source_changed", path=name)
    normalized = {}
    edges = check_resources(index, tool, descriptions, float32=metadata.float32, normalized=normalized)
    graph = build_import_graph(index, roots, edges)
    compatibility = digest(canonical({"format": 1, "target": target, "profile": profile, "abi": abi,
                                      "description": descriptions,
                                      "schema": json.loads(files["description.json"])["version"]}))
    # A migration report can change when an old reference is moved without
    # changing any executable code. Never use the whole generator manifest for
    # the application identity. The tool plan instead affects import reuse.
    generated = json.loads(files["manifest.json"])["generated"]
    game_outputs = {k: v for k, v in generated.items()
                    if k == "description.json" or k.startswith(("game/", "include/"))}
    code = {"target": target, "application": app, "source": extra[entry], "host": project["host"],
            "plan": game, "compatibility": compatibility, "generators": generators,
            "generated": game_outputs}
    if game_sources:
        code["moduleSources"] = game_sources
    if len(sources) > 1:
        code["applicationSources"] = {name: extra[name] for name in sources[1:]}
    importer_inputs = {**generators, **{"project/" + k: v for k, v in tool_sources.items()},
                       **{k: v for k, v in generated.items() if k.startswith("tool/")}}
    return {"index": index, "sources": sources, "graph": graph, "toolPlan": tool, "gamePlan": game,
            "descriptions": descriptions, "compatibility": compatibility, "normalized": normalized,
            "profile": profile, "abi": abi, "target": target,
            "buildId": digest(canonical(code)), "generators": generators,
            "importerInputs": importer_inputs, "extra": extra}


def plan_project(root, *, target, tools, profile="development", abi=1):
    """Validate without writing the project or requiring a matching platform runtime."""
    root, tools = Path(root).resolve(), Path(tools).resolve()
    index = roots = None
    try:
        index = scan_project(root)
        roots = resolve_groups(index)
        return _plan(root, target, tools, index, roots, profile, abi)
    except CookError as error:
        enriched = explain_error(root, error, index=index, roots=roots)
        if enriched is error:
            raise
        raise enriched from error
    except OSError as error:
        raise CookError("project_io", path=error.filename, reason=str(error)) from error


def _stamp(path):
    value = path.stat()
    return value.st_ino, value.st_size, value.st_mtime_ns, value.st_ctime_ns


def _input_stamps(root, plan, tools):
    # The full scan verifies content and membership. Also check writes to files
    # already visited while that scan and the final catalog read were in flight.
    sources = {root / name for name in plan["index"].inputs}
    sources.update(root / name for name in plan["extra"])
    sources.update(tools / name for name in plan["generators"])
    # A new child only changes its immediate parent. That parent may have
    # been empty, so it cannot be inferred from the known file paths.
    sources.update(root / name for name in plan["index"].directories)
    sources.update(path.parent for path in tuple(sources))
    return {path: _stamp(path) for path in sources}


def _output_stamps(directory, catalog, profile):
    # A candidate is private until current.json selects it. Watch membership as
    # well as individual files while we re-read the project and tools.
    expected = {"delivery.json", "catalog.json", *(group + ".pack" for group in catalog["packs"])}
    if profile == "development":
        expected.add("sources.json")
    if {p.name for p in directory.iterdir()} != expected:
        raise CookError("candidate_changed", path=directory.name)
    return _stamp(directory), {name: _stamp(_check_path(directory, name)) for name in expected}


def _current(out):
    path = _check_path(out, "current.json")
    return _read(out, "current.json") if path.exists() else None


@contextmanager
def _publication(out):
    """Protect only the compare-and-publish step. OS locks are released on process exit."""
    path = _check_path(out, ".publish.lock")
    with path.open("a+b") as handle:
        try:
            if os.name == "nt":
                import msvcrt
                handle.seek(0)
                msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as exc:
            raise CookError("output_busy", path=path.name) from exc
        yield


def _delivery(receipt, catalog):
    """Immutable, relocatable inputs for a reader. Exclude cache data and the local output path."""
    result = {k: receipt[k] for k in ("target", "profile", "abi", "buildId", "contentRevision", "compatibility")}
    result["schema"] = "nova.library.delivery.v1"
    result["linked"] = False
    result["catalog"] = {"file": "catalog.json", "sha256": receipt["contentRevision"]}
    result["packs"] = catalog["packs"]
    if "sourceMap" in receipt:
        result["sourceMap"] = receipt["sourceMap"]
    return result


def _write_file(path, data):
    raw = canonical(data)
    if len(raw) > MAX_MANIFEST_BYTES:
        raise CookError("manifest_limit", path=path.name, limit=MAX_MANIFEST_BYTES)
    path.write_bytes(raw)
    return {"file": path.name, "sha256": digest(raw)}


def _verify_delivery(directory, receipt, catalog, *, raw=None):
    path = "delivery.json"
    if raw is None:
        raw = _read(directory, path)
        if receipt.get("delivery") != {"file": path, "sha256": digest(raw)}:
            raise CookError("delivery_mismatch", path=path)
    if canonical(_delivery(receipt, catalog)) != raw:
        raise CookError("delivery_mismatch", path=path)
    if receipt["profile"] == "development":
        raw = _read(directory, "sources.json")
        if receipt.get("sourceMap") != {"file": "sources.json", "sha256": digest(raw)}:
            raise CookError("source_map_mismatch", path="sources.json")
        mapping = document(raw, "sources.json")
        if (mapping.get("buildId") != receipt["buildId"]
                or mapping.get("contentRevision") != receipt["contentRevision"]
                or mapping.get("groups") != catalog["graph"]["groups"]
                or not isinstance(mapping.get("assets"), dict)
                or mapping["assets"].keys() != catalog["assets"].keys()):
            raise CookError("source_map_mismatch", path="sources.json")
    elif "sourceMap" in receipt or (directory / "sources.json").exists():
        raise CookError("unexpected_source_map", path="sources.json")


def _verify_imports(receipt, catalog):
    imports = receipt.get("imports")
    keys = imports.get("keys") if isinstance(imports, dict) else None
    if (not isinstance(keys, dict) or set(imports) != {"keys", "hits", "misses", "repaired"}
            or keys.keys() != catalog["assets"].keys()
            or not all(isinstance(key, str) and re.fullmatch("[0-9a-f]{64}", key) for key in keys.values())
            or receipt.get("importDigest") != digest(canonical(imports))):
        raise CookError("invalid_receipt", path="current.json", field="imports")
    # A checksum alone does not establish that the report partitions this graph.
    groups = {}
    for name in ("hits", "misses", "repaired"):
        rows = imports[name]
        if not isinstance(rows, list) or not all(isinstance(guid, str) for guid in rows):
            raise CookError("invalid_receipt", path="current.json", field="imports." + name)
        groups[name] = set(rows)
        if rows != [guid for guid in catalog["graph"]["order"] if guid in groups[name]]:
            raise CookError("invalid_receipt", path="current.json", field="imports." + name)
    if (groups["hits"] & groups["misses"] or groups["hits"] | groups["misses"] != keys.keys()
            or not groups["repaired"] <= groups["misses"]):
        raise CookError("invalid_receipt", path="current.json", field="imports")


def _baseline(out, before):
    if before is None:
        return None
    try:
        previous = document(before, "current.json")
        _inspect(out, previous, False)
        return previous
    except (CookError, OSError):
        # A broken selection may be rebuilt. It cannot supply a comparison
        # baseline, authorize a cache hit or cause an in-place repair.
        return None


def _inside_delivery(path):
    # Also protect deliveries copied away from the publisher, which may have
    # arbitrary directory names and no current.json at their destination.
    for ancestor in (path, *path.parents):
        if ((ancestor / "delivery.json").is_file()
                or re.fullmatch("content-[0-9a-f]{32}", ancestor.name, flags=re.IGNORECASE)):
            return True
        # A relocated directory can have damaged or missing manifests. A pack
        # from another application with the same filename is not enough.
        for name in ("startup.pack", "onDemand.pack"):
            pack = ancestor / name
            if pack.is_file():
                if (ancestor / "catalog.json").is_file():
                    return True
                with pack.open("rb") as handle:
                    if handle.read(4) == b"NPK1":
                        return True
    return False


def _aliased(path):
    # resolve() would hide a Windows junction from ImportCache._path.
    try:
        value = path.lstat()
    except FileNotFoundError:
        return False
    return bool(stat.S_ISLNK(value.st_mode)
                or getattr(value, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)


def _selection_belongs_to_builder(out, before):
    try:
        if document(before, "current.json").get("schema") in ("nova.library.content.v1", "nova.library.content.v2"):
            return True
    except CookError:
        pass
    # Recover a damaged pointer only in an existing output. Failed first
    # publications can leave the lock file alone, which proves nothing.
    if (out / ".publish.lock").is_file():
        for directory in out.iterdir():
            if (re.fullmatch("content-[0-9a-f]{32}", directory.name) and not _aliased(directory)
                    and (directory / "catalog.json").is_file() and (directory / "startup.pack").is_file()):
                return True
    return False


def _cache_root(cache, out, root, tools):
    requested = out / ".imports" if cache is None else Path(cache)
    path = requested.resolve()
    if (path == out or out.is_relative_to(path)
            or any(path.is_relative_to(p) or p.is_relative_to(path) for p in (root, tools))
            or _inside_delivery(path) or any(_aliased(p) for p in (requested, *requested.parents))
            or any(p.name.lower() in ("current.json", ".publish.lock") for p in (path, *path.parents))):
        raise CookError("cache_overlap", path=str(path))
    if path.is_relative_to(out):
        first = path.relative_to(out).parts[0].lower()
        if first in ("current.json", ".publish.lock") or first.startswith(("content-", ".nova-")):
            raise CookError("cache_overlap", path=str(path))
    return path


def _identity(receipt):
    return (receipt.get("profile") in ("development", "shipping")
            and type(receipt.get("abi")) is int and 0 < receipt["abi"] < 2**32
            and receipt.get("target") in _TARGETS and receipt.get("linked") is False
            and all(isinstance(receipt.get(k), str) and re.fullmatch("[0-9a-f]{64}", receipt[k])
                    for k in ("contentRevision", "buildId", "compatibility")))


def _inspect(out, receipt, startup_only):
    if not (receipt.get("schema") == "nova.library.content.v2" and _identity(receipt)
            and isinstance(receipt.get("directory"), str)
            and re.fullmatch("content-[0-9a-f]{32}", receipt["directory"])):
        raise CookError("invalid_receipt", path="current.json")
    directory = _check_path(out, receipt["directory"])
    catalog = read_catalog(directory, startup_only=startup_only, target=receipt["target"],
                           compatibility=receipt["compatibility"])
    if digest(canonical(catalog)) != receipt["contentRevision"]:
        raise CookError("revision_mismatch", path="catalog.json")
    _verify_delivery(directory, receipt, catalog)
    _verify_imports(receipt, catalog)
    return catalog


def inspect_project(out, *, startup_only=False):
    """Read a single publication. Replacing current never mutates a reader's directory."""
    try:
        out = Path(out).resolve()
        receipt = document(_read(out, "current.json"), "current.json")
        return _inspect(out, receipt, startup_only)
    except OSError as error:
        raise CookError("output_io", path=error.filename, reason=str(error)) from error


def inspect_delivery(directory, *, startup_only=False, target=None, compatibility=None, delivery_sha256=None):
    """Validate a relocated content directory with optional pins from its trusted build receipt."""
    try:
        directory = Path(directory)
        raw = _read(directory, "delivery.json")
        delivery = document(raw, "delivery.json")
        if not _identity(delivery):
            raise CookError("delivery_mismatch", path="delivery.json")
        for key, expected, actual in (("target", target, delivery["target"]),
                                      ("compatibility", compatibility, delivery["compatibility"]),
                                      ("sha256", delivery_sha256, digest(raw))):
            if expected is not None and expected != actual:
                raise CookError("delivery_mismatch", path="delivery.json", field=key)
        catalog = read_catalog(directory, startup_only=startup_only, target=delivery["target"],
                               compatibility=delivery["compatibility"])
        if digest(canonical(catalog)) != delivery["contentRevision"]:
            raise CookError("revision_mismatch", path="catalog.json")
        _verify_delivery(directory, delivery, catalog, raw=raw)
        return delivery
    except OSError as error:
        raise CookError("output_io", path=error.filename, reason=str(error)) from error


def build_project(root, out, *, target, tools, cache=None, profile="development", abi=1):
    """Publish validated content only. A build ID for an assembly plan is not an application."""
    published = False
    try:
        requested_out = Path(out)
        if any(_aliased(p) for p in (requested_out, *requested_out.parents)):
            raise CookError("output_overlap", path=str(out))
        root, out, tools = Path(root).resolve(), Path(out).resolve(), Path(tools).resolve()
        if _inside_delivery(out) or any(out.is_relative_to(p) or p.is_relative_to(out) for p in (root, tools)):
            raise CookError("output_overlap", path=str(out))
        cache_root = _cache_root(cache, out, root, tools)
        before = _current(out) if out.is_dir() else None
        if before is not None and not _selection_belongs_to_builder(out, before):
            raise CookError("output_occupied", path="current.json")
        previous = _baseline(out, before)
        plan = plan_project(root, target=target, tools=tools, profile=profile, abi=abi)
        index = plan["index"]
        out.mkdir(parents=True, exist_ok=True)
        with TemporaryDirectory(prefix=".nova-", dir=out) as temp:
            directory = Path(temp) / "candidate"
            directory.mkdir()
            imports = ImportCache(cache_root, index, plan["graph"], target=target,
                                  compatibility=plan["compatibility"], tool_hashes=plan["importerInputs"],
                                  staging=Path(temp) / "cache")
            try:
                catalog = write_catalog(directory, index, plan["graph"], target=target,
                                        compatibility=plan["compatibility"], descriptions=plan["descriptions"],
                                        normalized=plan["normalized"], cache=imports)
            except CookError as error:
                enriched = explain_error(root, error, index=index, roots=plan["graph"]["groups"])
                if enriched is error:
                    raise
                raise enriched from error
            checked = read_catalog(directory, target=target, compatibility=plan["compatibility"])
            if checked != catalog or checked["graph"] != plan["graph"]:
                raise CookError("verification_failed", path="catalog.json")
            receipt = {"schema": "nova.library.content.v2", "linked": False, "target": target,
                       "profile": profile, "abi": abi, "imports": imports.report(),
                       "buildId": plan["buildId"], "contentRevision": digest(canonical(checked)),
                       "compatibility": plan["compatibility"], "directory": "content-" + uuid4().hex}
            receipt["importDigest"] = digest(canonical(receipt["imports"]))
            if profile == "development":
                mapping = source_map(index, plan["graph"], content_revision=receipt["contentRevision"],
                                     build_id=receipt["buildId"])
                receipt["sourceMap"] = _write_file(directory / "sources.json", mapping)
            receipt["delivery"] = _write_file(directory / "delivery.json", _delivery(receipt, checked))
            receipt["changes"] = changes(previous, receipt)
            pending = Path(temp) / "pending.json"
            _write_file(pending, receipt)
            with _publication(out):
                if _current(out) != before:
                    raise CookError("superseded", path="current.json")
                destination = out / receipt["directory"]
                directory.rename(destination)
                try:
                    # Reopen under the final path. A damaged or accidentally
                    # substituted candidate must not become the current version.
                    candidate = _output_stamps(destination, checked, profile)
                    _inspect(out, receipt, False)
                    stamps = _input_stamps(root, plan, tools)
                    refreshed = scan_project(root)
                    if (refreshed.inputs != index.inputs or refreshed.directories != index.directories
                            or _fingerprint(root, plan["extra"]) != plan["extra"]
                            or _fingerprint(tools, _TOOLS) != plan["generators"]
                            or stamps != _input_stamps(root, plan, tools)):
                        raise CookError("source_changed", path=_PROJECT)
                    if _read(Path(temp), "pending.json") != canonical(receipt):
                        raise CookError("invalid_receipt", path="pending.json")
                    if _current(out) != before:
                        raise CookError("superseded", path="current.json")
                    if _output_stamps(destination, checked, profile) != candidate:
                        raise CookError("candidate_changed", path=destination.name)
                    pending.replace(out / "current.json")
                    published = True
                except (OSError, CookError):
                    # An open pointer on Windows can veto a rename. Only roll
                    # back this still-private directory, never an earlier one.
                    destination.rename(directory)
                    raise
            # Only promote reusable blocks after the content and its pointer
            # have committed. The cache is optional, never part of delivery.
            try:
                warning = imports.commit()
            except (CookError, OSError) as error:
                warning = str(error)
            if warning:
                receipt["cacheWarning"] = warning
        return receipt
    except OSError as error:
        if published:
            # The new directory is visible. A cleanup warning cannot undo the
            # atomic switch or safely invite a second, duplicate publication.
            return {**receipt, "cleanupWarning": {"stage": "cleanup", "errno": error.errno}}
        raise CookError("build_io", path=error.filename, reason=str(error)) from error

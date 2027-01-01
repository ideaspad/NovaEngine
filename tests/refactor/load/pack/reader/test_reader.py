"""RFLOAD-03-STORE. Exercise a separately compiled pack-only graph consumer."""
import argparse
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[4]
sys.path[:0] = [str(p) for p in (HERE.parents[1], HERE.parents[2] / "data", ROOT / "tools/asset_baker",
                                ROOT / "tools/binding_generator")]
try:
    import card_fixture as f
    import prepare
    from nova_baker import ref_delivery
finally:
    del sys.path[:4]

INDEX, FIRST, LATER = "catalog.json", "startup.pack", "onDemand.pack"
TRIO = [INDEX, FIRST, LATER]


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def encode(obj):
    return json.dumps(obj, separators=(",", ":"), sort_keys=True, ensure_ascii=False).encode()


def hash_of(data):
    return sha256(data).hexdigest()


def build(out, types, dotnet):
    src, tmp = out / "src", out / "tmp"
    src.mkdir()
    tmp.mkdir()
    binding = types.with_name("Nova.Types.g.cs")
    check(prepare.digest(binding) == prepare.BINDINGS, "unexpected generated declarations")
    code = [HERE / "Program.cs", HERE / "Reader.csproj", binding,
            ROOT / "engine/reflection/managed/Nova.Declarations.cs",
            ROOT / "tests/refactor/types/Health.cs", ROOT / "tests/refactor/types/Sprite.cs",
            *(prepare.PREVIEW / (name + ".cs") for name in
              ("SourceStore", "PackReader", "SourceIdentity", "AssetReader", "AssetGraph", "FieldCatalog"))]
    pins = {p: prepare.digest(p) for p in [*code, Path(__file__), types, Path(f.__file__),
                                          Path(ref_delivery.__file__), Path(prepare.__file__)]}
    for path in code:
        shutil.copyfile(path, src / path.name)
        check(prepare.digest(src / path.name) == pins[path], "staging drift")
    env = prepare._environment(dotnet, tmp)
    (out / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>")
    version = subprocess.check_output([dotnet, "--version"], cwd=src, env=env, text=True).strip()
    check(version.startswith("10."), "use .NET 10 SDK")
    command = [str(dotnet), "build", "Reader.csproj", "--disable-build-servers", "-m:1", "-c", "Release",
               "-p:UseSharedCompilation=false", f"-p:RestoreConfigFile={out / 'NuGet.Config'}"]
    with (out / "build.log").open("xb") as log:
        subprocess.run(command, env=env, cwd=src, stdout=log, stderr=subprocess.STDOUT, timeout=90, check=True)
    dll = src / "bin/Release/net10.0/Reader.dll"
    return env, dll, pins, dict(command=command, dotnet=version, build=prepare.digest(dll))


def bundle(out, types, build_id, mode):
    project = out / (mode + "-project")
    f.make_project(project, types)

    def edit(name, fn):
        path = project / name
        value = json.loads(path.read_bytes())
        fn(value)
        path.write_bytes(encode(value))

    if mode == "B":
        edit(f.UI_PATH, lambda ui: ui["children"][1]["layout"].update(width=120))
        edit(f.DATA_PATH, lambda data: data["fields"].update(maxHp=1100))
    elif mode == "aliases":
        edit(f.META_PATH, lambda meta: meta.update(key="gear/renamed"))
        edit(f.HISTORY_PATH, lambda ledger: ledger["events"].extend([
            dict(rename=f.IMAGE_GUID, old="game:gear/blade", new="game:interim", redirect=True),
            dict(rename=f.IMAGE_GUID, old="game:interim", new="game:gear/renamed", redirect=True)]))
    elif mode == "only":
        edit(f.PROJECT_PATH, lambda manifest: manifest["groups"].pop("onDemand"))
    output = out / mode
    receipt = ref_delivery.build_delivery(project, output, target="windows", build_id=build_id,
                                           abi=1, types_sha256=f.TYPES_SHA256)
    files = {p.name: p.read_bytes() for p in (output / "delivery").iterdir()}
    check(hash_of(files[INDEX]) == receipt["contentRevision"], "unpinned delivery")
    check(set(files) == ({INDEX, FIRST} if mode == "only" else set(TRIO)), "extra delivery files")
    check(all(name.encode() not in files[INDEX] for name in ("art/blade", "assets/card", "assets/sword")),
          "source names in delivery")
    return files


def rebind(base, doc):
    """Produce a self-consistent test fixture with a deliberately wrong semantic fact."""
    body = {k: v for k, v in doc.items() if k not in ("binding", "packs")}
    doc["binding"] = hash_of(encode(body))
    files = {}
    for group, info in doc["packs"].items():
        name = group + ".pack"
        raw = base[name]
        files[name] = raw[:8] + bytes.fromhex(doc["binding"]) + raw[40:]
        info["sha256"] = hash_of(files[name])
    files[INDEX] = encode(doc)
    return files


def corrupt(raw, index):
    changed = bytearray(raw)
    changed[index] ^= 1
    return bytes(changed)


def exercise(call, put, fixtures, build):
    a, b, only, aliases = (fixtures[k] for k in ("A", "B", "only", "aliases"))
    base = json.loads(b[INDEX])
    rev_a, rev_b = hash_of(a[INDEX]), hash_of(b[INDEX])

    def opened(files, code=None, **extras):
        put(files)
        return call("open", code, **({"digest": hash_of(files.get(INDEX, b"")), "build": build} | extras))

    opened({}, "missing_catalog")
    check(opened(a, "delivery_digest_mismatch", digest=rev_b)["reads"] == [INDEX], "pin failure reads")
    for kwargs in [dict(target="android"), dict(abi=2), dict(build="0" * 64), dict(build="a" * 64)]:
        opened(b, "incompatible_catalog", **kwargs)
    for key, value in [("version", 2), ("profile", "development"), ("target", "ios"), ("abi", 7),
                       ("schema", "other"), ("buildId", "d" * 64)]:
        result = opened({INDEX: encode({**base, key: value})}, "incompatible_catalog")
        check(result["path"] == "/" + key, "wrong compatibility site")
    for bad in [b"", b"{", b[INDEX] + b"\n", b[INDEX].replace(b'"abi":1', b'"abi":1,"abi":1'),
                encode({**base, "source": "../../secret"}), encode({**base, "binding": "a" * 64})]:
        opened({INDEX: bad}, "invalid_catalog")
    for field, value in [
        (("assets", f.CARD_GUID, "document", "offset"), 40),
        (("assets", f.IMAGE_GUID, "image", "size"), 2**32 - 1),
        (("assets", f.UI_GUID, "dependencies"), [f.SCENE_GUID]),
        (("assets", f.CARD_GUID, "pack"), "onDemand"),
        (("assets", f.UI_GUID, "key"), "game:../bad"),
        (("assets", f.IMAGE_GUID, "locals"), ["7", "7"]),
        (("assets", f.UI_GUID, "aliases"), ["game:ui/card"]),
        (("groups", "startup"), []), (("groups", "onDemand"), [f.DATA_GUID, f.DATA_GUID]),
    ]:
        doc = deepcopy(base)
        at = doc
        for name in field[:-1]:
            at = at[name]
        at[field[-1]] = value
        opened(rebind(b, doc), "invalid_catalog")
    opened({INDEX: a[INDEX]})
    call("startup", "missing_pack")
    put({INDEX: a[INDEX], FIRST: a[FIRST]})
    stage = call("startup")
    check(stage["reads"] == TRIO[:2] and stage["count"] == 5, "startup used onDemand")
    check(stage["paths"][f.IMAGE_GUID] == f"assets/{f.IMAGE_GUID}.png.meta", "wrong texture path")
    check(call("verify")["reads"] == TRIO[:2] * 2, "startup verify touched another group")
    call("complete", "missing_pack")
    put(a)
    check(call("complete")["count"] == 7, "failed to add group")
    check(call("commit")["revision"] == rev_a, "failed to publish initial revision")
    check(len(a[LATER]) != len(b[LATER]), "mixed group must also have a length difference")
    for bad, code, group in [
        (a[LATER], "pack_binding", LATER), (b[LATER][:-1], "pack_length", LATER),
        (b[FIRST] + b"x", "pack_length", FIRST), (b[FIRST][:20], "pack_length", FIRST),
        (corrupt(b[FIRST], 4), "pack_header", FIRST), (corrupt(b[LATER], 8), "pack_binding", LATER),
    ]:
        opened({**b, group: bad})
        check(call("complete", code)["file"] == group, "wrong failed group")
    for guid, field in [(f.SCENE_GUID, "document"), (f.IMAGE_GUID, "image"), (f.UI_GUID, "document"),
                        (f.IMAGE_GUID, "document"), (None, "declarations")]:
        row = base["assets"][guid] if guid else base
        group = row["pack"] + ".pack" if guid else FIRST
        info = row[field]
        opened({**b, group: corrupt(b[group], info["offset"] + info["size"] - 1)})
        fault = call("complete", "pack_block_digest")
        pointer = f"/assets/{guid}/{field}" if guid else "/declarations"
        check((fault["file"], fault["path"], fault["offset"]) == (group, pointer, info["offset"]), "lost block")

    doc = deepcopy(base)
    doc["packs"]["startup"]["sha256"] = "a" * 64
    opened({**b, INDEX: encode(doc)})
    call("complete", "pack_digest")
    doc = deepcopy(base)
    deps = doc["assets"][f.UI_GUID]["dependencies"]
    deps.append(f.SWORD_GUID)
    deps.sort()
    opened(rebind(b, doc))
    check(call("startup", "pack_graph_mismatch")["path"] == f"/assets/{f.UI_GUID}/dependencies",
          "accepted a catalog edge absent from the payload")
    # The shared graph must still validate a newly packaged texture reference.
    doc = deepcopy(base)
    block = doc["assets"][f.SWORD_GUID]["document"]
    start, size = block["offset"], block["size"]
    raw = b[FIRST][start:start + size]
    edited = raw.replace(b'"localId":"7"', b'"localId":"8"')
    check(edited != raw, "missing texture field")
    block["sha256"] = hash_of(edited)
    opened(rebind({**b, FIRST: b[FIRST][:start] + edited + b[FIRST][start + size:]}, doc))
    error = call("startup", "missing_slice")
    check(error["file"] == f"assets/{f.SWORD_GUID}.json" and edited[error["offset"]:].startswith(b'"8"'),
          "lost semantic error location")
    for name, code in [(INDEX, "delivery_digest_mismatch"), (FIRST, "pack_binding"), (LATER, "pack_binding")]:
        opened(b)
        check(call("complete")["candidate"] == 120, "incorrect staged width")
        put({**b, name: a[name]})
        call("commit", code)
        call("commit", "no_candidate")
    opened(b)
    check(call("complete")["reads"] == TRIO, "unexpected read order")
    accepted = call("commit")
    check(accepted["reads"] == TRIO * 2 and accepted["active"] == 120 and accepted["revision"] == rev_b,
          "failed corrected revision")
    opened(aliases)
    call("complete")
    for name in ["game:gear/blade", "game:interim", "game:gear/renamed"]:
        check(call("alias", key=name)["guid"] == f.IMAGE_GUID, "lost alias")
    opened(only)
    check(call("complete")["count"] == 5, "expected unsplit catalog")
    check(call("verify")["reads"] == TRIO[:2] * 2, "opened absent optional group")
    opened(a)
    call("complete")
    again = call("commit")
    check((again["generation"], again["revision"], again["active"]) == (3, rev_a, 80), "stale A generation")


def run(dotnet, types, out, *, extra_cases=None):
    dotnet, types, out = dotnet.resolve(strict=True), types.resolve(strict=True), out.resolve()
    check(not any(out.is_relative_to(root) for root in (ROOT, dotnet.parent, types.parent)), "use external output")
    out.mkdir(parents=True)
    env, dll, pins, summary = build(out, types, dotnet)
    fixtures = {mode: bundle(out, types, summary["build"], mode) for mode in ("A", "B", "only", "aliases")}
    stage, archive = out / "mounted", out / "objects"
    stage.mkdir()
    archive.mkdir()
    files = {}

    def put(batch):
        for name in TRIO:
            path = stage / name
            if name not in batch:
                path.unlink(missing_ok=True)
                files.pop(name, None)
            else:
                path.write_bytes(batch[name])
                files[name] = hash_of(batch[name])
                (archive / files[name]).write_bytes(batch[name])

    seen = []
    with (out / "receipts.jsonl").open("x", encoding="utf-8") as log, subprocess.Popen(
            [dotnet, dll, stage], env=env, cwd=stage, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            encoding="utf-8") as proc:
        active = (0, 0, None)

        def call(op, code=None, **options):
            nonlocal active
            request = dict(op=op, **options)
            proc.stdin.write(json.dumps(request) + "\n")
            proc.stdin.flush()
            result = json.loads(proc.stdout.readline())
            log.write(json.dumps(dict(input=request, files=files, expected=code, actual=result)) + "\n")
            check(result.get("error") == code, (request, result))
            if op != "alias":
                state = (result["generation"], result["active"], result["revision"])
                if op == "commit" and code is None:
                    check(state[0] == active[0] + 1, "incorrect generation")
                    active = state
                check(state == active, "candidate replaced current graph prematurely")
            check({p.name: prepare.digest(p) for p in stage.iterdir()} == files, "reader wrote to package directory")
            seen.append(code)
            return result

        try:
            exercise(call, put, fixtures, summary["build"])
            if extra_cases is not None:
                extra_cases(call, put, fixtures, summary["build"])
        finally:
            proc.stdin.close()
            check(proc.wait(timeout=20) == 0, "reader process failed")
    check(all(prepare.digest(p) == value for p, value in pins.items()), "input changed during run")
    summary.update(inputs={p.name: value for p, value in pins.items()}, total=len(seen),
                   rejected=sum(code is not None for code in seen), receipts=prepare.digest(out / "receipts.jsonl"))
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", "utf-8")
    print(summary)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("out", "dotnet", "types"):
        parser.add_argument("--" + name, type=Path, required=True)
    run(**vars(parser.parse_args()))

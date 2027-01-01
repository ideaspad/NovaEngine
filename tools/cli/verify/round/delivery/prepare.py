"""Prepare separate reproducible archives for offline Windows update acceptance."""
import argparse
import json
from pathlib import Path
import sys
from zipfile import ZipFile, ZipInfo


HERE = Path(__file__).resolve().parent
SEAL = HERE.parents[1] / "seal"
sys.path[:0] = [str(HERE), str(SEAL)]
import receive
import seal
from seal_archive import canonical, inventory, parse, pin, read, require, sha


def archive(path, members):
    with ZipFile(path, "x") as result:
        for name, data in sorted(members.items()):
            item = ZipInfo(name, (2027, 1, 1, 0, 0, 0))
            item.create_system, item.external_attr = 0, 0x20
            result.writestr(item, data)


def prepare(args):
    raw = read(args.sealed / "receipt/receipt.json", pin(args.receipt_pin))
    receipt = parse(raw)
    seal._matrix(receipt)
    matrix = parse(read(args.matrix, pin(args.matrix_pin)))
    tools = inventory(args.issuer)
    require(set(tools) == set(receive.ISSUER) and sha(canonical(tools)) == pin(args.issuer_pin),
            "expected the four pinned public issuer files")
    files = {f"issuer/{name}": read(args.issuer / name, tools[name]) for name in receive.ISSUER}
    files["receipt.json"] = raw
    files["kit.json"] = canonical(dict(receiptPin=args.receipt_pin, issuer=tools))
    for path in (HERE / "receive.py", HERE / "GUIDE.md", SEAL / "seal_archive.py", SEAL / "signature.py"):
        files[path.name] = read(path).replace(b"\r\n", b"\n")
    out = receive.workspace(args.out, fresh=True)
    batch = {}
    for name in ("Starfall", "Starport"):
        row = matrix[name]["pack"]
        game = receive.player(receipt, name)
        require(row["aManifestPin"] == game["manifestPin"], "A was replaced")
        player = args.sealed / "packages" / game["archive"]["file"]
        data, manifest = receive.original(player, game, receipt["trustPin"])
        source = Path(row["candidate"])
        check = inventory(source)
        require(set(check) == set(receive.BUSINESS), "only the signed module and its manifest may travel")
        payload = {key: read(source / key, check[key]) for key in receive.BUSINESS}
        receive.candidate(payload, manifest, row["manifestPin"], receipt["trustPin"])
        batch[name] = (player.name, data, payload)
    out.mkdir()
    (out / "A").mkdir()
    (out / "B").mkdir()
    archive(out / "Nova-Update-Tools.zip", {"Nova-Update-Tools/" + k: v for k, v in files.items()})
    for name, (original, data, payload) in batch.items():
        with (out / "A" / original).open("xb") as f:
            f.write(data)
        archive(out / "B" / f"{name}-B.zip", payload)
    return dict(files=inventory(out), receiptPin=args.receipt_pin,
                manifestPins={k: matrix[k]["pack"]["manifestPin"] for k in batch})


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for arg in ("sealed", "matrix", "issuer", "out"):
        cli.add_argument("--" + arg, type=Path, required=True)
    for arg in ("receipt-pin", "matrix-pin", "issuer-pin"):
        cli.add_argument("--" + arg, required=True)
    print(json.dumps(prepare(cli.parse_args()), indent=2, sort_keys=True))

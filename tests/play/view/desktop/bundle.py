"""Build self-contained development trials from verified, edited S3 deliveries. No player claims."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import sys
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build import ROOT, CASES, digest, inventory, require, save, session
from capture import disjoint, pinned
from prepare import ORIGINALS

LABELS = {"Starfall": "星潮", "Starport": "星港"}
SIZES = {"Starfall": (960, 540), "Starport": (432, 720)}
NOTICES = {
    "LICENSE-Godot.txt": "0cc27400b8da8c06bb35350422c14715647cd2632c138921fd49caa6610a1ef6",
    "THIRD_PARTY_NOTICES.md": "12243d3c64bedcbf964b390cc64145ff31f353a0afba82ae5fb8c9ce5132714d",
}
NOTES = {
    "Starfall": """机库里有三艘飞船。最下面的 18 号在前半秒移动 40 像素，其余各移动 20 像素。
点底部 LAUNCH 出发。进入战斗后，点左半边或右半边切换航道。
在 25 秒内收集至少 6 颗水晶并存活。右上角暂停，中间按钮继续或重玩。
结算后点底部按钮回到新机库。胜利时的 12 颗星光来自固定的成功事件。
这次试玩不写账户和徽章账本。""",
    "Starport": """用鼠标左键单击画面按钮。左侧按钮切换中文和英文，右侧按钮升空或降落。
先切换到中文。地面升空键的宽度从 378 调整到 420 个设计像素。
在 432 × 720 的窗口，可试点右侧按钮边缘的 (404, 612)。
升空时观察双喷焰，在空中切换语言，再点右侧按钮降落。
下降时可以继续换语言，落稳后可以再次升空。""",
}


def instructions(game):
    return f"""{LABELS[game]}   /   NovaEngine · S3 开发验收版

Windows x64，需支持 Direct3D 12。将压缩包完整解压至本地，运行 {game}.exe。
程序从本目录读取画面和场景资源，已附 .NET 10 运行时。
按 Esc、最小化、切换至其他应用或系统取消鼠标捕获时结束本次试玩。再次启动会重置。

{NOTES[game]}

仅用于本机开发和验收。仍含自动化测试入口。
不含业务更新、正式玩家隔离和异机验证。请保留 licenses 与 runtime 中的许可文件。
"""


def config(game, model, live):
    w, h = SIZES[game]
    return dict(model["config"], title=LABELS[game] + "  /  NovaEngine S3", directory="delivery", art="art",
                out=".", passive=False, separate=False, width=w, height=h, divisor=1, phaseX=0, phaseY=0,
                contentPin=live["contentRevision"], buildId=live["buildId"])


def archive(root, dest, folder):
    """Freeze names, file order, timestamps and permissions, then recheck every byte."""
    files = inventory(root)
    with zipfile.ZipFile(dest, "x") as writer:
        for name in sorted(files):
            entry = zipfile.ZipInfo(folder + "/" + name, (1980, 1, 1, 0, 0, 0))
            entry.create_system = 3
            entry.external_attr = 0o100644 << 16
            writer.writestr(entry, (root / name).read_bytes(), compress_type=zipfile.ZIP_DEFLATED, compresslevel=6)
    with zipfile.ZipFile(dest) as reader:
        require(reader.namelist() == [folder + "/" + name for name in sorted(files)], "wrong archive")
        for name, pin in files.items():
            require(sha256(reader.read(folder + "/" + name)).hexdigest() == pin, "archive changed " + name)
    return dict(file=dest.name, pin=digest(dest), files=len(files), bytes=dest.stat().st_size)


def contents(game, original, notices, root, model, live, job, delivery):
    receipt = pinned(original / "receipt.json", ORIGINALS[game])
    runtime = {k[7:]: v for k, v in receipt["files"].items() if k.startswith("dotnet/")}
    require("host/fxr/10.0.16/hostfxr.dll" in runtime and
            "shared/Microsoft.NETCore.App/10.0.16/coreclr.dll" in runtime and
            inventory(original / "app/dotnet") == runtime, "private runtime changed")
    require(inventory(notices) == NOTICES, "unexpected notices")
    payload = inventory(delivery)
    require(payload == live["files"]["delivery"] and payload["catalog.json"] == live["contentRevision"] and
            job["files"]["Game.Factory.dll"] == live["buildId"], "delivery does not match game")
    binary = root / "pack" / job["case"]
    require(inventory(binary) == job["files"] and inventory(root / "art") == model["art"], "consumer changed")
    result = dict(job["files"])
    for prefix, files in (("runtime", runtime), ("art", model["art"]), ("delivery", payload), ("licenses", NOTICES)):
        result.update({prefix + "/" + k: v for k, v in files.items()})
    return binary, result


def make(args):
    disjoint(ROOT, args.build, args.variants, args.out, args.licenses, *args.originals)
    require(not args.out.exists(), "use a fresh output")
    build = pinned(args.build / "build.json", args.build_pin)
    trial = pinned(args.variants / "variants.json", args.variants_pin)
    require(trial["buildPin"] == args.build_pin and trial["runtimePin"] == build["runtimePin"], "wrong host")
    args.out.mkdir(parents=True)
    summary = {}
    for original, game in zip(args.originals, CASES, strict=True):
        variant = trial["games"][game]
        model = build["games"][game]
        job = model["jobs"]["pack/" + CASES[game][0]]
        source = args.variants / ("pack-" + game)
        tag, libs = session(args.variants, game, "pack", build["runtimePin"])
        require(variant["original"] == job["sessionPin"] and variant["edited"] == tag["pin"] and
                libs == variant["libraries"] and all(job["files"][k] == v for k, v in libs.items()),
                "changed trial libraries")
        live = pinned(source / "session.json", tag["pin"])
        binary, expected = contents(game, original, args.licenses, args.build / game, model, live, job, source / "delivery")
        folder = args.out / game
        shutil.copytree(binary, folder)
        shutil.copytree(args.build / game / "art", folder / "art")
        shutil.copytree(args.licenses, folder / "licenses")
        shutil.copytree(source / "delivery", folder / "delivery")
        shutil.copytree(original / "app/dotnet", folder / "runtime")
        require(inventory(folder) == expected, "copied files changed")
        save(folder / "play.json", config(game, model, live))
        (folder / "试玩说明.txt").write_text(instructions(game), encoding="utf-8-sig", newline="\r\n")
        manifest = dict(game=game, profile="development-trial", buildPin=args.build_pin,
                        runtimePin=build["runtimePin"], sessionPin=tag["pin"], files=inventory(folder))
        save(folder / "trial.json", manifest)
        summary[game] = dict(manifest=digest(folder / "trial.json"),
                             archive=archive(folder, args.out / (game + "-S3-win-x64.zip"), game))
    save(args.out / "trials.json", summary)
    return dict(pin=digest(args.out / "trials.json"), trials=summary)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for arg in ("build", "variants", "licenses", "out"):
        parser.add_argument("--" + arg, type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--originals", nargs=2, type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--build-pin", required=True)
    parser.add_argument("--variants-pin", required=True)
    print(json.dumps(make(parser.parse_args())))

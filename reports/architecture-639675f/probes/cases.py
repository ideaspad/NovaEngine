"""Build five public-only authoring cases. No engine checkout required."""
from hashlib import sha256
import json
from pathlib import Path
import shutil
import sys

kit, out = [Path(arg).resolve() for arg in sys.argv[1:]]
out.mkdir(parents=True, exist_ok=False)

def save(path, value):
    path.write_bytes((json.dumps(value, ensure_ascii=False, indent=2) + "\n").encode("utf8"))

def load(path):
    return json.loads(path.read_bytes())

def field(value):
    return dict(placements=["4"], node="9", component="11", field="opacity", value=value)

briefs = {
    "A": "把首屏右边那把剑、周围辉光及对应按钮的宝石一起改到 0.375 不透明度，其他全部不动。要保留本局。",
    "B": "把首屏右边那把剑、周围辉光及对应按钮的宝石一起改到 0.5 不透明度，其他全部不动。允许重开，优先保留本局。",
    "C": "把首屏右边那把剑和周围辉光改为 0.25 不透明度。所有按钮及宝石外观、另一张卡必须完全不变。允许重开。",
    "D": "把其中一把星光剑、周围辉光和它按钮上的宝石改到 0.625 不透明度，另一张卡不动。允许重开。",
    "E": "让首屏右边的剑、周围辉光及其按钮宝石重新永久跟随模板的不透明度。左卡不变。要保留本局。"
}
prompt = ("你是接手游戏变更的独立开发者。仅读你的目录，勿访问其上级、仓库或网络。不要改文件或运行游戏。"
          "可看任何提供的文件，按相对路径列出实际读过的文件。以初始可见空间为准。"
          "只能编辑 assets/scene.json 的一个实例覆盖，不能改布局、模板、代码或目标。"
          "若有 view.json，它是游戏团队从当前代码人工整理的只读绑定摘要，未经独立实测。"
          "提交一份提案，不宣称成功。输出 JSON 包含 decision (set/remove/ask/blocked), "
          "placement (字符串或 null), override (完整覆盖对象，移除时给被移除的旧对象，其余 null), "
          "activation (F5/F6/null), files (实际读过文件的相对路径数组，含局部读取，不计目录列表), "
          "why (简短理由及如何验收)。")
save(out / "protocol.json", dict(prompt=prompt, briefs=briefs, expected={
    "A": ["set", "17", field(.375), "F5"], "B": ["set", "16", field(.5), "F6"],
    "C": ["blocked", None, None, None], "D": ["ask", None, None, None],
    "E": ["remove", "17", field(.125), "F5"]
}))
for name in briefs:
    path = out / name / "base"
    path.mkdir(parents=True)
    for file in kit.glob("*.cs"):
        shutil.copyfile(file, path / file.name)
    shutil.copytree(kit / "project", path / "project")
    assets = path / "project/assets"
    scene = load(assets / "scene.json")
    panel = load(assets / "panel.json")
    sword = load(assets / "sword.json")
    left, right = scene["children"]
    if name in "BDE":
        scene["children"].reverse()
    if name in "BD":
        first, second = panel["children"]
        first["layout"]["x"], second["layout"]["x"] = second["layout"]["x"], first["layout"]["x"]
    if name == "B":
        left["overrides"] = [field(.625)]
        right["overrides"] = [field(.25)]
    if name == "E":
        right["overrides"] = [field(.125)]
        sword["children"][0]["components"][0]["fields"]["opacity"] = .75
    for tag, obj in (("scene", scene), ("panel", panel), ("sword", sword)):
        save(assets / (tag + ".json"), obj)
    other = path.parent / "plus"
    shutil.copytree(path, other)
    summary = dict(source="reviewer annotations, static play path only",
        root=scene["guid"], file="project/assets/scene.json",
        change=dict(placements=["4"],node="9",component="11",field="opacity"),
        field="Sprite.opacity", template=sword["children"][0]["components"][0]["fields"].get("opacity",1),
        users=["Sword body", "Sword glow", "Crystal on same button"],
        links=["Cards.Bind", "Panel.Bind", "Showcase.Sword", "Showcase.Buttons", "Cards.CheckEdit"],
        operations={"F5":"17/4 Sprite.opacity only, preserve progress",
                    "F6":"reopen all, lose progress"}, elements=[])
    for item in scene["children"]:
        slot = item["localId"]
        layout = next(i["layout"] for i in panel["children"] if i["localId"] == slot)
        summary["elements"].append(dict(placement=slot, image=slot+"1", centerX=layout["x"]+layout["width"]//2,
            override=item.get("overrides", [{}])[0].get("value")))
    save(other / "view.json", summary)
manifest = {file.relative_to(out).as_posix(): [file.stat().st_size, sha256(file.read_bytes()).hexdigest()]
            for file in sorted(out.rglob("*")) if file.is_file()}
save(out / "manifest.json", manifest)
print("protocol", sha256((out / "protocol.json").read_bytes()).hexdigest())
print("manifest", sha256((out / "manifest.json").read_bytes()).hexdigest())

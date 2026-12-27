"""Install NovaWorld once and verify three standalone Windows x64 consumers.

Use --sdk for the SDK containing files.json, runtime, modules, dev and ship.
Give --out a new directory outside the checkout and the original SDK.
"""

import importlib.util
from pathlib import Path
import shutil


HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("prefab", HERE.parent / "prefab/run_isolated.py")
prefab = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(prefab)
lifetime = prefab.lifetime
embed = lifetime.embed


def build_id(run, profile, project, inputs, tools):
    """Hash only this application's build inputs, independent of resource versions."""
    app = {name: sha for name, sha in inputs["application"].items()
           if name.startswith(project + "/") or
           (name.startswith("project/") and (project == "draw" or not name.startswith("project/draw_")))}
    sdk = {name: sha for name, sha in inputs["sdk"].items()
           if name.startswith(("runtime/", "modules/", profile + "/")) and "/share/" not in name}
    identity = {"target": "Windows-x64", "configuration": "Release", "profile": profile,
                "consumer": "world_" + project, "application": app, "tools": tools,
                "world": embed.inventory(run.work / "sdk/world"), "sdk": sdk}
    path = run.work / f"build-{project}-{profile}.json"
    embed.write_json(path, identity)
    return embed.digest(path)


def main():
    projects = ("lifetime", "prefab", "draw")
    run, origin, inputs = lifetime.start(__doc__, projects)
    work = run.work
    blocks = work / "blocks"
    manifest = {"script": embed.digest(Path(prefab.__file__)), "blocks": prefab.prepare_blocks(blocks),
                "source": embed.digest(work / "inputs.json")}
    embed.write_json(work / "prefab-inputs.json", manifest)
    tools = {name: embed.digest(Path(shutil.which(name, path=run.env["PATH"])))
             for name in ("cl", "link", "cmake", "ninja")}
    tools["windows_sdk"] = run.env["WINDOWSSDKVERSION"]
    summary = {"provider": lifetime.install(run), "script": embed.digest(Path(__file__)),
               "prefab_inputs": embed.digest(work / "prefab-inputs.json"),
               "toolchain": embed.digest(work / "toolchain.json")}
    block_option = f"-DNOVA_PREFAB_BLOCKS={blocks.as_posix()}"
    for profile in ("dev", "ship"):
        ids = {project: build_id(run, profile, project, inputs, tools) for project in projects}
        summary[profile] = lifetime.consume(run, profile, origin)
        summary[f"prefab-{profile}"] = lifetime.consume(
            run, profile, origin, project="prefab", headers=("world_prefab.hpp",),
            extra_symbols=("PreparePrefab", "LocatePrefab"), options=(block_option,))
        summary[f"draw-{profile}"] = lifetime.consume(
            run, profile, origin, project="draw", headers=("world_draw.hpp",),
            extra_symbols=("SubmitDraws", "ReadSnapshot", "BeginFrame", "DispatchFrame", "EndFrame", "PreparePrefab"),
            options=(block_option, f"-DNOVA_DRAW_BUILD_ID={ids['draw']}"))
        for project in projects:
            name = profile if project == "lifetime" else f"{project}-{profile}"
            summary[name]["build_id"] = ids[project]
        for iteration in (1, 2):
            log = work / "logs" / f"draw-{profile}-ctest-{iteration}.log"
            embed.require(ids["draw"] in log.read_text(encoding="utf-8", errors="replace"),
                          f"missing draw BuildId in {log}")
        embed.require(embed.inventory(blocks) == manifest["blocks"], f"modified NBL1 input in {profile}")
    summary["commands"] = embed.digest(work / "commands.jsonl")
    lifetime.finish(run, inputs, summary)
    print(f"Installed lifetime, Prefab and draw applications passed twice per profile. See {work / 'summary.json'}")


if __name__ == "__main__":
    main()

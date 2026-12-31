"""Cross-build the LBRES-01/02/03 CPU consumers and run both profiles under Node.

--sdk is a World wasm32 distribution (runtime, services, world, dev, shipping
each with relocated/ and files.json). --data and --invalid are make_inputs.py
and make_invalid.py output roots. --emscripten points at the directory with
em++ and .emscripten, --cache at a populated matching cache. When
consumer-sdk.json appears, consumer-sdk/ contains the six relocated prefixes
for independent builds. The standalone sites also run over localhost. Node
does not exercise a browser, GPU, device or shipping host.
"""

import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import weakref

import run_isolated as shared
from run_isolated import APPLICATIONS, digest, inventory, read, require, write


# Both hosts mount the same selected bytes in a new MEMFS per invocation.
# In particular, do not synthesize a missing file or rewrite a malformed one.
LOADER = r"""'use strict';
const node = typeof process !== 'undefined' && !!process.versions?.node;
const output = {host: node ? 'node' : 'browser', isDone: false, ok: false, results: []};
const factories = new Map();
const subtle = node ? require('node:crypto').webcrypto.subtle : crypto.subtle;

async function load(path, pin) {
    let bytes;
    if (node) {
        bytes = require('node:fs').readFileSync(require('node:path').join(__dirname, path));
    } else {
        const response = await fetch(path, {cache: 'no-store'});
        if (!response.ok) throw Error(path + ' HTTP ' + response.status);
        bytes = new Uint8Array(await response.arrayBuffer());
    }
    if (pin) {
        const hash = new Uint8Array(await subtle.digest('SHA-256', bytes));
        const hex = Array.from(hash, b => b.toString(16).padStart(2, '0')).join('');
        if (hex !== pin) throw Error('artifact mismatch: ' + path);
    }
    return bytes;
}

async function factory(app) {
    if (!factories.has(app)) {
        if (node) {
            factories.set(app, require('./' + app + '.js'));
        } else {
            const script = document.createElement('script');
            script.src = app + '.js';
            await new Promise((resolve, reject) => {
                script.onload = resolve;
                script.onerror = () => reject(Error('cannot load ' + script.src));
                document.head.appendChild(script);
            });
            factories.set(app, window.createNovaConsumer);
        }
    }
    return factories.get(app);
}

async function run() {
    const plan = JSON.parse(new TextDecoder().decode(await load('plan.json')));
    output.profile = plan.profile;
    if (!plan.cases.length) throw Error('empty test plan');
    const failures = [];
    for (const {app, args, files} of plan.cases) {
        if (!plan.wasm[app] || files.some(path => !plan.inputs[path]))
            throw Error('missing artifact digest: ' + app);
        if (args.length % 6 || (app === 'hooks' && (args.length || files.length)))
            throw Error('invalid arguments: ' + app);
        const record = {app, code: null, stdout: [], stderr: [], dirs: [], wasm: plan.wasm[app]};
        output.results.push(record);
        const create = await factory(app);
        const wasmBinary = await load(app + '.wasm', plan.wasm[app]);
        const data = await Promise.all(files.map(async path => [
            path, await load('inputs/' + path, plan.inputs[path])
        ]));
        await create({
            // Some versions of callMain prepend argv[0] in place.
            arguments: args.slice(), wasmBinary,
            preRun(module) {
                for (let i = 0; i < args.length; i += 6) {
                    module.FS.mkdirTree('/' + args[i]);
                    record.dirs.push(args[i]);
                }
                for (const [path, bytes] of data) module.FS.writeFile('/' + path, bytes);
            },
            print(line) { record.stdout.push(line); },
            printErr(line) { record.stderr.push(line); },
            onExit(code) { record.code = code; },
            onAbort(reason) { record.abort = String(reason); }
        });
        const last = app === 'invalid' ? 'cases=' + args.length / 12 + ' invalid=ok' : app + '=ok';
        if (record.code !== 0 || record.abort || record.stderr.length ||
            record.stdout.at(-1) !== last || record.dirs.length * 6 !== args.length) {
            // The next invocation has a new module and MEMFS, so retain its
            // evidence even if this consumer returned a failed assertion.
            failures.push(app + ' batch ' + output.results.length);
        }
    }
    if (failures.length) throw Error('consumer failures: ' + failures.join(', '));
    output.ok = true;
}

run().catch(error => {
    output.error = String(error);
    if (node) process.exitCode = 1;
}).finally(() => {
    output.isDone = true;
    if (node) console.log(JSON.stringify(output));
    else {
        window.novaResult = output;
        document.querySelector('#result').textContent = JSON.stringify(output, null, 2);
    }
});
"""

PAGE = """<!doctype html>
<meta charset="utf-8">
<title>Nova Resources wasm32</title>
<pre id="result">Running...</pre>
<script src="run.js"></script>
"""


def prepare_site(site, build, profile, data, invalid):
    site.mkdir(parents=True)
    cases = shared.prepare_cases(data, invalid, "web", profile, site / "inputs")
    files = inventory(site / "inputs")
    plan = {"profile": profile, "wasm": {}, "inputs": files, "cases": []}
    for app in APPLICATIONS:
        for suffix in (".js", ".wasm"):
            artifact = build / (app + suffix)
            shutil.copyfile(artifact, site / artifact.name)
        wasm = site / (app + ".wasm")
        require(wasm.read_bytes()[:8] == b"\0asm\1\0\0\0", f"not wasm: {wasm}")
        plan["wasm"][app] = digest(wasm)
    for app, args in cases:
        if app == "invalid":
            require(args and len(args) % 12 == 0, "incomplete negative/recovery pair")
        else:
            roots = [f"{profile[0]}/web/{name}" for name in shared.CASES[app]]
            require(len(args) == len(roots) * 6 and args[::6] == roots, f"wrong case order for {app}")
        directories = set(args[::6])
        selected = [path for path in files if path.rsplit("/", 1)[0] in directories]
        plan["cases"].append({"app": app, "args": args, "files": selected})
    require([app for app, _ in cases if app != "invalid"] == list(shared.CASES)
            and any(app == "invalid" for app, _ in cases), "missing or repeated consumer")
    require(set(files) == {f for row in plan["cases"] for f in row["files"]}, "unmapped data")
    write(site / "plan.json", plan)
    (site / "run.js").write_text(LOADER, encoding="utf-8")
    (site / "index.html").write_text(PAGE, encoding="utf-8")
    return plan


def run_node(run, site, node, profile, plan):
    """Run the unmodified consumers twice. Check every batch, including its recovery groups."""
    before = inventory(site)
    records = []
    failures = []
    for index in (1, 2):
        try:
            receipt = json.loads(run(f"{profile}-node-{index}", node, site / "run.js", cwd=site))
        except RuntimeError as error:
            failures.append(str(error))
            require(inventory(site) == before, "failed execution changed the deployment")
            continue
        require(receipt["host"] == "node" and receipt["profile"] == profile
                and receipt["isDone"] is True and receipt["ok"] is True, "incomplete Node run")
        rows = receipt["results"]
        for case, actual in zip(plan["cases"], rows, strict=True):
            app = case["app"]
            expected = f"cases={len(case['args']) // 12} invalid=ok" if app == "invalid" else f"{app}=ok"
            require(actual["app"] == app and actual["dirs"] == case["args"][::6]
                    and actual["wasm"] == digest(site / (app + ".wasm"))
                    and actual["code"] == 0 and not actual["stderr"] and "abort" not in actual
                    and actual["stdout"][-1] == expected, f"bad {app} receipt")
            if app == "requests":
                require("cases=21 workers=serial" in actual["stdout"], "missing serial Web checks")
        records.append(rows)
        require(inventory(site) == before, "execution changed the deployment")
    require(not failures, "\n".join(failures))
    return {"runs": len(records), "applications": list(APPLICATIONS), "batches": len(records[0]),
            "invalid_pairs_per_run": sum(len(r["dirs"]) // 2 for r in records[0] if r["app"] == "invalid"),
            "site": before}


def relocated_sdk(source, work):
    """Use the independently sealed World SDK. Both Halo profiles stay distinct."""
    prefixes = {}
    for name in ("runtime", "services", "world", "dev", "shipping"):
        dest = work / "sdk" / name
        frozen = read(source / name / "files.json")
        shutil.copytree(source / name / "relocated", dest)
        require(inventory(dest) == frozen and not list(dest.rglob("*.lib")), f"incorrect SDK {name}")
        prefixes[name] = dest
    require((prefixes["world"] / "include/nova/world_draw.hpp").is_file(), "missing World draw API")
    # Earlier packages used the same versions without frame maintenance or
    # world binding exchange. Their own installation receipts still match.
    for name, folder, header in (("runtime", "engine/library", "frame.hpp"),
                                 ("world", "engine/scene/library", "world.hpp")):
        require(digest(prefixes[name] / "include/nova" / header)
                == digest(shared.ROOT / folder / "public/nova" / header), f"stale SDK {name}/{header}")
    return prefixes


class WasmBuild:
    def __init__(self, args):
        self.root = args.out
        # CMake records EM_CACHE/sysroot in generated Ninja rules. Keep the
        # same private copy through configure, compilation and any retries.
        # Existing callers retain this driver (or its bound run method).
        with ExitStack() as setup:
            self.cmake_cwd = setup.enter_context(shared.embed.cmake_work(self.root, cache=args.cache))
            self._prepare(args)
            self.close = weakref.finalize(self, setup.pop_all().close)

    def _prepare(self, args):
        self.logs = args.out / "logs"
        self.logs.mkdir()
        temp, cache = args.out / "temp", self.cmake_cwd / "cache"
        temp.mkdir()
        em = args.emscripten
        compiler = em / ("em++.bat" if os.name == "nt" else "em++")
        chain = em / "cmake/Modules/Platform/Emscripten.cmake"
        tools = {"emscripten": compiler, "node": args.node, "toolchain": chain,
                 "python": Path(sys.executable)}
        for name in ("cmake", "ninja"):
            path = shutil.which(name)
            require(path, f"missing {name}")
            tools[name] = Path(path)
        require((args.cache / "sysroot/include").is_dir(), "supply a populated Emscripten cache")
        require(not cache.resolve().is_relative_to(args.cache.resolve()), "cache copy would overlap its input")
        shutil.copytree(args.cache, cache)
        self.env = os.environ.copy()
        for key in ("CMAKE_PREFIX_PATH", "CMAKE_TOOLCHAIN_FILE", "CXXFLAGS", "LDFLAGS", "EMCC_CFLAGS",
                    "CPLUS_INCLUDE_PATH", "CPATH", "LIBRARY_PATH", "NODE_OPTIONS", "NODE_PATH"):
            self.env.pop(key, None)
        self.env.update(EM_CACHE=str(cache), TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp),
                        PYTHONDONTWRITEBYTECODE="1", PYTHONUTF8="1", EMCC_CORES="1")
        # The .NET Emscripten packs keep LLVM and Binaryen beside emscripten/.
        if (em / ".emscripten").is_file():
            self.env["EM_CONFIG"] = str(em / ".emscripten")
        if (em.parent / "bin/wasm-ld.exe").is_file():
            self.env.update(DOTNET_EMSCRIPTEN_LLVM_ROOT=str(em.parent / "bin"),
                            DOTNET_EMSCRIPTEN_BINARYEN_ROOT=str(em.parent),
                            DOTNET_EMSCRIPTEN_NODE_JS=str(args.node))
            tools.update(clang=em.parent / "bin/clang++.exe", lld=em.parent / "bin/wasm-ld.exe")
        self.env["PATH"] = os.pathsep.join((str(em), str(em.parent / "bin"), str(args.node.parent),
                                            self.env["PATH"]))
        write(args.out / "tools.json", {k: {"path": str(p), "sha256": digest(p)} for k, p in tools.items()})
        for key in ("emscripten", "node", "cmake", "ninja"):
            self.run(key, tools[key], "--version")
        self.flags = ["-G", "Ninja", f"-DCMAKE_TOOLCHAIN_FILE={chain.as_posix()}",
                      f"-DCMAKE_CROSSCOMPILING_EMULATOR={args.node.as_posix()}",
                      "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_CXX_FLAGS_RELEASE=-O1 -g2 -DNDEBUG",
                      "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
                      "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF"]

    def run(self, name, *argv, cwd=None):
        cmd = [str(arg) for arg in argv]
        if cwd is None:
            cwd = self.cmake_cwd if Path(cmd[0]).name.casefold() in ("cmake", "cmake.exe") else self.root
        result = subprocess.run(cmd, cwd=cwd, env=self.env, timeout=1800 if "--build" in cmd else 600,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log = self.logs / (name + ".log")
        log.write_bytes(result.stdout)
        with (self.root / "commands.jsonl").open("a", encoding="utf-8") as out:
            out.write(json.dumps({"argv": cmd, "cwd": str(cwd),
                                  "log": log.name, "exit": result.returncode}) + "\n")
        print(name, result.returncode, flush=True)
        text = result.stdout.decode("utf-8", errors="replace")
        require(result.returncode == 0, f"{log}\n{text[-1600:]}")
        return text

    def compile(self, label, source, packages, *options):
        build = self.root / ("build-" + label)
        paths = [f"-D{pkg}_DIR={(prefix / 'lib/cmake' / pkg).as_posix()}"
                 for pkg, prefix in packages.items()]
        self.run(label + "-configure", "cmake", "-S", source, "-B", build, *self.flags, *paths, *options)
        self.run(label + "-build", "cmake", "--build", build, "--parallel", "2", "--verbose")
        self.run(label + "-deps", "ninja", "-C", build, "-t", "deps")
        self.run(label + "-commands", "ninja", "-C", build, "-t", "commands")
        return build


def audit_texture_port(build, logs, source):
    """The optional graphics producer uses this private interface from the core archive."""
    units = read(build / "compile_commands.json")
    port = source / "src/texture_port.cpp"
    require(sum(Path(row["file"]) == port for row in units) == 1, "missing texture port implementation")
    deps = (logs / "resources-deps.log").read_text(encoding="utf-8", errors="replace")
    require(shared.embed.normalized(str(port.with_suffix(".hpp"))) in shared.embed.normalized(deps),
            "missing private texture port dependency")


def publish_sdk(work, upstream, installed):
    """Keep the independent consumer prefixes stable while the CPU test moves its own SDK."""
    files = {**upstream, **{"resources/" + path: pin for path, pin in installed.items()}}
    destination = work / "consumer-sdk"
    shutil.copytree(work / "sdk", destination)
    require(inventory(destination) == files, "consumer SDK differs from the installed packages")
    pending = work / "consumer-sdk.pending"
    write(pending, files)
    pending.rename(work / "consumer-sdk.json")
    print("consumer-sdk ready", flush=True)


def audit_map(build, target, profile):
    # The link command can mention a library without extracting any objects
    # from it. Check the actual members recorded by wasm-ld.
    link_map = (build / (target + ".map")).read_text(encoding="utf-8", errors="replace")
    archives = set(re.findall(r"libnova_([A-Za-z0-9_]+)\.a\(", link_map))
    expected = {"runtime"}
    if target in shared.RUNTIME_ONLY:
        require("nova::BindMaintenance(" in link_map and "nova::BeginFrame(" in link_map,
                f"{target} did not exercise frame maintenance")
    else:
        expected.add("resources")
        require("nova::resources::" in link_map, f"{target} did not use Resources")
    if target in shared.SERVICE_APPS:
        expected.add("services")
    if target in shared.BRIDGE_APPS:
        expected.update(("world", "world_resources"))
        require("nova::world::" in link_map, f"{target} did not use World")
    if target in shared.CHANGE_APPS:
        for api in ("EnableChanges", "QueueChange"):
            require(f"nova::resources::{api}(" in link_map, f"{target} missing {api}")
    if target == "worlds":
        expected.add("halo")
        require("nova::halo::" in link_map, "missing Halo")
    require(archives == expected, f"unexpected {target} link: {archives} != {expected}")
    if profile == "ship":
        require("nova::halo::Inspect(" not in link_map and "nova::halo::Write(" not in link_map,
                "Halo development symbols leaked")


def audit(build, tools, profile, hidden, prefixes):
    db = read(build / "compile_commands.json")
    units = {Path(row["file"]).name for row in db}
    headers = {"include_resources.cpp", "include_resources_change.cpp"}
    if profile == "core":
        require(units == headers, "expected independent core headers only")
    else:
        headers.update(("include_world_resources_bridge.cpp", "include_world_draw.cpp"))
        require(headers.issubset(units), "missing independent public header compilations")
    require(all("-fno-exceptions" in row["command"] and "-fno-rtti" in row["command"] for row in db),
            "invalid Web compile settings")
    evidence = "".join((tools.logs / f"{profile}-{kind}.log").read_text(encoding="utf-8", errors="replace")
                       for kind in ("deps", "commands"))
    normalized = shared.embed.normalized(evidence)
    for root in hidden:
        require(shared.embed.normalized(str(root)) + "/" not in normalized, f"hidden path used: {root}")
    if profile == "core":
        return
    for prefix in prefixes:
        for archive in (prefix / "lib").glob("*.a"):
            require(shared.embed.normalized(str(archive)) in normalized, f"missing link to {archive}")
    for target in APPLICATIONS:
        audit_map(build, target, profile)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("sdk", "data", "invalid", "emscripten", "cache", "node", "out"):
        parser.add_argument("--" + name, required=True, type=Path)
    args = parser.parse_args()
    require(args.out.is_absolute(), "--out must be absolute")
    for key, path in vars(args).items():
        setattr(args, key, path.resolve(strict=key != "out"))
    work = args.out
    require(not any(work.is_relative_to(root) for root in
                    (shared.ROOT, args.sdk, args.data, args.invalid, args.cache, args.emscripten)),
            "choose a fresh output directory outside the checkout and inputs")
    work.mkdir(parents=True)
    provider, project = work / "provider", work / "project"
    prefixes = relocated_sdk(args.sdk, work)
    inputs = {"provider": shared.stage_provider(provider), "application": shared.stage_application(project),
              "sdk": inventory(work / "sdk"), "data": digest(args.data / "argv.json"),
              "invalid": digest(args.invalid / "argv.json"), "web": digest(Path(__file__)),
              "shared": digest(Path(shared.__file__))}
    write(work / "inputs.json", inputs)
    tools = WasmBuild(args)
    base = {"NovaRuntime": prefixes["runtime"], "NovaWorld": prefixes["world"]}
    source = provider / "engine/asset/library"
    library = tools.compile("resources", source, base, "-DNOVA_RESOURCES_WORLD=ON")
    audit_texture_port(library, tools.logs, source)
    original = work / "install"
    tools.run("install", "cmake", "--install", library, "--prefix", original)
    installed = work / "sdk/resources"
    original.rename(installed)
    installed_files = inventory(installed)
    require({f for f in installed_files if f.startswith("include/")} ==
            {"include/nova/resources.hpp", "include/nova/resources_change.hpp",
             "include/nova/world_resources_bridge.hpp"},
            "unexpected installed resource headers")
    for archive in ("libnova_resources.a", "libnova_world_resources.a"):
        require(installed_files["lib/" + archive] == digest(library / archive), f"wrong archive: {archive}")
    write(work / "installed.json", installed_files)
    provider.rename(work / "archived-provider")
    library.rename(work / "archived-library")

    hidden = (shared.ROOT, args.sdk, provider, library, original, work / "consumer-sdk")
    core = tools.compile("core", project, {"NovaRuntime": prefixes["runtime"], "NovaResources": installed},
                         "-DNOVA_CHECK_RESOURCES_ONLY=ON")
    optional = tuple(prefix for name, prefix in prefixes.items() if name != "runtime")
    audit(core, tools, "core", hidden + optional, ())
    core.rename(work / "archived-core")
    # The public header probe also checks the package's texture port version
    # and the Uploading phase before any independent project consumes it.
    publish_sdk(work, inputs["sdk"], installed_files)

    # Link maps and compile records are retained outside the browser deployment.
    audit_script = work / "map.cmake"
    audit_script.write_text('add_link_options("-Wl,-Map,$<TARGET_PROPERTY:NAME>.map")\n', encoding="utf-8")
    reports = {}
    for profile in ("dev", "ship"):
        development = profile == "dev"
        packages = dict(base, NovaModules=prefixes["services"], NovaResources=installed,
                        NovaHalo=prefixes["dev" if development else "shipping"])
        build = tools.compile(profile, project, packages,
                              f"-DCMAKE_PROJECT_INCLUDE={audit_script.as_posix()}",
                              "-DNOVA_CONSUMER_DEVELOPMENT=" + ("ON" if development else "OFF"))
        other = prefixes["shipping" if development else "dev"]
        audit(build, tools, profile, hidden + (other,), packages.values())
        reports[profile] = prepare_site(work / profile / "site", build, profile, args.data, args.invalid)
        build.rename(work / ("archived-" + profile))
    require(inventory(installed) == installed_files, "installed Resources changed")
    require(inventory(project) == inputs["application"], "project changed during build")
    project.rename(work / "archived-project")
    (work / "sdk").rename(work / "archived-sdk")
    failures = []
    for profile, plan in reports.items():
        site = work / profile / "site"
        try:
            reports[profile] = run_node(tools.run, site, args.node, profile, plan)
            write(work / profile / "results.json", reports[profile])
        except RuntimeError as error:
            failures.append(str(error))
    require(not failures, "\n".join(failures))
    manifest = work / "consumer-sdk.json"
    require(inventory(work / "consumer-sdk") == read(manifest) == inventory(work / "archived-sdk"),
            "consumer SDK changed during execution")
    write(work / "results.json", {"host": "node", "browser": "not run", "gpu": "not run",
                                  "inputs": digest(work / "inputs.json"), "consumerSdk": digest(manifest),
                                  "profiles": reports})
    print("resources_web_node=ok")


if __name__ == "__main__":
    main()

"""Audit the offline consumer against each relocated release SDK."""
import argparse
from pathlib import Path
import re
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="absolute VS 2022 installation root instead of vswhere")
    args = parser.parse_args()
    repo = args.repo.resolve(strict=True)
    build = args.build.resolve(strict=True)
    work = args.work.resolve()
    sys.path.insert(0, str(repo / "tests/library"))
    from embed.run_isolated import Run, digest, require, write_json
    require(args.work.is_absolute() and not work.is_relative_to(repo) and not work.is_relative_to(build),
            "use a fresh external work directory")
    work.mkdir(parents=True, exist_ok=False)
    run = Run(work, vs_root=args.vs_root)
    compiler = Path(run.env["NOVA_VCVARS"]).parents[2] / "Tools/Llvm/x64/bin"
    source = build / "consumer"
    sys.path.insert(0, str(repo / "scripts"))
    from check_docs import cpp_violations
    for path in (source / "host.cpp", source / "native.cpp"):
        violations = list(cpp_violations(path.name, path.read_text(encoding="utf-8")))
        require(not violations, f"project STL boundary violation {violations}")
    require(list(cpp_violations("negative.cpp", "#include <vector>\nstd::vector<int> entries;\n")),
            "negative STL example was not detected")
    require(not list(cpp_violations("positive.cpp", "#include <atomic>\nstd::atomic<int> count;\n")),
            "primitive rejected")
    fmt = repo / ".clang-format"
    tidy = repo / ".clang-tidy"
    run("clang-version", compiler / "clang-tidy.exe", "--version")
    run("format", compiler / "clang-format.exe", f"-style=file:{fmt.as_posix()}", "--dry-run", "--Werror",
        source / "host.cpp", source / "native.cpp")
    headers = []
    for name in ("native", "managed"):
        include = build / ("SDK " + name) / "include"
        for path in sorted(include.rglob("*")):
            if not path.is_file():
                continue
            relative = path.relative_to(include).as_posix()
            headers.append((name, relative))
            unit = work / f"{name}-{path.stem}.cpp"
            unit.write_text(f"#include <{relative}>\n", encoding="utf-8")
            run(unit.stem + "-header", "cl", "/nologo", "/W4", "/WX", "/std:c++20", "/permissive-", "/utf-8",
                "/c", "/EHs-c-", "/GR-", f"/I{include}", unit, f"/Fo{unit.with_suffix('.obj')}")
        files = [source / "host.cpp"]
        defines = []
        if name == "native":
            files += [source / "native.cpp"]
        else:
            defines.append("-DNOVA_DESKTOP_CORECLR=1")
        run(name + "-tidy", compiler / "clang-tidy.exe", f"--config-file={tidy}", "--warnings-as-errors=*",
            *files, "--", "-std=c++20", "-fms-compatibility", "-fms-extensions", "-fno-rtti", "-fno-exceptions",
            "-I", include, *defines)
        linked = (build / name / (name + ".map")).read_text("utf-8", errors="replace")
        require("NovaLangBind" in linked and "nova_language" in linked and "nova_halo" in linked and
                "nova_runtime" in linked and ("nova_coreclr" in linked) == (name == "managed"),
                f"unexpected archive map for {name}")
        forbidden = re.compile(r"(?:nova_(?:trace|session|probe|ui|graphics)|dascript|nanoaot)", re.I)
        require(not forbidden.search(linked), "unexpected development or legacy library")
        dependencies = (build / "logs" / (name + "-build.log")).read_text("utf-8", errors="replace").casefold()
        require("hostfxr.h" not in dependencies and "coreclr_delegates.h" not in dependencies,
                "private host headers reached the consumer")
    evidence = work / "summary.json"
    write_json(evidence, {"headers": headers, "checks": digest(work / "commands.jsonl"),
                          "source": digest(build / "sources.json"), "format": digest(fmt), "tidy": digest(tidy)})
    print(len(headers), digest(evidence))


if __name__ == "__main__":
    main()

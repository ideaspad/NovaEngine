"""QA-01 local build orchestration: asset_baker + project_builder + headless runner."""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import sys
from typing import Any

from .runner import (
    audit_link_map,
    audit_native_pe_imports,
    audit_wasm_imports,
    build_toolchain_env,
    run_argv,
)

REPO_ROOT = Path(__file__).resolve().parents[3]
BAKER_CLI = REPO_ROOT / "tools" / "asset_baker" / "baker.py"
BUILDER_CLI = REPO_ROOT / "tools" / "project_builder" / "nova_build.py"
AUTHORING_CMAKE_DIR = REPO_ROOT / "tests" / "authoring"
EM_TOOLCHAIN = Path("F:/emsdk/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake")


class QaBuildError(RuntimeError):
    def __init__(self, step: str, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(f"[{step}] {code}: {message}")
        self.step = step
        self.code = code
        self.message = message
        self.details = details or {}


RETIRED_EXPORT_TARGETS = frozenset({"windows", "minigame_wx", "minigame_tt", "wechat", "douyin"})


def run_headless_build(
    *,
    project_dir: Path,
    out_dir: Path,
    targets: tuple[str, ...] = ("native", "wasm"),
    export_target: str = "web",
    export_profile: str = "release-2d-web-static",
    cook_profile: str = "web_webgl2",
    fail_cook: bool = False,
    fail_export_stage: str | None = None,
) -> dict[str, Any]:
    """Run clean local QA-01 build pipeline with staging and atomic publication.

    If ANY step (asset cook, project export/validate, headless runner build, or link/import audit)
    fails, QaBuildError is raised and out_dir is NOT published.
    """
    if export_target in RETIRED_EXPORT_TARGETS:
        raise QaBuildError(
            "00_preflight",
            "retired_target_adr0020",
            f"Export target '{export_target}' retired under ADR-0020; use --export-target web",
            {"exportTarget": export_target, "adr": "ADR-0020", "recommendedTarget": "web"},
        )
    if export_profile.startswith("release-2d-minigame-"):
        raise QaBuildError(
            "00_preflight",
            "retired_profile_adr0020",
            f"Export profile '{export_profile}' retired under ADR-0020; migrate to 'release-2d-web-static' or 'release-2d-web-source'",
            {"exportProfile": export_profile, "adr": "ADR-0020"},
        )
    project = project_dir.resolve()
    out = out_dir.resolve()
    if out.is_relative_to(REPO_ROOT):
        raise QaBuildError("00_preflight", "in_repo_output", "output directory must be outside repository")

    staging = out.parent / f".{out.name}.staging"
    if staging.exists():
        shutil.rmtree(staging)
    staging.mkdir(parents=True, exist_ok=True)
    logs_dir = staging / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)
    env = build_toolchain_env(staging / "tmp")
    (staging / "tmp").mkdir(parents=True, exist_ok=True)

    def logged(step: str, argv: list[str], cwd: Path) -> tuple[int, str, str]:
        rc, stdout, stderr = run_argv(argv, cwd=cwd, env=env, timeout=360)
        (logs_dir / f"{step}.log").write_text(
            f"argv: {json.dumps(argv)}\nexit: {rc}\n--- stdout ---\n{stdout}\n--- stderr ---\n{stderr}\n",
            encoding="utf-8",
            newline="\n",
        )
        return rc, stdout, stderr

    try:
        # Step 1: Cook assets via tools/asset_baker/baker.py.
        assets_src = project / "assets_src"
        if not assets_src.is_dir():
            raise QaBuildError("01_asset_cook", "missing_assets_src", f"missing {assets_src}")
        cooked_dir = staging / "cooked_assets"
        cache_dir = staging / "baker_cache"
        cook_argv = [
            sys.executable, "-B", str(BAKER_CLI), "cook", str(assets_src),
            "--output", str(cooked_dir),
            "--cache", str(cache_dir),
            "--profile", cook_profile,
        ]
        if fail_cook:
            cook_argv.append("--fail-last")
        rc, out_txt, err_txt = logged("01_asset_cook", cook_argv, REPO_ROOT)
        if rc != 0:
            raise QaBuildError(
                "01_asset_cook",
                "asset_cook_failed",
                "tools/asset_baker/baker.py returned non-zero",
                {"exitCode": rc, "stderr": err_txt.strip()[-1000:], "stdout": out_txt.strip()[-1000:]},
            )
        cook_report = json.loads(out_txt.strip().splitlines()[-1])

        # Step 2: Export & validate package via tools/project_builder/nova_build.py.
        export_dir = staging / "exported_package"
        exp_argv = [
            sys.executable, "-B", str(BUILDER_CLI), "export",
            "--project", str(project),
            "--target", export_target,
            "--profile", export_profile,
            "--out", str(export_dir),
        ]
        if fail_export_stage:
            exp_argv.extend(["--fail-at-stage", fail_export_stage])
        rc, out_txt, err_txt = logged("02_project_export", exp_argv, REPO_ROOT)
        if rc != 0:
            raise QaBuildError(
                "02_project_export",
                "project_export_failed",
                "tools/project_builder/nova_build.py export returned non-zero",
                {"exitCode": rc, "stderr": err_txt.strip()[-1000:]},
            )
        export_report = json.loads(out_txt)
        manifest_path = export_dir / "build-manifest.json"

        val_argv = [
            sys.executable, "-B", str(BUILDER_CLI), "validate",
            "--manifest", str(manifest_path),
            "--strict-licenses",
        ]
        rc, out_txt, err_txt = logged("03_project_validate", val_argv, REPO_ROOT)
        if rc != 0:
            raise QaBuildError(
                "03_project_validate",
                "manifest_validate_failed",
                "build-manifest.json failed validation",
                {"exitCode": rc, "stderr": err_txt.strip()[-1000:], "stdout": out_txt.strip()[-1000:]},
            )
        validate_report = json.loads(out_txt)

        # Step 3: Build headless nova_qa_runner & nova_qa_purity_probe for requested targets + link/import audit.
        runner_results: dict[str, Any] = {}
        for abi in targets:
            if abi not in ("native", "wasm"):
                raise QaBuildError("04_runner_build", "unsupported_target", f"unsupported runner target: {abi}")
            is_wasm = abi == "wasm"
            bdir = staging / f"runner_{abi}"
            cfg_argv = ["cmake", "-G", "Ninja", "-S", str(AUTHORING_CMAKE_DIR), "-B", str(bdir),
                        "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]
            if is_wasm:
                tc_root_raw = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
                tc_em_cmake = (
                    Path(tc_root_raw) / "emsdk" / "install" / "emscripten" / "cmake" / "Modules" / "Platform" / "Emscripten.cmake"
                    if tc_root_raw else None
                )
                if tc_em_cmake is not None and tc_em_cmake.is_file():
                    cfg_argv.append(f"-DCMAKE_TOOLCHAIN_FILE={tc_em_cmake.as_posix()}")
                elif EM_TOOLCHAIN.is_file():
                    cfg_argv.append(f"-DCMAKE_TOOLCHAIN_FILE={EM_TOOLCHAIN.as_posix()}")
                else:
                    cfg_argv = ["emcmake", *cfg_argv]
            else:
                cfg_argv.extend(["-DCMAKE_CXX_COMPILER=g++", "-DCMAKE_C_COMPILER=gcc"])

            rc, out_txt, err_txt = logged(f"04_cmake_cfg_{abi}", cfg_argv, staging)
            if rc != 0:
                raise QaBuildError(f"04_cmake_cfg_{abi}", "cmake_configure_failed",
                                   f"cmake configure failed for {abi}", {"stderr": (err_txt + out_txt)[-1500:]})

            build_argv = [
                "cmake", "--build", str(bdir),
                "--target", "nova_qa_runner", "nova_qa_purity_probe",
                "--parallel", "6",
            ]
            rc, out_txt, err_txt = logged(f"05_cmake_build_{abi}", build_argv, staging)
            if rc != 0:
                raise QaBuildError(f"05_cmake_build_{abi}", "cmake_build_failed",
                                   f"cmake build failed for {abi}", {"stderr": (err_txt + out_txt)[-1500:]})

            ext = ".js" if is_wasm else ".exe"
            runner_bin = bdir / "bin" / f"nova_qa_runner{ext}"
            purity_bin = bdir / "bin" / f"nova_qa_purity_probe{ext}"
            map_audit = audit_link_map(bdir / "nova_qa_runner.map")
            if not map_audit["ok"]:
                raise QaBuildError(
                    f"06_link_audit_{abi}",
                    "forbidden_graphics_link",
                    f"nova_qa_runner linked forbidden libraries: {map_audit['forbiddenMatches']}",
                    map_audit,
                )

            if not is_wasm:
                imp_audit = audit_native_pe_imports(runner_bin, cwd=staging, env=env)
                if not imp_audit["ok"]:
                    raise QaBuildError(
                        "06_pe_import_audit",
                        "unexpected_pe_imports",
                        f"native nova_qa_runner imports must be KERNEL32.dll + msvcrt.dll only, got {imp_audit['dlls']}",
                        imp_audit,
                    )
                purity_rc, purity_out, purity_err = logged("07_purity_native", [str(purity_bin)], staging)
            else:
                imp_audit = audit_wasm_imports(bdir / "bin" / "nova_qa_runner.wasm", cwd=staging, env=env)
                if not imp_audit["ok"]:
                    raise QaBuildError(
                        "06_wasm_import_audit",
                        "unexpected_wasm_imports",
                        f"wasm nova_qa_runner imports violated allowlist: {imp_audit}",
                        imp_audit,
                    )
                purity_rc, purity_out, purity_err = logged("07_purity_wasm", ["node", str(purity_bin)], staging)

            if purity_rc != 0 or "NOVA_QA_PURITY ok leaks=0" not in purity_out:
                raise QaBuildError(
                    f"07_purity_{abi}",
                    "purity_probe_failed",
                    f"purity probe failed on {abi}",
                    {"exitCode": purity_rc, "stdout": purity_out, "stderr": purity_err},
                )

            # Copy final runnable artifacts to a clean published bin/<abi>/ directory inside staging.
            pub_bin_dir = staging / "bin" / abi
            pub_bin_dir.mkdir(parents=True, exist_ok=True)
            shutil.copy2(runner_bin, pub_bin_dir / runner_bin.name)
            shutil.copy2(purity_bin, pub_bin_dir / purity_bin.name)
            shutil.copy2(bdir / "nova_qa_runner.map", pub_bin_dir / "nova_qa_runner.map")
            if is_wasm:
                shutil.copy2(bdir / "bin" / "nova_qa_runner.wasm", pub_bin_dir / "nova_qa_runner.wasm")
                shutil.copy2(bdir / "bin" / "nova_qa_purity_probe.wasm", pub_bin_dir / "nova_qa_purity_probe.wasm")

            runner_results[abi] = {
                "runnerPath": str((out / "bin" / abi / runner_bin.name).resolve()),
                "purityPath": str((out / "bin" / abi / purity_bin.name).resolve()),
                "linkMapAudit": map_audit,
                "importAudit": imp_audit,
                "purityOutput": purity_out.strip(),
            }

        proj_cfg = json.loads((project / "nova.project.json").read_text(encoding="utf-8"))
        summary = {
            "ok": True,
            "projectName": proj_cfg.get("projectName", project.name),
            "buildIdentity": proj_cfg.get("buildIdentity", export_report.get("buildId", "unknown")),
            "cookReport": cook_report,
            "exportReport": {
                "target": export_target,
                "profile": export_profile,
                "stagesCompleted": export_report.get("stagesCompleted"),
                "buildId": export_report.get("buildId"),
            },
            "validateReport": {"ok": validate_report.get("ok"), "warningCount": len(validate_report.get("warnings", []))},
            "runners": runner_results,
            "publishedDir": str(out),
        }
        (staging / "qa-build-manifest.json").write_text(
            json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n"
        )

        # Atomic publication: remove prior out_dir only after staging succeeded completely.
        if out.exists():
            shutil.rmtree(out)
        out.parent.mkdir(parents=True, exist_ok=True)
        staging.rename(out)
        return summary
    except BaseException:
        # Never publish a partial build on failure; leave staging cleaned up and out_dir untouched.
        if staging.exists():
            shutil.rmtree(staging, ignore_errors=True)
        raise

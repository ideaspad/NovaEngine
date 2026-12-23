"""Subprocess/CLI host boundary for P12 native VFX compiler (NEF1 v1).

Strictly follows docs/architecture/presentation/effect-cook.md §1-3.
Python MUST NOT duplicate native VFX compiler semantics (no JSON reordering,
no default filling, no particle math). Raw UTF-8 effect source bytes are passed
verbatim to the isolated native host tool for scan, compile, and readback verify.
"""
from __future__ import annotations

from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
from typing import Sequence

from .catalog import (
    KIND_EFFECT,
    KIND_MATERIAL,
    KIND_TEXTURE,
    VALID_KINDS,
    decode_and_validate_catalog,
    format_guid,
    parse_guid_u64,
    unwrap_nbl1,
    wrap_nbl1,
)
from .registry import CookError, canonical, digest, document

EFFECT_HOST_PROTOCOL_VERSION = 1
PROTOCOL_MANIFEST = "manifest"
PROTOCOL_P12_CLI = "p12_cli"
VALID_PROTOCOLS = frozenset({PROTOCOL_MANIFEST, PROTOCOL_P12_CLI})

NEF1_MAGIC = b"NEF1"
NEF1_VERSION = 1
NEF1_HEADER_SIZE = 144

# NEF1 v1 header (144 bytes) + 9 contiguous section row strides (effect-cook.md §2).
NEF1_HEADER_FIXED = struct.Struct("<4sHHIHBBQQIHBB6I18IQ")  # 144 bytes
NEF1_SECTION_SPECS = (
    ("G", 24),
    ("N", 80),
    ("B", 16),
    ("E", 16),
    ("K", 8),
    ("O", 32),
    ("H", 24),
    ("D", 16),
    ("V", 40),
)
NEF1_DEP_STRUCT = struct.Struct("<QIHH")  # 16 bytes
NEF1_OUTPUT_STRUCT = struct.Struct("<HBBiHHiIIHHI")  # 32 bytes


@dataclass(frozen=True)
class EffectCompilerTool:
    """Configuration for the P12 native effect compiler host executable."""
    executable: Path
    build_digest: str
    protocol_version: int = EFFECT_HOST_PROTOCOL_VERSION
    timeout_sec: float = 60.0
    command_prefix: tuple[str, ...] = ()
    protocol: str = PROTOCOL_MANIFEST
    use_test_reflection: bool = False

    def __post_init__(self) -> None:
        if self.protocol not in VALID_PROTOCOLS:
            raise CookError("effect_tool_invalid_protocol", protocol=self.protocol)

    @classmethod
    def for_p12_cli(
        cls,
        executable: Path | str,
        *,
        build_digest: str = "",
        command_prefix: tuple[str, ...] = (),
        timeout_sec: float = 60.0,
        use_test_reflection: bool = False,
    ) -> "EffectCompilerTool":
        """Construct a verified hook targeting P12's native nova_vfx_cook_cli binary."""
        exe_path = Path(executable).resolve()
        if not exe_path.is_file():
            raise CookError("effect_tool_missing_executable", path=str(exe_path))
        actual_sha = digest(exe_path.read_bytes())
        if build_digest and build_digest != actual_sha:
            raise CookError(
                "effect_tool_digest_mismatch",
                action="init",
                expected=build_digest,
                actual=actual_sha,
            )
        return cls(
            executable=exe_path,
            build_digest=build_digest or actual_sha,
            protocol_version=EFFECT_HOST_PROTOCOL_VERSION,
            timeout_sec=timeout_sec,
            command_prefix=tuple(command_prefix),
            protocol=PROTOCOL_P12_CLI,
            use_test_reflection=use_test_reflection,
        )

    def command_for(self, action: str, request_path: Path) -> list[str]:
        return [*self.command_prefix, str(self.executable), action, str(request_path)]


@dataclass(frozen=True)
class EffectDependencyRef:
    guid: int
    variant: int
    kind: int
    usage: str
    field_path: str
    byte_offset: int

    @property
    def key(self) -> tuple[int, int]:
        return (self.guid, self.variant)


@dataclass(frozen=True)
class EffectScanResult:
    source_sha256: str
    dependencies: tuple[EffectDependencyRef, ...]
    diagnostics: tuple[dict, ...]


@dataclass(frozen=True)
class EffectCompileResult:
    nef1_body: bytes
    nbl1_payload: bytes
    body_sha256: str
    dependency_keys: tuple[tuple[int, int], ...]
    excluded_candidates: tuple[dict, ...]
    diagnostics: tuple[dict, ...]


@dataclass(frozen=True)
class EffectReadbackResult:
    verified: bool
    catalog_sha256: str
    payload_sha256: str
    diagnostics: tuple[dict, ...]


def _safe_workdir_file(workdir: Path, rel_path: str, *, code: str = "effect_tool_path_escape") -> Path:
    """Resolve a relative path strictly inside workdir without symlinks or traversal."""
    if not isinstance(rel_path, str) or not rel_path or "\x00" in rel_path or rel_path.startswith(("/", "\\")):
        raise CookError(code, path=rel_path)
    parts = Path(rel_path).parts
    if any(p in ("", ".", "..") for p in parts) or ":" in rel_path:
        raise CookError(code, path=rel_path)
    base = workdir.resolve()
    candidate = (base / rel_path)
    # Check each path component for symlinks before resolving.
    cur = base
    for part in parts:
        cur = cur / part
        if cur.is_symlink():
            raise CookError(code, path=rel_path, reason="symlink_forbidden")
    resolved = candidate.resolve()
    if not resolved.is_relative_to(base) or resolved == base or not resolved.is_file():
        raise CookError(code, path=rel_path)
    return resolved


def validate_nef1_envelope(nef1_body: bytes) -> dict:
    """Structural container validation of NEF1 v1 body (effect-cook.md §2-3).

    Checks fixed header, 9 contiguous section spans, exact total length, and
    strictly ascending D (dependency) table keys. Does NOT duplicate native VFX
    simulation/compiler semantics.
    """
    if len(nef1_body) < NEF1_HEADER_SIZE:
        raise CookError("nef1_truncated_header", size=len(nef1_body))
    unpacked = NEF1_HEADER_FIXED.unpack_from(nef1_body, 0)
    magic, body_ver, hdr_len, body_bytes, src_schema, quality_tier, clock = unpacked[:7]
    eff_guid, default_seed = unpacked[7], unpacked[8]
    variant, step_hz, mode, recovery = unpacked[9], unpacked[10], unpacked[11], unpacked[12]
    feature_bits, max_alive, max_hist, max_parent_ev, max_cascade, hdr_res0 = unpacked[13:19]
    sec_pairs = unpacked[19:37]
    hdr_res1 = unpacked[37]

    if magic != NEF1_MAGIC:
        raise CookError("nef1_bad_magic", magic=magic.hex())
    if body_ver != NEF1_VERSION or hdr_len != NEF1_HEADER_SIZE:
        raise CookError("nef1_invalid_header", bodyVersion=body_ver, headerSize=hdr_len)
    if body_bytes != len(nef1_body):
        raise CookError("nef1_length_mismatch", declared=body_bytes, actual=len(nef1_body))
    if src_schema != 2 or eff_guid == 0 or step_hz == 0:
        raise CookError("nef1_invalid_metadata", schema=src_schema, guid=f"{eff_guid:016x}", stepHz=step_hz)
    if quality_tier > 3 or clock != 0 or mode > 2 or recovery != 1:
        raise CookError("nef1_invalid_modes", qualityTier=quality_tier, clock=clock, mode=mode, recovery=recovery)
    if hdr_res0 != 0 or hdr_res1 != 0 or (feature_bits & ~0xF):
        raise CookError("nef1_invalid_reserved_or_features", featureBits=feature_bits, reserved=[hdr_res0, hdr_res1])

    cursor = NEF1_HEADER_SIZE
    sections: dict[str, tuple[int, int]] = {}
    for idx, (name, stride) in enumerate(NEF1_SECTION_SPECS):
        off = sec_pairs[idx * 2]
        cnt = sec_pairs[idx * 2 + 1]
        if off != cursor or off > body_bytes or cnt > (body_bytes - off) // stride:
            raise CookError(
                "nef1_section_bounds",
                section=name,
                offset=off,
                expectedOffset=cursor,
                count=cnt,
                stride=stride,
                total=body_bytes,
            )
        cursor = off + cnt * stride
        sections[name] = (off, cnt)

    if cursor != body_bytes:
        raise CookError("nef1_trailing_bytes", consumed=cursor, total=body_bytes)

    n_cnt = sections["N"][1]
    g_cnt = sections["G"][1]
    b_cnt = sections["B"][1]
    e_cnt = sections["E"][1]
    k_cnt = sections["K"][1]
    o_off, o_cnt = sections["O"]
    h_cnt = sections["H"][1]
    d_off, d_cnt = sections["D"]
    v_cnt = sections["V"][1]

    if not (1 <= n_cnt <= 16 and 1 <= g_cnt <= n_cnt
            and b_cnt <= 8 * n_cnt and e_cnt <= n_cnt and k_cnt <= 8 * n_cnt
            and n_cnt <= o_cnt <= 4 * n_cnt and h_cnt <= o_cnt
            and d_cnt <= 2 * o_cnt and o_cnt <= v_cnt <= 3 * o_cnt):
        raise CookError("nef1_section_counts_oob", sections={k: v[1] for k, v in sections.items()})

    # Structural span validation on O (outputs -> V, D, H, N indices).
    v_cursor = 0
    for i in range(o_cnt):
        (node_row, o_kind, canvas, _order, mat_d, tex_d, hist_row,
         v_start, v_span_cnt, _sort_rule, _param_src, _pkg_paths) = NEF1_OUTPUT_STRUCT.unpack_from(
            nef1_body, o_off + i * 32
        )
        if node_row >= n_cnt or o_kind > 1 or canvas != 0:
            raise CookError("nef1_output_invalid", row=i, nodeRow=node_row, kind=o_kind)
        if mat_d >= d_cnt or tex_d >= d_cnt:
            raise CookError("nef1_output_dep_oob", row=i, matDep=mat_d, texDep=tex_d, depCount=d_cnt)
        if o_kind == 0 and hist_row != -1:
            raise CookError("nef1_quad_invalid_history", row=i, historyRow=hist_row)
        if o_kind == 1 and not (0 <= hist_row < h_cnt):
            raise CookError("nef1_trail_history_oob", row=i, historyRow=hist_row, historyCount=h_cnt)
        if v_start != v_cursor or v_start > v_cnt or v_span_cnt == 0 or v_span_cnt > v_cnt - v_start:
            raise CookError(
                "nef1_output_v_span_oob",
                row=i,
                vStart=v_start,
                expectedVStart=v_cursor,
                vCount=v_span_cnt,
                totalV=v_cnt,
            )
        v_cursor += v_span_cnt
    if v_cursor != v_cnt:
        raise CookError("nef1_unconsumed_variants", consumed=v_cursor, total=v_cnt)

    deps: list[tuple[int, int, int]] = []
    prev_key = None
    for i in range(d_cnt):
        dg, dv, dk, d_res = NEF1_DEP_STRUCT.unpack_from(nef1_body, d_off + i * 16)
        if dg == 0 or dk not in VALID_KINDS or d_res != 0:
            raise CookError("nef1_invalid_dependency_row", row=i, guid=f"{dg:016x}", kind=dk)
        if prev_key is not None and (dg, dv) <= prev_key:
            raise CookError("nef1_unsorted_dependencies", row=i, guid=f"{dg:016x}", variant=dv)
        prev_key = (dg, dv)
        deps.append((dg, dv, dk))

    return {
        "guid": eff_guid,
        "variant": variant,
        "quality_tier": quality_tier,
        "step_hz": step_hz,
        "mode": mode,
        "feature_bits": feature_bits,
        "sections": sections,
        "dependencies": tuple(deps),
    }


def _invoke_host_tool(
    tool: EffectCompilerTool,
    action: str,
    request_payload: dict,
    workdir: Path,
) -> dict:
    """Invoke the P12 native host CLI in an isolated workdir and validate its response."""
    request_path = workdir / "request.json"
    response_path = workdir / "response.json"
    request_payload = dict(request_payload)
    request_payload["protocolVersion"] = tool.protocol_version
    request_payload["expectedCompilerBuildDigest"] = tool.build_digest
    request_payload["responsePath"] = "response.json"
    request_path.write_bytes(canonical(request_payload) + b"\n")

    cmd = tool.command_for(action, request_path)
    try:
        proc = subprocess.run(
            cmd,
            cwd=str(workdir),
            capture_output=True,
            timeout=tool.timeout_sec,
            check=False,
        )
    except subprocess.TimeoutExpired as exc:
        raise CookError("effect_tool_timeout", action=action, timeoutSec=tool.timeout_sec) from exc
    except OSError as exc:
        raise CookError("effect_tool_launch_failed", action=action, reason=str(exc)) from exc

    resp: dict | None = None
    if response_path.is_file() and not response_path.is_symlink():
        try:
            resp = document(response_path.read_bytes(), "response.json")
        except CookError:
            resp = None

    if proc.returncode != 0:
        diag = resp.get("diagnostics", []) if isinstance(resp, dict) else []
        stderr = proc.stderr.decode("utf-8", errors="replace").strip()[:2000]
        raise CookError(
            "effect_tool_failed",
            action=action,
            exitCode=proc.returncode,
            diagnostics=diag,
            stderr=stderr,
        )

    if resp is None:
        raise CookError("effect_tool_missing_response", action=action)

    if resp.get("protocolVersion") != tool.protocol_version:
        raise CookError(
            "effect_tool_protocol_mismatch",
            action=action,
            expected=tool.protocol_version,
            actual=resp.get("protocolVersion"),
        )
    if resp.get("compilerBuildDigest") != tool.build_digest:
        raise CookError(
            "effect_tool_digest_mismatch",
            action=action,
            expected=tool.build_digest,
            actual=resp.get("compilerBuildDigest"),
        )
    if resp.get("ok") is not True:
        raise CookError(
            "effect_tool_rejected",
            action=action,
            diagnostics=resp.get("diagnostics", []),
        )
    return resp


def _verify_p12_cli_binary_digest(tool: EffectCompilerTool, action: str) -> None:
    exe = Path(tool.executable)
    if not exe.is_file():
        raise CookError("effect_tool_missing_executable", action=action, path=str(exe))
    actual_sha = digest(exe.read_bytes())
    if not tool.build_digest or actual_sha != tool.build_digest:
        raise CookError(
            "effect_tool_digest_mismatch",
            action=action,
            expected=tool.build_digest,
            actual=actual_sha,
        )


def _invoke_p12_cli(
    tool: EffectCompilerTool,
    action: str,
    cli_args: list[str],
    workdir: Path,
) -> dict:
    """Invoke P12 native nova_vfx_cook_cli and parse its JSON stdout/stderr contract."""
    _verify_p12_cli_binary_digest(tool, action)
    cmd = [*tool.command_prefix, str(tool.executable), action, *cli_args]
    try:
        proc = subprocess.run(
            cmd,
            cwd=str(workdir),
            capture_output=True,
            timeout=tool.timeout_sec,
            check=False,
        )
    except subprocess.TimeoutExpired as exc:
        raise CookError("effect_tool_timeout", action=action, timeoutSec=tool.timeout_sec) from exc
    except OSError as exc:
        raise CookError("effect_tool_launch_failed", action=action, reason=str(exc)) from exc

    stderr_text = proc.stderr.decode("utf-8", errors="replace").strip()
    stdout_text = proc.stdout.decode("utf-8", errors="replace").strip()

    if proc.returncode != 0:
        diags: list[dict] = []
        if stderr_text:
            for line in stderr_text.splitlines():
                line = line.strip()
                if not line:
                    continue
                try:
                    parsed = json.loads(line)
                    if isinstance(parsed, dict):
                        diags.append(parsed)
                except ValueError:
                    pass
        raise CookError(
            "effect_tool_failed",
            action=action,
            exitCode=proc.returncode,
            diagnostics=diags,
            stderr=stderr_text[:2000],
        )

    if not stdout_text:
        raise CookError("effect_tool_missing_response", action=action)
    try:
        resp = document(stdout_text.encode("utf-8"), f"p12_cli:{action}:stdout")
    except CookError as exc:
        raise CookError("effect_tool_invalid_response", action=action, stdout=stdout_text[:2000]) from exc

    if resp.get("ok") is not True:
        raise CookError("effect_tool_rejected", action=action, diagnostics=[resp])
    return resp


def scan_effect_source(
    tool: EffectCompilerTool,
    raw_source_bytes: bytes,
    expected_guid: int,
    *,
    work_root: Path,
) -> EffectScanResult:
    """Stage 1: Pass raw UTF-8 effect bytes to P12 native host tool for scan."""
    expected_guid = parse_guid_u64(expected_guid)
    src_sha = digest(raw_source_bytes)
    work_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="p09-effect-scan-", dir=work_root) as tmp:
        workdir = Path(tmp)
        in_dir = workdir / "inputs"
        in_dir.mkdir()
        src_file = in_dir / "source.effect.json"
        src_file.write_bytes(raw_source_bytes)

        if tool.protocol == PROTOCOL_P12_CLI:
            resp = _invoke_p12_cli(tool, "scan", [str(src_file), format_guid(expected_guid)], workdir)
            if resp.get("sourceSha256") != src_sha:
                raise CookError("effect_scan_input_echo_mismatch", expected=src_sha, actual=resp.get("sourceSha256"))
            if resp.get("assetGuid") != format_guid(expected_guid):
                raise CookError("effect_scan_guid_mismatch", expected=format_guid(expected_guid),
                                actual=resp.get("assetGuid"))
            raw_deps = resp.get("deps", [])
            if not isinstance(raw_deps, list):
                raise CookError("effect_scan_invalid_dependencies")
            deps: list[EffectDependencyRef] = []
            for idx, d in enumerate(raw_deps):
                if not isinstance(d, dict):
                    raise CookError("effect_scan_invalid_dependency_entry", index=idx)
                dg = parse_guid_u64(d.get("guid"))
                dk = d.get("kind")
                if isinstance(dk, bool) or dk not in VALID_KINDS:
                    raise CookError("effect_scan_invalid_dependency_entry", index=idx, entry=d)
                usage = "material" if dk == KIND_MATERIAL else "texture" if dk == KIND_TEXTURE else str(dk)
                deps.append(EffectDependencyRef(
                    guid=dg,
                    variant=0,
                    kind=dk,
                    usage=usage,
                    field_path=str(d.get("fieldPath", "")),
                    byte_offset=int(d.get("byteOffset", 0)),
                ))
            deps.sort(key=lambda r: (r.guid, r.variant, r.field_path, r.byte_offset))
            return EffectScanResult(source_sha256=src_sha, dependencies=tuple(deps), diagnostics=())

        req = {
            "action": "scan",
            "expectedGuid": format_guid(expected_guid),
            "inputs": [{
                "role": "source",
                "path": "inputs/source.effect.json",
                "bytes": len(raw_source_bytes),
                "sha256": src_sha,
            }],
        }
        resp = _invoke_host_tool(tool, "scan", req, workdir)
        if resp.get("inputSha256") != src_sha:
            raise CookError("effect_scan_input_echo_mismatch", expected=src_sha, actual=resp.get("inputSha256"))

        raw_deps = resp.get("dependencies", [])
        if not isinstance(raw_deps, list):
            raise CookError("effect_scan_invalid_dependencies")
        deps = []
        for idx, d in enumerate(raw_deps):
            if not isinstance(d, dict):
                raise CookError("effect_scan_invalid_dependency_entry", index=idx)
            dg = parse_guid_u64(d.get("guid"))
            dv = d.get("variant", 0)
            dk = d.get("kind")
            if (isinstance(dv, bool) or not isinstance(dv, int) or not 0 <= dv <= 0xFFFFFFFF
                    or isinstance(dk, bool) or dk not in VALID_KINDS):
                raise CookError("effect_scan_invalid_dependency_entry", index=idx, entry=d)
            deps.append(EffectDependencyRef(
                guid=dg,
                variant=dv,
                kind=dk,
                usage=str(d.get("usage", "")),
                field_path=str(d.get("fieldPath", "")),
                byte_offset=int(d.get("byteOffset", 0)),
            ))
        # Sort stably by (guid, variant, field_path, byte_offset).
        deps.sort(key=lambda r: (r.guid, r.variant, r.field_path, r.byte_offset))
        diags = tuple(resp.get("diagnostics", []))
        return EffectScanResult(source_sha256=src_sha, dependencies=tuple(deps), diagnostics=diags)


def effect_cli_mode(tool: EffectCompilerTool, target_profile: str, capabilities: dict | None = None) -> str:
    """The exact optional switch is also part of the effect cache key."""
    if tool.protocol != PROTOCOL_P12_CLI:
        return ""
    if tool.use_test_reflection:
        return "--test-reflection"
    if capabilities is not None and capabilities.get("computeEnabled") is False:
        return ""
    if target_profile in ("windows_d3d12", "android_vulkan", "ios_metal"):
        return "--live-timed"
    return ""


def compile_effect_source(
    tool: EffectCompilerTool,
    raw_source_bytes: bytes,
    expected_guid: int,
    *,
    target_profile: str,
    quality_tier: int,
    variant: int,
    limits: dict,
    dependencies: Sequence[dict],
    reflection: dict,
    capabilities: dict,
    scan_result: EffectScanResult,
    work_root: Path,
) -> EffectCompileResult:
    """Stage 2: Compile raw effect source via P12 native host tool and verify NEF1 + deps."""
    expected_guid = parse_guid_u64(expected_guid)
    src_sha = digest(raw_source_bytes)
    if src_sha != scan_result.source_sha256:
        raise CookError("effect_source_changed_between_scan_and_compile",
                        guid=format_guid(expected_guid), scanSha=scan_result.source_sha256, compileSha=src_sha)

    sorted_deps = sorted(dependencies, key=lambda d: (parse_guid_u64(d["guid"]), int(d.get("variant", 0))))
    reflection_bytes = canonical(reflection)
    caps_bytes = canonical(capabilities)
    deps_bytes = canonical(sorted_deps)

    work_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="p09-effect-compile-", dir=work_root) as tmp:
        workdir = Path(tmp)
        in_dir = workdir / "inputs"
        in_dir.mkdir()
        src_file = in_dir / "source.effect.json"
        src_file.write_bytes(raw_source_bytes)

        if tool.protocol == PROTOCOL_P12_CLI:
            out_dir = workdir / "outputs"
            out_dir.mkdir()
            out_rel = "outputs/effect.nbl1"
            out_path = workdir / out_rel
            cli_args = [str(src_file), str(out_path), "--tier", str(quality_tier), "--variant", str(variant)]
            mode = effect_cli_mode(tool, target_profile, capabilities)
            if mode:
                cli_args.append(mode)
            resp = _invoke_p12_cli(tool, "compile", cli_args, workdir)
            verified_out = _safe_workdir_file(workdir, out_rel)
            nbl1_payload = verified_out.read_bytes()
            if resp.get("blobBytes") != len(nbl1_payload):
                raise CookError("effect_compile_size_mismatch", expected=resp.get("blobBytes"), actual=len(nbl1_payload))
            actual_env_sha = digest(nbl1_payload)
            if resp.get("envelopeSha256") != actual_env_sha:
                raise CookError("effect_compile_sha_mismatch", expected=resp.get("envelopeSha256"), actual=actual_env_sha)
            nef1_body = unwrap_nbl1(nbl1_payload, guid_hex=format_guid(expected_guid))
            if resp.get("bodyBytes") != len(nef1_body):
                raise CookError("effect_compile_size_mismatch", expected=resp.get("bodyBytes"), actual=len(nef1_body))
            actual_body_sha = digest(nef1_body)
            if resp.get("bodySha256") != actual_body_sha:
                raise CookError("effect_compile_sha_mismatch", expected=resp.get("bodySha256"), actual=actual_body_sha)

            parsed_nef1 = validate_nef1_envelope(nef1_body)
            if parsed_nef1["guid"] != expected_guid:
                raise CookError("effect_compile_guid_mismatch", expected=format_guid(expected_guid),
                                actual=format_guid(parsed_nef1["guid"]))

            scanned_set = {(d.guid, d.variant, d.kind) for d in scan_result.dependencies}
            compiled_set = set(parsed_nef1["dependencies"])
            if scanned_set != compiled_set:
                raise CookError(
                    "effect_dependency_mismatch_between_scan_and_compile",
                    guid=format_guid(expected_guid),
                    scanned=sorted((format_guid(g), v, k) for g, v, k in scanned_set),
                    compiled=sorted((format_guid(g), v, k) for g, v, k in compiled_set),
                )
            dep_keys = tuple(sorted({(g, v) for g, v, _ in compiled_set}))
            return EffectCompileResult(
                nef1_body=nef1_body,
                nbl1_payload=nbl1_payload,
                body_sha256=actual_body_sha,
                dependency_keys=dep_keys,
                excluded_candidates=(),
                diagnostics=(),
            )

        (in_dir / "dependencies.json").write_bytes(deps_bytes)
        (in_dir / "reflection.json").write_bytes(reflection_bytes)
        (in_dir / "capabilities.json").write_bytes(caps_bytes)

        req = {
            "action": "compile",
            "expectedGuid": format_guid(expected_guid),
            "targetProfile": target_profile,
            "qualityTier": quality_tier,
            "variant": variant,
            "limits": limits,
            "inputs": [
                {"role": "source", "path": "inputs/source.effect.json", "bytes": len(raw_source_bytes), "sha256": src_sha},
                {"role": "dependencies", "path": "inputs/dependencies.json", "bytes": len(deps_bytes), "sha256": digest(deps_bytes)},
                {"role": "reflection", "path": "inputs/reflection.json", "bytes": len(reflection_bytes), "sha256": digest(reflection_bytes)},
                {"role": "capabilities", "path": "inputs/capabilities.json", "bytes": len(caps_bytes), "sha256": digest(caps_bytes)},
            ],
        }
        resp = _invoke_host_tool(tool, "compile", req, workdir)
        if resp.get("inputSha256") != src_sha:
            raise CookError("effect_compile_input_echo_mismatch", expected=src_sha, actual=resp.get("inputSha256"))

        out_meta = resp.get("output")
        if not isinstance(out_meta, dict) or not isinstance(out_meta.get("path"), str):
            raise CookError("effect_compile_missing_output", guid=format_guid(expected_guid))
        out_file = _safe_workdir_file(workdir, out_meta["path"])
        nef1_body = out_file.read_bytes()
        if out_meta.get("bytes") != len(nef1_body):
            raise CookError("effect_compile_size_mismatch", expected=out_meta.get("bytes"), actual=len(nef1_body))
        actual_sha = digest(nef1_body)
        if out_meta.get("sha256") != actual_sha:
            raise CookError("effect_compile_sha_mismatch", expected=out_meta.get("sha256"), actual=actual_sha)

        parsed_nef1 = validate_nef1_envelope(nef1_body)
        if parsed_nef1["guid"] != expected_guid:
            raise CookError("effect_compile_guid_mismatch", expected=format_guid(expected_guid),
                            actual=format_guid(parsed_nef1["guid"]))

        # Verify compiled dependency set EXACTLY matches scan dependency set (effect-cook.md §1).
        scanned_set = {(d.guid, d.variant, d.kind) for d in scan_result.dependencies}
        compiled_set = set(parsed_nef1["dependencies"])
        if scanned_set != compiled_set:
            raise CookError(
                "effect_dependency_mismatch_between_scan_and_compile",
                guid=format_guid(expected_guid),
                scanned=sorted((format_guid(g), v, k) for g, v, k in scanned_set),
                compiled=sorted((format_guid(g), v, k) for g, v, k in compiled_set),
            )

        nbl1_payload = wrap_nbl1(nef1_body)
        dep_keys = tuple(sorted({(g, v) for g, v, _ in compiled_set}))
        return EffectCompileResult(
            nef1_body=nef1_body,
            nbl1_payload=nbl1_payload,
            body_sha256=actual_sha,
            dependency_keys=dep_keys,
            excluded_candidates=tuple(resp.get("excludedCandidates", [])),
            diagnostics=tuple(resp.get("diagnostics", [])),
        )


def verify_catalog_readback(
    tool: EffectCompilerTool,
    catalog_bytes: bytes,
    payload_bytes: bytes,
    *,
    target_profile: str,
    reflection: dict,
    work_root: Path,
) -> EffectReadbackResult:
    """Stage 3: Submit packaged NPAC + payload blob to native host validator."""
    cat_sha = digest(catalog_bytes)
    pay_sha = digest(payload_bytes)
    refl_bytes = canonical(reflection)

    work_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="p09-effect-verify-", dir=work_root) as tmp:
        workdir = Path(tmp)
        in_dir = workdir / "inputs"
        in_dir.mkdir()

        if tool.protocol == PROTOCOL_P12_CLI:
            decoded = decode_and_validate_catalog(catalog_bytes, payload_bytes)
            for rec in decoded.records:
                if rec.kind != KIND_EFFECT:
                    continue
                rec_blob = decoded.payload_for(rec, payload_bytes)
                rec_sha = rec.sha256.hex()
                rec_path = in_dir / f"effect_{rec.index}.nbl1"
                rec_path.write_bytes(rec_blob)
                resp = _invoke_p12_cli(tool, "readback", [str(rec_path), rec_sha], workdir)
                if resp.get("envelopeSha256") != rec_sha:
                    raise CookError(
                        "effect_readback_echo_mismatch",
                        guid=rec.guid_hex,
                        expected=rec_sha,
                        actual=resp.get("envelopeSha256"),
                    )
            return EffectReadbackResult(
                verified=True,
                catalog_sha256=cat_sha,
                payload_sha256=pay_sha,
                diagnostics=(),
            )

        (in_dir / "catalog.npac").write_bytes(catalog_bytes)
        (in_dir / "payloads.nbl").write_bytes(payload_bytes)
        (in_dir / "reflection.json").write_bytes(refl_bytes)
        req = {
            "action": "verify",
            "targetProfile": target_profile,
            "inputs": [
                {"role": "catalog", "path": "inputs/catalog.npac", "bytes": len(catalog_bytes), "sha256": cat_sha},
                {"role": "payloads", "path": "inputs/payloads.nbl", "bytes": len(payload_bytes), "sha256": pay_sha},
                {"role": "reflection", "path": "inputs/reflection.json", "bytes": len(refl_bytes), "sha256": digest(refl_bytes)},
            ],
        }
        resp = _invoke_host_tool(tool, "verify", req, workdir)
        if resp.get("catalogSha256") != cat_sha or resp.get("payloadSha256") != pay_sha:
            raise CookError(
                "effect_readback_echo_mismatch",
                expectedCatalog=cat_sha,
                actualCatalog=resp.get("catalogSha256"),
                expectedPayload=pay_sha,
                actualPayload=resp.get("payloadSha256"),
            )
        return EffectReadbackResult(
            verified=True,
            catalog_sha256=cat_sha,
            payload_sha256=pay_sha,
            diagnostics=tuple(resp.get("diagnostics", [])),
        )

"""Make a portable, read-only PLTRACE-03 archive. Pass the review.py options and --out NEW.zip.

The recipient supplies both independent digests and the matching installations.
No game code, save directory, Agent SDK or source trees are copied into the ZIP.
"""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo


HERE = Path(__file__).absolute().parent
sys.path.insert(0, str(HERE))
import review


def instructions(count):
    applications = " ".join(f"--app $app{index + 1}" for index in range(count))
    return f"""# 历史业务查询复核

使用 Windows x64 和 Python 3.11 或更高版本。另行取得对应的 NovaAgent 目录、完整解压的开发档和两份独立摘要。
`$reportPin` 由原记录交接人提供，`$installPin` 由工具发布方提供。
`$agent` 指向 NovaAgent 目录，每个 `--app` 参数指向含 application.json 的开发档安装根。

在此目录中用 PowerShell 执行下列命令。

~~~powershell
python -I -B -S -X utf8 .\\review.py --run .\\run --pin $reportPin --agent $agent --install-pin $installPin {applications}
~~~

核对成功时输出应与 review.json 一致。run 中的原始文件保留了测试路径、原始回执和有标记的反例。
每条命令的 witnessPin 来自外部固定摘要所指向的 report.json。不能从待验片段生成替代值。
命令只复算历史采集中的每条响应，不打开原存档目录，不生成新会话，也不授予操作权。
完整现场复验仍需原始采集、画面和账本，另一台设备的运行情况需另行测试。
""".encode("utf-8")


def build(args):
    out = Path(args.out).absolute()
    parent = review.folder(out.parent)
    review.need(out.suffix.lower() == ".zip" and ":" not in out.name and not os.path.lexists(out),
                "new_zip_required")
    run, agent = review.folder(args.run), review.folder(args.agent)
    apps = [review.folder(path) for path in args.app]
    review.need(not any(parent.is_relative_to(root) for root in [HERE.parents[3], run, agent, *apps]),
                "external_output_required")
    verdict = review.verify(args)
    report = review.raw(run / "report.json", args.pin)
    files = {"report.json": args.pin}
    for name, row in report["queries"].items():
        for key in ("capture", "request", "response"):
            files[f"{name}/{key}.json"] = row[key + "Pin"]
    payload = (json.dumps(verdict, sort_keys=True, ensure_ascii=False, allow_nan=False) + os.linesep).encode("utf-8")
    with TemporaryDirectory(prefix="Nova archive ", dir=parent) as work:
        stage = Path(work)
        archive = stage / "TraceReview.zip"
        with ZipFile(archive, mode="x") as stream:
            def add(name, data):
                info = ZipInfo("TraceReview/" + name, date_time=(1980, 1, 1, 0, 0, 0))
                info.create_system = 3
                info.external_attr = 0o100644 << 16
                stream.writestr(info, data, compress_type=ZIP_DEFLATED, compresslevel=9)

            add("README.md", instructions(len(apps)))
            add("review.py", (HERE / "review.py").read_bytes())
            add("review.json", payload)
            for name, pin in sorted(files.items()):
                with (run / name).open("rb") as source:
                    data = source.read((8 << 20) + 1)
                review.need(0 < len(data) <= 8 << 20 and sha256(data).hexdigest() == pin, "input_changed")
                add("run/" + name, data)
        # Extract only the archive just made. Prove that the minimal input set
        # works without access to the checkout, caller's imports or original run.
        with ZipFile(archive) as stream:
            stream.extractall(stage)
        command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", "review.py",
                   "--run", "run", "--pin", args.pin, "--agent", agent, "--install-pin", args.install_pin]
        for app in apps:
            command.extend(["--app", app])
        checked = subprocess.run(command, cwd=stage / "TraceReview", timeout=120, capture_output=True)
        review.need(checked.returncode == 0 and not checked.stderr and checked.stdout == payload, "review_changed")
        digest = sha256(archive.read_bytes()).hexdigest()
        # Supported Windows hosts reject an existing destination on rename.
        archive.rename(out)
    return dict(ok=True, path=str(out), files=len(files) + 3, sha256=digest, reportPin=args.pin,
                installPin=args.install_pin, reviewSha256=sha256(payload).hexdigest(), results=verdict["results"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for option in ("run", "pin", "agent", "install-pin", "out"):
        parser.add_argument("--" + option, required=True)
    parser.add_argument("--app", action="append", required=True)
    try:
        result = build(parser.parse_args())
    except (ValueError, TypeError, AttributeError, OSError, ImportError, LookupError,
            ArithmeticError, RecursionError, subprocess.SubprocessError) as exc:
        print(json.dumps(dict(ok=False, reason=str(exc))))
        raise SystemExit(2)
    print(json.dumps(result, ensure_ascii=False, sort_keys=True))

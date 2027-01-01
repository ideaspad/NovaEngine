"""Compile the external CLR counter reader from a pinned, independently verified NuGet archive."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
from zipfile import ZipFile

HERE = Path(__file__).resolve().parent
SDK = '10.0.405'
CLR = '10.0.16'
TOOL_SHA256 = '5b4e39b182b5d4e23ef4501101081b6adfa3ca8f9368cbf1c084b8eb7cba3090'
SDK_REFS = ('Microsoft.Diagnostics.NETCore.Client.dll', 'Microsoft.Diagnostics.Tracing.TraceEvent.dll')


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def build(dotnet, package, output):
    if digest(package) != TOOL_SHA256:
        raise ValueError('expected original dotnet-counters 10.0.750501 package')
    if output.is_relative_to(dotnet.parent) or any((p / '.git').exists() for p in output.parents):
        raise ValueError('choose an empty location outside SDK and checkout')
    compiler = dotnet.parent / 'sdk' / SDK / 'Roslyn/bincore/csc.dll'
    refs = sorted((dotnet.parent / 'packs/Microsoft.NETCore.App.Ref' / CLR / 'ref/net10.0').glob('*.dll'))
    if not compiler.is_file() or not refs:
        raise ValueError('use a dotnet installation with SDK ' + SDK + ' and reference pack ' + CLR)
    output.mkdir(parents=True)
    env = dict(os.environ, DOTNET_CLI_HOME=str(output), DOTNET_CLI_TELEMETRY_OPTOUT='1',
               DOTNET_NOLOGO='1', TEMP=str(output), TMP=str(output))
    with ZipFile(package) as z:
        for name in z.namelist():
            path = Path(name)
            if (path.parent.as_posix() == 'tools/net8.0/any' and path.suffix == '.dll'
                    and path.name.startswith(('Microsoft.Diagnostics.', 'Microsoft.Extensions.'))):
                (output / path.name).write_bytes(z.read(name))
    cmd = [dotnet, compiler, '/noconfig', '/nostdlib', '/nologo', '/target:exe', '/optimize+',
           '/deterministic+', '/out:ReadCounters.dll', *('/r:' + name for name in SDK_REFS),
           *('/r:' + str(ref) for ref in refs), HERE / 'ReadCounters.cs']
    subprocess.run(cmd, check=True, cwd=output, env=env, stdout=sys.stderr)
    runtime = dict(tfm='net10.0', rollForward='Disable', framework=dict(name='Microsoft.NETCore.App', version=CLR))
    (output / 'ReadCounters.runtimeconfig.json').write_text(json.dumps({'runtimeOptions': runtime}), encoding='utf8')
    return dict(toolSha256=TOOL_SHA256, compilerSha256=digest(compiler), sourceSha256=digest(HERE / 'ReadCounters.cs'),
                reader={p.name: digest(p) for p in sorted(output.iterdir()) if p.is_file()})


if __name__ == '__main__':
    args = argparse.ArgumentParser(description=__doc__)
    for name in ('dotnet', 'package', 'out'):
        args.add_argument('--' + name, type=Path, required=True)
    options = args.parse_args()
    print(json.dumps(build(options.dotnet.resolve(strict=True), options.package.resolve(strict=True),
                           options.out.resolve()), indent=2))

"""Independently exercise the published JSON packer on the source-kit fixture."""
from hashlib import sha256
import json
from pathlib import Path
import re
from shutil import copytree
import sys

root, kit, out = (Path(p).resolve() for p in sys.argv[1:])
sys.path[:0] = [str(root / 'tools' / sub) for sub in ('binding_generator', 'asset_baker')]
from nova_baker.ref_delivery import build_delivery

out.mkdir(parents=True, exist_ok=False)
project = out / 'project'
copytree(kit / 'project', project)
stars = project / 'assets/stars.json'
source = stars.read_bytes()
if source.count(b'"seed": 42') != 1:
    raise ValueError('unexpected seed fixture')
for n, token in enumerate(['0', '-0', '0.0', '0e0', '-1', '4294967295', '4294967296']):
    stars.write_bytes(source.replace(b'"seed": 42', b'"seed": ' + token.encode('ascii')))
    destination = out / str(n)
    try:
        build_delivery(project, destination, target='windows', build_id=sha256(b'review').hexdigest(),
                       abi=1, types_sha256=sha256((project / 'types.json').read_bytes()).hexdigest())
    except ValueError as error:
        print('seed', token, 'rejected', str(error)[:150])
        continue
    lexemes = [value.decode('ascii') for path in (destination / 'delivery').glob('*.pack')
               for value in re.findall(rb'"seed":([^,}]+)', path.read_bytes())]
    print('seed', token, 'pack', json.dumps(lexemes))
    if lexemes != [token]:
        raise ValueError("unexpected packed representation")

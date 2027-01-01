"""Compatibility entry point for the V05 test SDK. Use tools/project_builder for games."""
from importlib.util import module_from_spec, spec_from_file_location
import json
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
# Both entry points share a basename. Always load the producer by its own
# location, including in a copied baseline or under isolated Python.
_spec = spec_from_file_location("nova_desktop_sdk", ROOT / "tools/project_builder/build_desktop_sdk.py")
_producer = module_from_spec(_spec)
_spec.loader.exec_module(_producer)

check_windows_runtime = _producer.check_windows_runtime
msvc_compiler_flag = _producer.msvc_compiler_flag
cmake_work = _producer.cmake_work
shutil = _producer.shutil


def _compat(no_halo):
    return dict(halo_source=None if no_halo else "tests/library/metadata",
                windows_hook=Path(__file__).resolve().with_name("windows_sdk.cmake"))


def components(sdk, hostfxr=None, *, no_halo=False):
    return _producer.components(sdk, hostfxr, **_compat(no_halo))


def build(target, out, jobs, *, hostfxr=None, emscripten=None, cache=None, build_node=None, no_halo=False):
    return _producer.build(target, out, jobs, hostfxr=hostfxr, emscripten=emscripten, cache=cache,
                           build_node=build_node, **_compat(no_halo))


if __name__ == "__main__":
    parser = _producer.argument_parser(__doc__)
    parser.add_argument("--no-halo", action="store_true", help="Build without the V05 Halo sample")
    print(json.dumps(build(**vars(parser.parse_args())), sort_keys=True))

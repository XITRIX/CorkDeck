#!/usr/bin/env python3
"""Build a Switch 2 D3D11 overlay using the DLL repository's pinned AMD64 toolchain."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
dlls = root.parent / 'horizon-dlls'
sys.path.insert(0, str(dlls / 'tools'))
from dxvk_payload import digest, validate_payload

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--source', type=Path, default=root / 'vendor/dxvk')
parser.add_argument('--build', type=Path, default=root / 'toolchains/build-dxvk-amd64')
args = parser.parse_args()
source, build = args.source.resolve(), args.build.resolve()
patch = root / 'dxvk-shared-texture.patch'
env = dict(os.environ, AUTORUN=str(root.parent))
if env.get('WINE_NX_LLVM_MINGW'):
    env['PATH'] = env['WINE_NX_LLVM_MINGW'] + '/bin' + os.pathsep + env['PATH']

# Verify the clean checkout, submodules, build settings and licenses upstream.
subprocess.run([sys.executable, dlls / 'tools/build-dxvk.py', '--source', source,
                '--build', build], env=env, check=True)
payload = build / 'payload'
manifest = validate_payload(payload)
apply = ['git', '-C', source, 'apply']
subprocess.run([*apply, patch], check=True)
try:
    subprocess.run(['ninja', '-C', build, 'src/d3d11/d3d11.dll'], env=env, check=True)
    shutil.copy2(build / 'src/d3d11/d3d11.dll', payload / 'd3d11.dll')
finally:
    subprocess.run([*apply, '--reverse', patch], check=True)
manifest['files']['d3d11.dll'] = digest(payload / 'd3d11.dll')
manifest['patches'] = {patch.name: digest(patch)}
(payload / 'dxvk-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
validate_payload(payload)

# Package only the two changed files for an existing installation. Keep
# the pinned hashes of the other four modules, which have PE timestamps.
bundle = dlls / 'switch/wine/drive_c/dxvk64'
base = json.loads((bundle / 'dxvk-manifest.json').read_text())
for key in ('version', 'revision', 'architecture', 'compiler'):
    if base[key] != manifest[key]:
        raise SystemExit(f'Bundled DXVK {key} differs, cannot mix builds')
if [s.split()[:2] for s in base['submodules']] != [s.split()[:2] for s in manifest['submodules']]:
    raise SystemExit('Bundled DXVK submodules differ')
for name, expected in base['files'].items():
    if digest(bundle / name) != expected:
        raise SystemExit(f'Bundled DXVK file changed: {name}')
overlay = build / 'overlay/drive_c/dxvk64'
overlay.mkdir(parents=True, exist_ok=True)
shutil.copy2(payload / 'd3d11.dll', overlay / 'd3d11.dll')
base['files']['d3d11.dll'] = manifest['files']['d3d11.dll']
base['patches'] = manifest['patches']
(overlay / 'dxvk-manifest.json').write_text(json.dumps(base, indent=2) + '\n')
print(overlay)

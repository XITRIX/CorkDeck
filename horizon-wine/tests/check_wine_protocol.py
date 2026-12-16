#!/usr/bin/env python3
"""Regenerate the Wine protocol in isolation and verify the Switch extension."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
extension = root / 'horizon-wine/patches/wine-11.18-directory.patch'
generated = ('include/wine/server_protocol.h', 'server/request_trace.h', 'server/request_handlers.h')

with tempfile.TemporaryDirectory(prefix='corkdeck-protocol-') as tmp:
    tree = Path(tmp)
    (tree / 'server').mkdir()
    (tree / 'include/wine').mkdir(parents=True)
    for source in (root / 'server').glob('*.c'):
        (tree / 'server' / source.name).symlink_to(source)
    for name in (*generated, 'server/protocol.def'):
        shutil.copyfile(root / name, tree / name)

    # Reversibility guards the fork's one extension and the upstream base.
    patch = ['patch', '-s', '-p1', '-i', str(extension)]
    subprocess.run(patch + ['-R'], cwd=tree, check=True, stdin=subprocess.DEVNULL)
    blob = subprocess.check_output(['git', 'hash-object', 'server/protocol.def'], cwd=tree, text=True)
    if blob.strip() != '59aaa22ba5827c98a573fbbd6a9d40da6afc0aba':
        raise ValueError('review Wine 11.18 protocol baseline and extension patch')
    subprocess.run(patch, cwd=tree, check=True, stdin=subprocess.DEVNULL)
    subprocess.run(['perl', str(root / 'tools/make_requests')], cwd=tree, check=True)
    for name in (*generated, 'server/protocol.def'):
        if (tree / name).read_bytes() != (root / name).read_bytes():
            raise ValueError(f'{name} differs after regeneration')

header = (root / generated[0]).read_text()
requests = re.findall(r'^    REQ_(\w+),$', header, re.M)
if len(requests) != 309 or requests[-1] != 'query_directory_file':
    raise ValueError('unexpected request table, review Switch directory compatibility')
unix = root / 'dlls/ntdll/unix'
for path in [unix / 'horizon.c', *unix.glob('horizon*.h')]:
    if re.search(r'^#define\s+HORIZON_REQ_', path.read_text(), re.M):
        raise ValueError(f'{path.name} reintroduces private request numbers')
    for name in re.findall(r'^struct horizon_(\w+_(?:request|reply))\s*\{', path.read_text(), re.M):
        if re.search(r'^struct ' + re.escape(name) + r'\s*\{', header, re.M):
            raise ValueError(f'{path.name} reintroduces a duplicate Wine {name}')
print('Wine 11.18 + Switch directory extension, all 309 requests and generated headers verified')

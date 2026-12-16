#!/usr/bin/env python3
"""Compare the checkout to Wine 11.18 and index request handlers for review.

Use a local archive from https://codeload.github.com/wine-mirror/wine/tar.gz/refs/tags/wine-11.18.
No downloads or extraction. Run after building the Switch 2 NRO.
"""
import argparse
from collections import Counter
import csv
from functools import cache
import hashlib
from pathlib import Path
import re
import subprocess
import tarfile

ROOT = Path(__file__).resolve().parents[2]
ARCHIVE = '74f32ddff773268fa39f47d0e33c063dc49d043624888c349a04a7630beebf11'
SUFFIXES = ('.c', '.cpp', '.h', '.hpp', '.S', '.s', '.in', '.spec', '.def', '.idl', '.inc')


def linked_sources(build):
    """Attribute retained function entry points to source using the matching ELF."""
    cmake_cache = (build / 'CMakeCache.txt').read_text()
    def tool(name):
        return re.search(rf'^CMAKE_{name}:FILEPATH=(.+)$', cmake_cache, re.M)[1]
    elf = build / 'wine-nx-runtime.elf'
    symbols = subprocess.check_output([tool('NM'), '-n', '--defined-only', elf], text=True)
    entries = re.findall(r'^([0-9a-f]+) [tT] (\w+)$', symbols, re.M)
    addresses = ''.join('0x' + addr + '\n' for addr, _ in entries)
    paths = subprocess.check_output([tool('ADDR2LINE'), '-e', elf], input=addresses, text=True)
    @cache
    def resolve(name):
        path = Path(name)
        return path.resolve() if path.is_absolute() else None

    sources = {}
    for (_, name), line in zip(entries, paths.splitlines(), strict=True):
        path = resolve(line.partition(':')[0])
        if path and path.is_relative_to(ROOT):
            sources.setdefault(str(path.relative_to(ROOT)), set()).add(name)
    return sources


def compare(archive, build, out):
    with archive.open('rb') as f:
        if hashlib.file_digest(f, 'sha256').hexdigest() != ARCHIVE:
            raise ValueError('Expected the pinned wine-11.18 tag archive')
    local = subprocess.check_output(['git', 'ls-files', '-co', '--exclude-standard', '-z'], cwd=ROOT)
    files = {f for f in local.decode().split('\0') if f.endswith(SUFFIXES) and (ROOT / f).is_file()}
    commands = subprocess.check_output(['ninja', '-C', str(build), '-t', 'commands',
                                        'wine-nx-runtime.nro'], text=True)
    inputs = {Path(p).resolve() for p in re.findall(r' -c (/[^\s]+)', commands)}
    if ROOT / 'dlls/ntdll/unix/horizon.c' not in inputs:
        raise ValueError('Cannot identify the Horizon translation unit')
    linked = linked_sources(build)
    states = {}
    with tarfile.open(archive, 'r|gz') as tree:
        for entry in tree:
            path = entry.name.partition('/')[2]
            if not entry.isfile() or not path.endswith(SUFFIXES):
                continue
            if path not in files:
                states[path] = 'absent'
            elif tree.extractfile(entry).read() != (ROOT / path).read_bytes():
                states[path] = 'changed'
            else:
                states[path] = 'identical'
    for path in files - states.keys():
        states[path] = 'local'
    print('Wine source comparison', dict(Counter(states.values())))
    with (out / 'wine-source-delta.tsv').open('w') as stream:
        writer = csv.writer(stream, delimiter='\t', lineterminator='\n')
        writer.writerow(['file', 'relative-to-wine-11.18', 'direct-NRO-compile',
                         'Switch-conditional-lines', 'ELF-function-names'])
        for path, state in sorted(states.items()):
            if state == 'identical':
                continue
            text = (ROOT / path).read_text(errors='replace') if path in files else ''
            guards = re.findall(r'^\s*#\s*(?:if|elif).*?(?:__SWITCH|WINE_NX|HORIZON_)', text, re.M)
            writer.writerow([path, state, int((ROOT / path) in inputs), len(guards), len(linked.get(path, ()))])
    shim = 'horizon-wine/source/ntdll_pe_compat.c'
    print('Remaining native loader shim symbols', *sorted(linked.get(shim, ())))


def handlers(out):
    requests = re.findall(r'^@REQ\((\w+)\)', (ROOT / 'server/protocol.def').read_text(), re.M)
    owners = {}
    for file in sorted((ROOT / 'server').glob('*.c')):
        for name in re.findall(r'^DECL_HANDLER\((\w+)\)', file.read_text(), re.M):
            owners[name] = file.name
    src = (ROOT / 'dlls/ntdll/unix/horizon.c').read_text()
    client = (ROOT / 'dlls/ntdll/unix/server.c').read_text()
    fast = client.split('static int horizon_sync_call(', 1)[1].split('return horizon_server_sync_call(', 1)[0]
    direct = set(re.findall(r'case REQ_(\w+):', fast))
    server_fast = src.split('int horizon_server_sync_call(', 1)[1].split('default:', 1)[0]
    if not direct or direct != set(re.findall(r'case REQ_(\w+):', server_fast)):
        raise ValueError('Direct synchronization routes differ on the client and server')
    dispatch = src[:src.index('WARN( "unimplemented Horizon server request')].rsplit('switch (header->req)', 1)[1]
    cases = list(re.finditer(r'case REQ_(\w+):', dispatch))
    routes = {}
    for match in cases:
        body = dispatch[match.end():].split('break;', 1)[0]
        call = re.search(r'\b(horizon_\w+)\s*\(', body)
        routes[match[1]] = call[1] if call else 'inline'
    if set(routes) - set(requests) or not routes or direct - set(routes):
        raise ValueError('Review the Horizon request dispatcher')
    with (out / 'wine-request-paths.tsv').open('w') as stream:
        writer = csv.writer(stream, delimiter='\t', lineterminator='\n')
        writer.writerow(['request', 'Wine-server-source', 'Horizon-dispatch-source', 'direct-sync-eligible'])
        for name in requests:
            writer.writerow([name, owners.get(name, '-'), routes.get(name, 'no explicit case'), int(name in direct)])
    print(f'{len(routes)}/{len(requests)} explicit request cases, including conditional paths')
    print('Most frequent Wine counterparts', Counter(owners.get(n) for n in routes).most_common(10))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('archive', type=Path)
    parser.add_argument('--build', type=Path, default=ROOT / 'horizon-wine/build-switch2')
    parser.add_argument('--out', type=Path, default=Path(__file__).parent)
    args = parser.parse_args()
    args.out.mkdir(exist_ok=True, parents=True)
    handlers(args.out)
    compare(args.archive, args.build, args.out)

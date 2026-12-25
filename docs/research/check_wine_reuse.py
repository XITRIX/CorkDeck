#!/usr/bin/env python3
"""Reproduce the Wine 11.18 comparison offline. Run from any directory."""
import argparse
import csv
import hashlib
from pathlib import Path
import re
import runpy
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def git_blob(path):
    data = path.read_bytes()
    return hashlib.sha1(b"blob %d\0" % len(data) + data).hexdigest()


def inspect_protocol():
    definition = (ROOT / 'server/protocol.def').read_text()
    header = (ROOT / 'include/wine/server_protocol.h').read_text()
    requests = re.findall(r'^@REQ\((\w+)\)', definition, re.M)
    enum = header.split('enum request\n{', 1)[1].split('REQ_NB_REQUESTS', 1)[0]
    generated = re.findall(r'^\s*REQ_(\w+),', enum, re.M)
    if not requests or requests != generated:
        raise ValueError('server/protocol.def and generated enum disagree')
    version = re.search(r'^#define SERVER_PROTOCOL_VERSION (\d+)', header, re.M)[1]
    unix = ROOT / 'dlls/ntdll/unix'
    seen = set()
    for file in [unix / 'horizon.c', *sorted(unix.glob('horizon*.h'))]:
        for line in file.read_text().splitlines():
            match = re.match(r'^#define HORIZON_REQ_(\w+)\s+(\d+)\s*$', line)
            if not match:
                continue
            name, number = match[1], int(match[2])
            if number >= len(requests) or name != requests[number].upper() or name in seen:
                raise ValueError(f'{file.name} has an unexpected definition — {line}')
            seen.add(name)
    print(f'Protocol {version} has {len(requests)} requests, {len(seen)} matching numeric aliases')


def inspect_server_core(build):
    generate = runpy.run_path(str(ROOT / 'horizon-wine/tools/wine_server_core.py'))['generate']
    deps = subprocess.check_output(['ninja', '-C', str(build), '-t', 'deps'], text=True)
    def production_inputs(unit):
        target = next((block for block in deps.split('\n\n')
                       if block.startswith('CMakeFiles/wine-horizon-real.dir/')
                       and f'/{unit}.o:' in block.splitlines()[0]), None)
        if not target or '(VALID)' not in target.splitlines()[0]:
            raise ValueError(f'Build wine-nx-runtime.nro first to record {unit} dependencies')
        return {Path(line.strip()).name for line in target.splitlines()[1:]}

    inputs = production_inputs("horizon")
    sources = []
    includes = ('core', 'table', 'pipe', 'image', 'atom', 'context', 'hook')
    for kind in includes:
        name = f'wine_server_{kind}.inc'
        if kind in ('core', 'table', 'pipe'):
            expected = generate(table=kind == 'table', pipe=kind == 'pipe')
        else:
            tool = ROOT / f'horizon-wine/tools/wine_server_{kind}.py'
            expected = runpy.run_path(str(tool))['generate']()
        used = production_inputs(f"horizon_{kind}s") if kind in ("atom", "hook") else inputs
        if not {name, "server_protocol.h"} <= used or (build / name).read_bytes() != expected.encode():
            raise ValueError(f'Production build has a missing or stale {name}')
        sources.extend(re.findall(r'^#line \d+ "(server/[^"]+)"', expected, re.M))
    print(f'Verified {len(includes)} generated includes from', *sorted(set(sources)))


def inspect_linked_modules(build):
    """A host fixture may use upstream code even when the ELF still links a shim."""
    cache = (build / 'CMakeCache.txt').read_text()
    def tool(name):
        return re.search(rf'^CMAKE_{name}:FILEPATH=(.+)$', cache, re.M)[1]

    elf = build / 'wine-nx-runtime.elf'
    symbols = subprocess.check_output([tool('NM'), '--defined-only', elf], text=True)
    addresses = {name: '0x' + addr for addr, name in
                 re.findall(r'^([0-9a-f]+) [tT] (\w+)$', symbols, re.M)}
    checks = {
        'NtUserSetWindowsHookEx': 'win32u/hook.c', 'NtUserCallNextHookEx': 'win32u/hook.c',
        'horizon_hook_request': 'ntdll/unix/horizon_hooks.c',
        'RtlRbInsertNodeEx': 'ntdll/rtl.c', 'RtlRbRemoveNode': 'ntdll/rtl.c',
        'RtlRandom': 'ntdll/rtl.c', 'RtlSetBits': 'ntdll/rtlbitmap.c',
        'RtlHashUnicodeString': 'ntdll/locale.c', 'RtlEqualUnicodeString': 'ntdll/rtlstr.c',
        'RtlEnterCriticalSection': 'ntdll/sync.c', 'RtlLeaveCriticalSection': 'ntdll/sync.c',
        'RtlAcquirePebLock': 'ntdll/env.c', 'RtlRaiseStatus': 'ntdll/exception.c',
        'RtlDosPathNameToNtPathName_U_WithStatus': 'ntdll/path.c',
        'unix_getaddrinfo': 'ws2_32/unixlib.c', 'wow64_unix_getaddrinfo': 'ws2_32/unixlib.c',
        'unix_gethostbyaddr': 'ws2_32/unixlib.c', 'wow64_unix_getnameinfo': 'ws2_32/unixlib.c',
    }
    lines = subprocess.check_output([tool('ADDR2LINE'), '-e', elf, *(addresses[k] for k in checks)],
                                    text=True).splitlines()
    for (symbol, source), line in zip(checks.items(), lines, strict=True):
        if '/dlls/' + source + ':' not in line:
            raise ValueError(f'{symbol} should come from {source}, found {line}')
    print(f'Verified {len(checks)} linked loader, hook and Winsock entry points against Wine source lines')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, help='optional configured Switch 2 Ninja directory')
    args = parser.parse_args()
    with (HERE / 'wine-11.18-reuse.tsv').open() as source:
        rows = list(csv.DictReader(source, delimiter='\t'))
    server = {p.relative_to(ROOT).as_posix() for p in (ROOT / 'server').glob('*.c')}
    matched, changed = set(), []
    for row in rows:
        name = row['path']
        path = ROOT / name
        actual = git_blob(path) if path.is_file() else None
        if actual == row['wine-11.18-git-blob']:
            matched.add(name)
        if actual != row['corkdeck-2656-git-blob']:
            changed.append(name)
    print(f'{len(server & matched)}/{len(server)} server C files match Wine 11.18')
    print(f'{len(matched)}/{len(rows)} sampled files match Wine 11.18')
    print(f'{len(changed)} files changed since the 2656 snapshot', *changed)
    inspect_protocol()
    if args.build:
        cmds = subprocess.check_output(['ninja', '-C', str(args.build), '-t', 'commands',
                                        'wine-nx-runtime.nro'], text=True)
        inputs = set(re.findall(r'(?:^|[/\s])((?:server|dlls/ntdll/unix)/[\w-]+\.c)(?=\s|$)', cmds, re.M))
        if 'dlls/ntdll/unix/horizon.c' not in inputs:
            raise ValueError('Expected Horizon source missing from build commands')
        print(f'{len(inputs & server)} direct server C inputs', *sorted(inputs & server))
        inspect_server_core(args.build)
        inspect_linked_modules(args.build)
        print('ntdll Unix C inputs', *sorted(Path(p).name for p in inputs - server))
    return 0


if __name__ == '__main__':
    sys.exit(main())

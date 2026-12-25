#!/usr/bin/env python3
"""Verify the Switch 2 compatibility update and emit a host-side deployment inventory."""
import argparse
from functools import lru_cache
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("output", type=Path)
parser.add_argument("--build", type=Path, default=root / "build-switch2")
parser.add_argument("--pe", type=Path, default=root / "build-wine-amd64-pe/switch2")
parser.add_argument("--cpu", type=Path, default=root / "toolchains/kaihen-fex-2612.1")
parser.add_argument("--previous", type=Path, help="directory with the installed system32 and syswow64 trees")
args = parser.parse_args()
windows = args.pe / 'system32'
modules = {
    'system32/ntdll.dll': 'ARM64X',
    'system32/wow64.dll': 'ARM64',
    'system32/opengl32.dll': 'ARM64X',
    'syswow64/opengl32.dll': 'I386',
    'system32/secur32.dll': 'ARM64X',
    'syswow64/secur32.dll': 'I386',
    'system32/nxscm.dll': 'ARM64X',
    'syswow64/nxscm.dll': 'I386',
    'system32/sechost.dll': 'ARM64X',
    'syswow64/sechost.dll': 'I386',
    'system32/dinput.dll': 'ARM64X',
    'syswow64/dinput.dll': 'I386',
    'system32/dinput8.dll': 'ARM64X',
    'syswow64/dinput8.dll': 'I386',
    'system32/windows.gaming.input.dll': 'ARM64X',
    'syswow64/windows.gaming.input.dll': 'I386',
}
cpu = {'libarm64ecfex.dll': ('ntdll.dll', 'BTCpu64NotifyMemoryWrite'),
       'libwow64fex.dll': ('wow64.dll', 'BTCpuNotifyMemoryWrite')}


def require(ok, detail):
    if not ok:
        raise SystemExit(detail)


@lru_cache(None)
def interface(path, machine):
    info = subprocess.check_output(['llvm-readobj', '--file-headers', '--coff-load-config',
                                    '--coff-exports', '--coff-imports', path], text=True)
    require(re.search(r'Machine: IMAGE_FILE_MACHINE_(\w+)', info)[1] == machine,
            f'{path} requires {machine}')
    if machine == 'ARM64X':
        require(re.search(r'CHPEMetadataPointer: 0x[1-9A-Fa-f]', info), f'Missing hybrid metadata in {path}')
    names = {name for block in re.findall(r'^Export \{\n(.*?)^\}', info, re.M | re.S)
             for name in re.findall(r'^  Name: (.+)$', block, re.M)}
    imports = set()
    for block in re.findall(r'^(?:Delay)?Import \{\n(.*?)^\}', info, re.M | re.S):
        dll = re.search(r'^  Name: (.+)$', block, re.M)[1].lower()
        imports.update((dll, symbol) for symbol in re.findall(r'^ +Symbol: (.+)$', block, re.M))
    return names, imports


# A full offline install includes the classes hive. Partial PE update trees
# can still check the Wine source tables without the other installed DLLs.
prefix_check = [sys.executable, root / 'tools/make-prefix.py', '--check']
if args.previous and (args.previous.resolve().parents[1] / 'horizon-dlls/classes.reg').is_file():
    prefix_check.extend(['--windows', args.previous])
    subprocess.run([sys.executable, root / 'tools/make-ole-registry.py', args.previous.resolve(),
                    root.parent / 'dlls/ntdll/unix/horizon_ole_registry.h', '--check'], check=True)
subprocess.run(prefix_check, check=True)

files = {}
for name, (caller, callback) in cpu.items():
    path = args.cpu / name
    exports = subprocess.check_output(['llvm-readobj', '--coff-exports', path], text=True)
    require('Name: ' + callback + '\n' in exports and callback.encode() + b'\0' in (windows / caller).read_bytes(),
            f'Unpaired CPU notification {callback}')
    files['drive_c/windows/system32/' + name] = path

subprocess.run([sys.executable, root / 'tests/check_fex_contract.py', *(args.cpu / n for n in cpu),
                windows / 'ntdll.dll', windows / 'wow64.dll'], check=True)
for name, machine in modules.items():
    path = args.pe / name
    exports, imports = interface(path, machine)
    if path.name == 'nxscm.dll':
        rpc = {symbol.split()[0] for dll, symbol in imports if dll == 'rpcrt4.dll'}
        require('wine_nx_start_scm' in exports and {'RpcServerRegisterIfEx', 'RpcServerUseProtseqEpW'} <= rpc,
                f'{name} lacks the service manager entry point or listener')
        if machine == 'ARM64X':
            require('NdrServerCall2' not in rpc and
                    {'NdrContextHandleInitialize', 'NdrServerContextNewMarshall', 'NdrServerContextNewUnmarshall'} <= rpc,
                    f'{name} requires typed Wine server stubs on ARM64X')
    if path.name in ('sechost.dll', 'secur32.dll'):
        data = path.read_bytes()
        require('WINE_NX_EMBED_SCM'.encode('utf-16le') in data, f'{name} lacks embedded SCM support')
        if path.name == 'sechost.dll':
            require(b'wine_nx_start_scm\0' in data, f'{name} lacks SCM startup')
            if machine == 'ARM64X':
                rpc = {symbol.split()[0] for dll, symbol in imports if dll == 'rpcrt4.dll'}
                require({'NdrClientContextUnmarshall', 'NdrClientContextMarshall', 'NdrSendReceive'} <= rpc,
                        f'{name} requires typed service client stubs on ARM64X')
    if args.previous:
        if path.name == 'nxscm.dll' and not (args.previous / name).exists():
            prev_exports, prev_imports = set(), set()
        else:
            prev_exports, prev_imports = interface(args.previous / name, machine)
        require(not (prev_exports - exports), f'{name} lost names {prev_exports - exports}')
        for dll, symbol in imports - prev_imports:
            # Check new dependencies against the installed provider for that architecture.
            allowed = {
                ('secur32.dll', 'kernel32.dll'): {'GetEnvironmentVariableW'},
                ('sechost.dll', 'kernelbase.dll'): {
                    'FreeLibrary', 'GetEnvironmentVariableW', 'InitOnceExecuteOnce', 'LoadLibraryExW'
                },
                ('sechost.dll', 'ntdll.dll'): {'RtlIsCriticalSectionLockedByThread'},
                ('sechost.dll', 'ucrtbase.dll'): {'memset'},
                ('windows.gaming.input.dll', 'ntdll.dll'): {
                    'LdrGetDllHandle', 'RtlFindExportedRoutineByName', 'NtQueryVirtualMemory'
                },
            }
            function = re.sub(r' \(\d+\)$', '', symbol)
            typed_client = name == 'system32/sechost.dll' and dll == 'rpcrt4.dll' and (
                function.startswith('Ndr') or function in ('NDRCContextBinding', 'RpcRaiseException'))
            require(path.name == 'nxscm.dll' or typed_client or function in allowed.get((path.name, dll), ()),
                    f'{name} adds import {dll}!{symbol}')
            provider = args.previous / Path(name).parent / dll
            provider_exports, _ = interface(provider, machine)
            require(function in provider_exports, f'Missing {symbol} in {provider}')
    files['drive_c/windows/' + name] = path

with tempfile.TemporaryDirectory() as tmp:
    index = Path(tmp) / 'hot50.bin'
    subprocess.run([sys.executable, root / 'tools/hot50_symbols.py', args.build / 'wine-nx-runtime.elf', index],
                   check=True)
    require(index.read_bytes() == (args.build / index.name).read_bytes(), 'Stale native symbol index')
for name in ('hot50.bin', 'wine-nx-runtime.nro'):
    files[name] = args.build / name
protocol = (root.parent / 'include/wine/server_protocol.h').read_text()
inventory = {'server_protocol': int(re.search(r'#define SERVER_PROTOCOL_VERSION\s+(\d+)', protocol)[1]),
             'files': {target: {'size': p.stat().st_size, 'sha256': hashlib.sha256(p.read_bytes()).hexdigest()}
                       for target, p in files.items()}}
args.output.write_text(json.dumps(inventory, indent=2) + '\n')
print(f'Validated {len(files)} deployment files in {args.output}')

#!/usr/bin/env python3
"""Generate the portable portion of Wine's install and shell folder setup."""
import argparse
import csv
import json
from pathlib import Path, PureWindowsPath
import re
import uuid

ROOT = Path(__file__).resolve().parents[2]
EXPLORER = r'Software\Microsoft\Windows\CurrentVersion\Explorer'
DIRS = {'User': ('%USERPROFILE%', r'C:\users\steamuser'),
        'AllUsers': ('%PUBLIC%', r'C:\users\Public'),
        'ProgramData': ('%ProgramData%', r'C:\ProgramData'),
        'WindowsPath': (r'C:\windows', r'C:\windows')}
TEMP = r'C:\users\steamuser\AppData\Local\Temp'


def shell_folders():
    """Follow shell32's registration lists and _SHGetDefaultValue parent chain."""
    text = (ROOT / 'dlls/shell32/shellpath.c').read_text()
    headers = (ROOT / 'include/shlobj.h').read_text() + '\n' + text
    ids = {key: int(n, 16) for key, n in re.findall(r'#define\s+(CSIDL_\w+)\s+(0[xX]\w+)', headers)}
    guids = {}
    for key, args in re.findall(r'DEFINE_KNOWN_FOLDER\(FOLDERID_(\w+),([^)]*)\)',
                                (ROOT / 'include/knownfolders.h').read_text()):
        fields = [int(x, 0) for x in args.split(',')]
        guids[key] = '{' + str(uuid.UUID(fields=(*fields[:5], int.from_bytes(bytes(fields[5:]), 'big')))).upper() + '}'
    table, by_id = {}, {}
    for n, body in re.findall(r'    \{ /\* (0x[0-9a-fA-F]+)[^\n]*\n(.*?)\n    \}', text, re.S):
        row = dict(re.findall(r'\.(\w+)\s*=\s*(?:&FOLDERID_|CSIDL_Type_|L")([^",\n]+)', body))
        table[int(n, 16)] = row
        if 'id' in row:
            by_id.setdefault(row['id'], row)

    def resolve(row, seen):
        if row['id'] in seen:
            raise ValueError(f'cyclic folder: {row}')
        if 'parent' in row and row['type'] != 'WindowsPath':
            base = resolve(by_id[row['parent']], seen | {row['id']})
        else:
            base = DIRS[row['type']]
        part = row.get('path', row.get('def_path', '')).replace('\\\\', '\\')
        return tuple(str(PureWindowsPath(path) / part) for path in base)

    for name in ('User', 'Common'):
        body = text.split('static HRESULT _SHRegister' + name + 'ShellFolders(', 1)[1].split('};', 1)[0]
        for key in re.findall(r'\bCSIDL_\w+', body):
            row = table[ids[key]]
            label = row.get('value') or guids[row['id']]
            yield name, label, *resolve(row, set())


def quote(text):
    return json.dumps(text, ensure_ascii=True)


def install(machine):
    """Use complete MCI and Fonts sections and applicable DirectX and path values."""
    text = (ROOT / 'loader/wine.inf.in').read_text()
    sections = dict(re.findall(r'^\[([^]]+)\]\n(.*?)(?=^\[|\Z)', text, re.S | re.M))
    strings = dict(re.findall(r'^(\w+)="([^"]*)"', sections['Strings'], re.M))
    strings.update({'10': r'C:\windows', '11': r'C:\windows\system32'})
    for section in ('Fonts', 'MCI', 'DirectX', 'SessionMgr', 'CurrentVersion'):
        for line in sections[section].splitlines():
            if not line.startswith('HKLM,'):
                continue
            _, key, name, flags, *values = next(csv.reader([line]))
            if section == 'DirectX' and key != r'Software\Microsoft\DirectX':
                continue
            if section == 'SessionMgr' and not key.endswith(r'\Session Manager\Environment'):
                continue
            if section == 'CurrentVersion' and name not in {'SystemRoot', 'InstallerLocation', 'ProgramFilesPath'}:
                continue
            for symbol, path in strings.items():
                key = key.replace('%' + symbol + '%', path)
            if '%' in key:
                raise ValueError(key)
            kind = int(flags or '0', 0) & ~2  # loaded before the saved hives
            if kind == 1:
                value = 'hex:' + bytes(int(v, 16) for v in values).hex(',')
            elif kind == 0x10001:
                value = 'dword:%08x' % int(values[0], 0)
            elif kind in (0, 0x20000):
                data = strings.get(values[0].strip('%'), values[0].replace('%%', '%'))
                value = ('str(2):' if kind else '') + quote(data)
            else:
                raise ValueError(line)
            machine.setdefault(key, {})[name] = value


def hive(name, keys):
    lines = ['WINE REGISTRY Version 2']
    for path, values in sorted(keys.items()):
        lines.append('[' + path.replace('\\', '\\\\') + ']')
        lines.extend(quote(k) + '=' + v for k, v in sorted(values.items()))
    return 'static const char prefix_' + name + '[] =\n' + '\n'.join('    ' + quote(l + '\n') for l in lines) + ';\n'


def generate(windows=None):
    user, machine, dirs = {}, {}, set()
    install(machine)
    if windows:
        drivers = machine[r'Software\Microsoft\Windows NT\CurrentVersion\MCI32']
        for arch in ('system32', 'syswow64'):
            for name in ['cmd.exe', *(json.loads(v) for v in drivers.values())]:
                path = windows / arch / name
                if not path.is_file():
                    raise ValueError(f'Wine prefix refers to missing module {path}')
    for scope, label, pattern, path in shell_folders():
        expanded = pattern
        for variable, base in DIRS.values():
            expanded = expanded.replace(variable, base)
        if expanded != path:
            raise ValueError(f'{label} expands to {expanded}, expected {path}')
        keys = user if scope == 'User' else machine
        keys.setdefault(EXPLORER + r'\User Shell Folders', {})[label] = 'str(2):' + quote(pattern)
        keys.setdefault(EXPLORER + r'\Shell Folders', {})[label] = quote(path)
        dirs.add(path)
    user['Environment'] = {name: quote(TEMP) for name in ('TEMP', 'TMP')}
    dirs.update([TEMP, r'C:\ProgramData\Microsoft', r'C:\users\steamuser\Pictures\Screenshots',
                 r'C:\users\steamuser\AppData\Roaming\Microsoft\Windows\Themes',
                 r'C:\users\steamuser\AppData\Roaming\Microsoft\Windows\AccountPictures'])
    tree = set()
    for name in dirs:
        path = PureWindowsPath(name)
        if path.anchor != 'C:\\' or '..' in path.parts or '%' in name:
            raise ValueError(name)
        tree.update('/'.join(path.parts[1:i]) for i in range(2, len(path.parts)+1))
    return ('/* Generated by horizon-wine/tools/make-prefix.py from Wine wine.inf and shell32. */\n'
            '#ifdef WINE_NX_PREFIX_DIRECTORIES\nstatic const char *const prefix_dirs[] = {\n' +
            ''.join('    ' + quote(s) + ',\n' for s in sorted(tree)) + '};\n#else\n' +
            hive('machine', machine) + hive('user', user) + '#endif\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true')
    parser.add_argument('--windows', type=Path, help='validate against a complete Wine windows directory')
    args = parser.parse_args()
    header = ROOT / 'dlls/ntdll/unix/horizon_prefix.h'
    output = generate(args.windows)
    if args.check:
        if header.read_text() != output:
            raise SystemExit('Wine prefix data is stale')
    else:
        header.write_text(output)

"""Static ARM64EC DXVK feasibility check against a CorkDeck system32 directory."""
import re
import subprocess
import sys
from pathlib import Path
from functools import lru_cache

build = Path(sys.argv[1])
system = Path(sys.argv[2]) if len(sys.argv)>2 else Path(__file__).resolve().parents[2]/'horizon-dlls/switch/wine/drive_c/windows/system32'
modules = {p.name.lower():p for p in (build/'src').glob('*/*.dll')}
assert set(modules) == {'dxgi.dll','d3d8.dll','d3d9.dll','d3d10core.dll','d3d11.dll'}
def inspect(p,opt):
    return subprocess.check_output(['llvm-readobj',opt,str(p)],text=True)
@lru_cache(None)
def exports(p):
    return set(re.findall(r'^  Name: (\S+)',inspect(p,'--coff-exports'),re.M))
missing = set()
for name, path in sorted(modules.items()):
    info=inspect(path,'--coff-load-config')
    assert 'Format: COFF-ARM64EC' in info and 'CHPEMetadata [' in info and '  ARM64EC' in info
    imports=inspect(path,'--coff-imports')
    count=0
    for block in re.findall(r'^Import \{\n(.*?)^\}',imports,re.M|re.S):
        dll=re.search(r'^  Name: (.+)$',block,re.M)[1].lower()
        if dll.startswith('api-ms-win-crt-'): dll='ucrtbase.dll'
        target=modules.get(dll,system/dll)
        symbols=re.findall(r'^  Symbol: (.*?) \((\d+)\)',block,re.M)
        for symbol,ordinal in symbols:
            if not target.is_file() or not symbol or symbol not in exports(target):
                missing.add((dll,symbol or '#'+ordinal))
            count+=1
    assert count>0
    print(name,'ARM64EC with CHPE metadata,',count,'imports')
if missing:
    raise SystemExit('Unresolved imports: '+str(sorted(missing)))
print('All named static imports present. CRT API sets assumed to map to ucrtbase. Dynamic dispatch requires a device test.')

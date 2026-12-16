"""Run Wine's complete native and WoW64 resolver over simulated Switch replies."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory() as d:
    for flags in ([], ['-D__SWITCH2__']):
        subprocess.run(['cc', '-I', root / 'include', '-I', root / 'horizon-wine/syntax',
                        '-DWINE_UNIX_LIB', '-D__WINESRC__', '-D_WIN64', '-DHAVE_GETADDRINFO',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-pthread',
                        *flags, root / 'horizon-wine/tests/ws2_hostname.c', '-o', 'test'],
                       cwd=d, check=True)
        subprocess.run(['./test'], cwd=d, check=True)

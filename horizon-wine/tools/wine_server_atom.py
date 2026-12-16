#!/usr/bin/env python3
"""Build all of Wine's server/atom.c against the in-process host bindings."""
from pathlib import Path
import re
import sys


def generate():
    server = Path(__file__).resolve().parents[2] / "server"
    atoms = (server / "atom.c").read_text()
    unicode = (server / "unicode.c").read_text()
    # The translation unit supplies the server environment and ntdll's
    # already-loaded NLS tables. Preserve every atom function and line number.
    body = re.sub(r'^#include .+$', '', atoms, flags=re.M)
    helpers, = re.finditer(r'^int memicmp_strW\(.*?^unsigned int hash_strW\(.*?^\}', unicode, re.M | re.S)
    return (unicode.split('*/', 1)[0] + '*/\n' +
            f'#line {unicode.count(chr(10), 0, helpers.start()) + 1} "server/unicode.c"\n' +
            helpers[0] + '\n#line 1 "server/atom.c"\n' + body)


if __name__ == '__main__':
    Path(sys.argv[1]).write_text(generate())

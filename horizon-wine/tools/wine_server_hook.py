#!/usr/bin/env python3
"""Use the whole Wine hook implementation with Horizon's server headers."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]


def generate(root=ROOT):
    source = (root / "server/hook.c").read_text()
    license_text, includes = source.split('#include "config.h"', 1)
    headers, body = includes.split('struct hook_table;', 1)
    if any(line.strip() and not line.startswith('#include ') for line in headers.splitlines()):
        raise ValueError("review server/hook.c header changes")
    line = source.count('\n', 0, source.index('struct hook_table;')) + 1
    return license_text + f'#line {line} "server/hook.c"\nstruct hook_table;' + body


if __name__ == '__main__':
    Path(sys.argv[1]).write_text(generate())

#!/usr/bin/env python3
"""Read one CorkDeck run and label the sampled guest PCs by PE image and RVA."""
import argparse
from pathlib import Path
import re


def report(folder, first, limit):
    runtime = (folder / 'autorun_runtime.log').read_text(errors='replace')
    stacks = (folder / 'crash-stacks.log').read_text(errors='replace')
    images = [(int(b, 16), int(n, 16), 'exe') for b, n in re.findall(
        r'^\[IMAGE\] base=(0x\w+) size=(0x\w+)', runtime, re.M)]
    images.extend((int(b, 16), int(n, 16), name) for b, n, name in re.findall(
        r'^\[IMAGE\] ms=\d+ base=([a-fA-F0-9]+) size=([a-fA-F0-9]+) file=(.+)$', stacks, re.M))

    def resolve(pc):
        addr = int(pc, 16)
        hits = {f'{name.strip()}+0x{addr-base:x}' for base, size, name in images
                if base <= addr < base + size}
        return next(iter(hits)) if len(hits) == 1 else 'unresolved'

    frames = {}
    for kind, body in re.findall(r'^\[(FRAME-STALL|GAME-THREAD|GAME-PC|WAIT-EDGE)\] (.*)$', runtime, re.M):
        data = dict(re.findall(r'(\w+)=(\S+)', body))
        if 'frame' not in data:
            continue
        f = frames.setdefault(data['frame'], {'pcs': [], 'edges': []})
        if kind == 'FRAME-STALL' and 'gap_us' in data and 'second' in data:
            f['stall'] = data
        elif kind == 'WAIT-EDGE':
            f['edges'].append(body)
        elif kind == 'GAME-THREAD':
            f['summary'] = body
        elif kind == 'GAME-PC' and 'guest_rip' in data:
            f['pcs'].append(data)
    stalls = [f for f in frames.values() if 'stall' in f and int(f['stall']['second']) >= first]
    for f in sorted(stalls, key=lambda x: -int(x['stall']['gap_us']))[:limit]:
        print(' '.join(f'{k}={v}' for k, v in f['stall'].items()))
        print(' ', f.get('summary', 'No main-thread samples recorded'))
        for edge in f['edges']:
            print('   ', edge)
        for p in f['pcs']:
            print('   ', resolve(p['guest_rip']), ' '.join(f'{k}={v}' for k,v in p.items() if k != 'frame'))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder', type=Path)
    parser.add_argument('--from-second', type=int, default=0, help='Relative to first present')
    parser.add_argument('--limit', type=int, default=5)
    args = parser.parse_args()
    report(args.folder, args.from_second, args.limit)

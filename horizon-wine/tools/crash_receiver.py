"""Receive CorkDeck heartbeats and stack records, or symbolize a saved SD/Wi-Fi log."""
import argparse
import datetime
from pathlib import Path
import re
import socket
import subprocess
import time

STACK = re.compile(rb'\[STACK\] event=[a-zA-Z0-9_]+(?: [a-z]+=[0-9a-f]+)+ frames=(?:[0-9a-f]+(?:,[0-9a-f]+)*)?')
LAST_CALL = re.compile(rb'\[LAST-CALL\] ms=[0-9]+ handle=[0-9a-f]+ module=[a-zA-Z0-9_.]+ id=[0-9a-f]+ base=[0-9a-f]+ handler=[0-9a-f]+')
GPU = re.compile(rb'\[GPU\] op=vk[A-Za-z0-9]+(?: [a-z_]+=-?[0-9a-f]+)+')
HEALTH = re.compile(rb'\[HEN\](?: [a-z_][a-z0-9_]*=(?:0x[0-9a-f]+|-?[0-9]+))+')


def receive(args):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind((args.bind, args.port))
        sock.settimeout(2)
        deadline = time.monotonic() + args.seconds
        with args.log.open('a', buffering=1) as log:
            print('Listening for CorkDeck', sock.getsockname(), 'from', args.source, flush=True)
            while time.monotonic() < deadline:
                try:
                    raw, peer = sock.recvfrom(1024)
                except socket.timeout:
                    continue
                if peer[0] != args.source or not (STACK.fullmatch(raw) or GPU.fullmatch(raw) or LAST_CALL.fullmatch(raw) or HEALTH.fullmatch(raw)):
                    continue
                stamp = datetime.datetime.now().astimezone().isoformat(timespec='milliseconds')
                print(stamp, raw.decode('ascii'), file=log)


def symbolize(args):
    rows, addresses = [], {}
    for line in args.log.read_text(errors='replace').splitlines():
        if '[LAST-CALL] ' in line:
            entry = line.split('[LAST-CALL] ', 1)[1]
            if not LAST_CALL.fullmatch(('[LAST-CALL] ' + entry).encode()):
                continue
            fields = dict(item.split('=', 1) for item in entry.split())
            # Resolve the entry point itself. This is not a sampled fault PC.
            fields.update(pc=fields['handler'], frames='')
        elif '[STACK] ' in line:
            fields = dict(item.split('=', 1) for item in line.split('[STACK] ', 1)[1].split() if '=' in item)
        else:
            continue
        base = int(fields['base'], 16)
        frames = []
        # The fault PC is exact. Saved LR values point past the AArch64 call.
        for value, adjust in [(fields['pc'], 0)] + [(v, 4) for v in fields['frames'].split(',')]:
            if not value or value == '0':
                continue
            offset = int(value, 16) - base - adjust
            if base and 0 <= offset < 0x100000000:
                addresses[offset] = None
                frames.append(offset)
            else:
                frames.append('external 0x' + value)
        rows.append((line, frames))
    if addresses:
        result = subprocess.run([args.addr2line, '-f', '-C', '-e', str(args.elf)],
                                input=''.join(f'{a:x}\n' for a in addresses), text=True,
                                capture_output=True, check=True).stdout.splitlines()
        for i, address in enumerate(addresses):
            addresses[address] = f'{address:#x} {result[2*i]} at {result[2*i+1]}'
    for line, frames in rows:
        print(line)
        for frame in frames:
            print('  ', addresses.get(frame, frame))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--elf', type=Path, help='Symbolize instead of listening')
    parser.add_argument('--addr2line', default='/opt/devkitpro/devkitA64/bin/aarch64-none-elf-addr2line')
    parser.add_argument('--source')
    parser.add_argument('--bind', default='127.0.0.1')
    parser.add_argument('--port', type=int, default=32145)
    parser.add_argument('--seconds', type=int, default=1800)
    args = parser.parse_args()
    if args.elf:
        symbolize(args)
    elif args.source:
        receive(args)
    else:
        parser.error('--source is required to listen')

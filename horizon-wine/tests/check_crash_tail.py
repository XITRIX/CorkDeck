#!/usr/bin/env python3
"""An interrupted game keeps a bounded trace even when the next game runs."""
from pathlib import Path
import subprocess
import tempfile

runtime = (Path(__file__).resolve().parents[1] / 'source/runtime.c').read_text()
start = runtime.index('static void report_crash_tail(')
helper = runtime[start:runtime.index('\n}', start) + 2]
fixture = r'''
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#define RUNTIME_LOGS "."
''' + helper + r'''
int main(int argc, char **argv)
{
    (void)argv;
    report_crash_tail("report", argc > 1 ? 4102444800LL : 0);
}
'''
with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    (root/'report').mkdir()
    src = root/'crash-stacks.log'
    dest = root/'report/crash-tail.log'
    subprocess.run(['cc','-x','c','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',
                    '-', '-o','test'], input=fixture,text=True,cwd=work,check=True)
    def recover(*args):
        subprocess.run(['./test', *args], cwd=work, check=True)
    recover()
    assert not dest.exists()
    src.write_bytes(b'one\ntwo\npartial')
    recover('stale')
    assert not dest.exists()
    recover()
    assert dest.read_bytes() == b'one\ntwo\n'
    records = b'[STACK] event=previous\n' * 4000 + b'[STACK] event=last\n'
    src.write_bytes(records)
    recover()
    assert src.read_bytes() == records
    src.write_bytes(b'next game\n')
    tail = dest.read_bytes()
    assert 16000 < len(tail) <= 16384
    assert tail.startswith(b'[STACK]') and tail.endswith(b'[STACK] event=last\n')
    assert records.endswith(tail)

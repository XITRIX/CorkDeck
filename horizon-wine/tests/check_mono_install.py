"""Integration check with the pinned WineHQ tar.xz and offline MSI staging tree."""
import argparse
import hashlib
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("archive", type=Path)
parser.add_argument("mono_tree", type=Path, help="mono-2.0 staged by stage-wine-mono.py for both architectures")
parser.add_argument("--game", type=Path, help="optional managed PE32 for detection")
parser.add_argument("--live", action="store_true", help="use WineHQ for the first successful install")
args = parser.parse_args()
fixture = r'''
#include <stdio.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "steam_prerequisites.h"
static int installing, cancel_at;
static int cancel(void *ctx) { (void)ctx; return cancel_at && installing >= cancel_at; }
static void progress(void *ctx, const struct steam_prereq_progress *view) {
    (void)ctx;
    assert(view->downloaded <= view->total);
    if (view->installing) installing = view->downloaded / 1048576;
}
int main(int argc, char **argv) {
    assert(argc >= 4);
    unsigned arch = atoi(argv[1]);
    cancel_at = atoi(argv[2]);
    if (argc > 4) {
        struct steam_prereq_missing deps;
        assert(steam_prereq_missing(".", argv[4], &deps) && deps.managed && !deps.architecture);
    }
    struct steam_prereq_callbacks cb = {NULL, cancel, progress};
    unsigned error = steam_mono_install(".", arch, &cb);
    printf("guest=%u result=%u unpacked=%d MiB\n", arch, error, installing);
    fflush(stdout);
    if (!strcmp(argv[3], "cancel")) assert(error == STEAM_PREREQ_CANCELLED);
    else if (!strcmp(argv[3], "conflict")) assert(error == STEAM_PREREQ_CONFLICT);
    else if (!strcmp(argv[3], "path")) assert(error == STEAM_PREREQ_PATH);
    else if (!strcmp(argv[3], "ready")) assert(!error && !installing);
    else assert(!error && installing > 0);
    if (!error) assert(steam_mono_ready(".", arch));
    return 0;
}
'''


def digest(path):
    return hashlib.sha256(path.read_bytes()).digest()


with tempfile.TemporaryDirectory() as work:
    card = Path(work)
    windows = card / "drive_c/windows"
    dest = windows / "mono/mono-2.0"
    cache = windows / "AutorunPrerequisites/wine-mono-11.3.0-x86.tar.xz"
    cache.parent.mkdir(parents=True)
    (windows / "syswow64").mkdir()
    src = root / "source/steam"
    sources = [str(src / ("steam_" + n + ".c")) for n in ("prerequisites", "file", "content", "wire")]
    flags = shlex.split(os.environ.get("CFLAGS", "")) + shlex.split(os.environ.get("LDFLAGS", ""))
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-Wno-deprecated-declarations", "-fsanitize=address,undefined", "-I", str(src),
                    *flags, *sources, "-x", "c", "-", "-lcurl", "-lmbedcrypto", "-llzma", "-lzstd",
                    "-lz", "-o", "test"], cwd=card, input=fixture, text=True, check=True)

    def run(arch, result, cached=True, cancel=0):
        if cached:
            shutil.copyfile(args.archive, cache)
        cmd = ["./test", str(arch), str(cancel), result]
        if args.game:
            cmd.append(str(args.game.resolve()))
        subprocess.run(cmd, check=True, cwd=card)
        assert not list(card.rglob("*.corkdeck-new"))

    def verify(both):
        expected = {p.relative_to(args.mono_tree) for p in args.mono_tree.rglob("*")
                    if p.is_file() and (both or "x86_64" not in str(p.relative_to(args.mono_tree)))}
        assert expected == {p.relative_to(dest) for p in dest.rglob("*") if p.is_file()}
        for name in expected:
            assert digest(dest / name) == digest(args.mono_tree / name), name
        assert not cache.exists()
        print(f"Verified {len(expected)} runtime files against the MSI", flush=True)

    outside = card / "unrelated"
    outside.mkdir()
    (windows / "mono").symlink_to(outside, target_is_directory=True)
    run(0, "path")
    assert not list(outside.iterdir())
    (windows / "mono").unlink()
    run(0, "cancel", cancel=14)
    assert not cache.exists() and not (dest / "bin/libmono-2.0-x86.dll").exists()
    run(0, "install", cached=not args.live)
    verify(False)
    core = dest / "lib/mono/4.5/mscorlib.dll"
    modified = core.stat().st_mtime_ns
    run(0, "ready", cached=False)
    (dest / "lib/x86/SDL3.dll").unlink()
    run(0, "install")
    verify(False)
    run(1, "install")
    verify(True)
    assert core.stat().st_mtime_ns == modified
    core.write_bytes(b"custom")
    run(1, "conflict", cached=False)
    assert core.read_bytes() == b"custom"

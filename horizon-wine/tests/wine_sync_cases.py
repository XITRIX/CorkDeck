"""Use identical selected Wine test bodies in the host adapter and Windows probes."""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def cases(root=ROOT):
    nt = (root / "dlls/ntdll/tests/sync.c").read_text()
    kernel = (root / "dlls/kernel32/tests/sync.c").read_text()

    def section(source, function, start, end):
        body = source.split("void " + function + "(void)", 1)[1].split("\n}", 1)[0]
        begin = body.index(start)
        return body[begin:body.index(end, begin)]

    # Use an unnamed event here. Named object lookup and process creation
    # require different fixtures. Fail on source drift rather than skip a case.
    event = section(nt, "test_event", "status = pNtSetEvent( event, &prev_state );", "pNtClose(event);")
    mutant = section(nt, "test_mutant", "/* new */", "/* abandoned */")
    abandoned = section(nt, "test_mutant", "CloseHandle( thread );", "NtClose( mutant );").split(";", 1)[1]
    client = (root / "dlls/ntdll/unix/sync.c").read_text()
    methods = []
    for name in ("NtQueryMutant", "NtReleaseMutant"):
        start = client.index("NTSTATUS WINAPI " + name + "(")
        methods.append(client[start:client.index("\n}", start) + 2])
    signal = section(kernel, "test_signalandwait", "/* invalid parameters */", "/* try a registry key */")
    single = section(kernel, "test_WaitForSingleObject", "signaled = CreateEventW(", "/* waitable pseudo-handles")
    if single.count('modify_handle(') != 9:
        raise ValueError("review Wine handle-tag case boundaries")
    multiple = section(kernel, "test_WaitForMultipleObjects", "/* create the maximum", "/* run same test")
    if event.count("ok(") < 15 or "ReleaseSemaphore" not in signal or "10000" not in signal or "MAXIMUM_WAIT_OBJECTS" not in multiple:
        raise ValueError("review Wine synchronization case boundaries")
    return (root / "horizon-wine/tests/wine_sync_cases.c").read_text().replace(
        "/* WINE_EVENT */", event).replace("/* WINE_SIGNAL */", signal).replace(
        "/* WINE_MULTI */", multiple).replace("/* WINE_MUTANT */", mutant).replace(
        "/* WINE_ABANDONED */", abandoned).replace("/* WINE_MUTANT_CLIENT */", "\n".join(methods)).replace(
        "/* WINE_SINGLE */", single)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("--bin", type=Path, help="llvm-mingw bin directory")
    args = parser.parse_args()
    toolchain = args.bin or next((ROOT / "horizon-wine/toolchains").glob("llvm-mingw-*/bin"))
    args.out.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory() as temp:
        source = Path(temp) / "wine-sync.c"
        source.write_text(cases())
        for arch in ("i686", "x86_64"):
            exe = args.out / ("wine-sync-" + arch + ".exe")
            subprocess.run([str(toolchain / (arch + "-w64-mingw32-clang")), "-Os", "-Wall",
                            "-Wextra", "-Werror", str(source), "-lntdll", "-o", str(exe)], check=True)
            print(exe)

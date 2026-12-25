"""Replay a Wine Mono startup failure and other session endings."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / "source/runtime.c").read_text()


def function(signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2] + "\n"


fixture = r'''
#include <assert.h>
#include <string.h>
static int runtime_steam_dialog, runtime_steam_service_missing;
static int runtime_fault_kind, runtime_steam_load_failed, runtime_mono_missing;
static unsigned wine_nx_program_exited, wine_nx_program_exit_code = ~0u;
#define log_line(fmt, msg) ((void)(msg))
''' + function("void wine_nx_runtime_trace( const char *msg )\n{") + function(
    "static const char *runtime_end_reason(") + r'''
#define expect(frames, text) assert(!strcmp(runtime_end_reason(frames, "fault"), text))
int main(void)
{
    expect(0, "closed from outside");
    wine_nx_program_exited = 1;
    expect(0, "ended without showing a frame");
    wine_nx_runtime_trace("0004:err:mscoree:CLRRuntimeInfo_GetRuntimeHost Wine Mono is not installed");
    expect(0, "Wine Mono is not installed");
    expect(1, "closed by the application");
    wine_nx_program_exit_code = 0;
    expect(0, "ended without showing a frame");
    runtime_steam_dialog = 'S';
    expect(0, "ended without showing a frame");
    wine_nx_program_exit_code = 0x53;
    expect(0, "Steam application load error S:0000065432");
    wine_nx_runtime_trace("[NXSCM] missing service=Steam Client Service access=4");
    expect(0, "Steam application load error S:0000065432 (Steam Client Service lookup also failed)");
    expect(1, "closed by the application");
    runtime_steam_dialog = '6';
    runtime_steam_load_failed = 1;
    expect(0, "Steam application load error 6:0000065432");
    runtime_fault_kind = 1;
    expect(0, "fault");
}
'''
with tempfile.TemporaryDirectory() as work:
    subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-x", "c", "-", "-o", "test"], cwd=work, input=fixture, text=True, check=True)
    subprocess.run(["./test"], cwd=work, check=True)

# A crash may be filed by a newer binary on the next launch.
recovery = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <errno.h>
#define RUNTIME_DIR "."
#define RUNTIME_LOGS "."
#define REPORTS_DIR "./reports"
#define REPORTS_RUNNING REPORTS_DIR "/running.txt"
#define CORKDECK_VERSION "new"
#define WINE_NX_RUNTIME_BUILD "nx-new"
#define log_line(...) ((void)0)
static char report_dir[640], report_log[640];
static unsigned int report_app, session_app = 9;
static int runtime_log_failures_only;
static long long report_start;
struct app_session {
    long long start;
    unsigned seconds, exit_code;
    char build[24], note[128];
};
#define app_record_add_session(dir, id, session) puts((session)->build)
''' + "".join(function(name) for name in (
    "static int write_line(", "static void trim_line(", "static int read_first_line(",
    "static int report_copy(", "static void report_session(",
    "static void report_begin( const char *name, const char *log_path )\n{",
    "static void report_recover( void )\n{")) + r'''
int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1) report_begin("Game", "Game.log");
    else report_recover();
}
'''
with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-x", "c", "-", "-o", "test"], input=recovery, text=True, cwd=work, check=True)
    subprocess.run(["./test", "begin"], cwd=work, check=True)
    marker = root / "reports/running.txt"
    fields = marker.read_text().strip().split("\t")
    assert fields[4:] == ["Game", "new", "nx-new"]
    report = root / fields[0] / "session.txt"
    for suffix, version, runtime, history in [
        (["old", "nx-old"], "old", "nx-old", "old"),
        ([], "unknown", "nx-amd64-fex-2706", "nx-amd64-fex-2706"),
        ([], "unknown", "unknown", "unknown"),
    ]:
        marker.write_text("\t".join(fields[:5] + suffix) + "\n")
        if runtime != "unknown":
            (root / "Game.log").write_text("[LOG] start\n[BUILD] nx-amd64-fex-2706\n")
        else:
            (root / "Game.log").unlink()
        assert subprocess.check_output(["./test"], cwd=work, text=True).strip() == history
        assert not marker.exists()
        data = report.read_text().splitlines()
        assert "program=Game" in data and f"build=CorkDeck {version} ({runtime})" in data
        assert "exit-code=unknown" in data and "frames=unknown" in data
        report.unlink()

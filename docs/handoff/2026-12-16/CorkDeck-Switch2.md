# CorkDeck on Switch 2 with kaiHEN

**[Resume with the 17 December handoff](../2026-12-17/CorkDeck-Switch2.md).** The build, session and symbol references below are historical.

Handover for 16 December 2026, Malta time. Workspace `/Volumes/Data/Dev/CorkDeck`, branch `main`, HEAD `33469212` (Switch 2 initial support). The tracked source and embedded x64 DLL include the latest changes. The working tree was clean before this document.

## Wreckfest investigation as of 16 December

**Wreckfest startup is unresolved. Collect the latest SD logs before another launch or upload.** There is already a newer WiFi session than the last downloaded SD logs. The user has not confirmed the outcome of that session. If FTP is unavailable, ask the user to open it in HBMenu and keep the console awake. If they are testing, preserve the session and follow the WiFi log first.

1. Check the timestamps and session boundaries in `hen-health.log`. Download the three SD logs below under a fresh filename prefix. Verify the run by looking at build lines, loaded modules and sample cadence. A repeated filename alone cannot identify the build.
2. Check for the three import warnings below. If still present, inspect CorkDeck's payload selection, upgrade and launch path. Check which local DLL Wine loaded. The embedded DLL was verified locally, but its activation for Wreckfest is unconfirmed.
3. If those warnings disappeared, find the last completed loader call and first unfinished call, any exception, failed mapping, exit or thread teardown. Compare both runtime logs since either can end mid-line. Symbolize native frames with the matching ELF. A periodic sample is only a location observed during execution.
4. If there is no terminal record, inspect the last ARM64EC transitions in `horizon-wine/source/arm64ec_box64_unix.c` (`run_guest`) and `wow64_box64_engine.c` (`wine_nx_box64_stop_at`). Prefer bounded entry/return records around the last operation over more global logging. Check the exception recorder and whether the SD consumer drained before process death. Do not infer a Box64 fault, GPU issue or kaiHEN failure just from missing output.
5. Where evidence supports a fix, implement it, test, rebuild and replace the main NRO over FTP. Ask for one Wreckfest launch and the exact screen or HOS message. Confirm HBMenu still opens. Once stable, retest Animal Well for smooth video, clean audio and exit.

## Hardware and user constraints

- Keep Box64 dynarec and **direct block linking enabled**. Retain the existing fallback. Animal Well ran smoothly with audio and video after direct linking. It is the known working reference. Wreckfest is a separate startup problem.
- Replace only `/switch/wine/wine-nx-runtime.nro`. No additional HBMenu entries. Preserve games, Steam session, profiles and original DLL backups. Use CorkDeck's bundled library upgrade path. Do not retrieve proprietary game binaries for diagnosis.
- Holding **+ and −** together was the working Wine exit path to HOME. Earlier builds could leave HBMenu unusable. Distinguish an app crash from a HEN failure by testing HBMenu after exit. The kaiHEN source is at `/Users/xitrix/Documents/Dev/kaihen`. No HEN change is needed for the next log check.
- The user prefers a tested build and verified install whenever there is a clear fix. Report hardware validation separately from build and transfer success.

## Evidence by build

| NRO SHA-256 prefix | Evidence |
| --- | --- |
| `a60596f8bc14` | SD prefix `wf9-`. Wine requested a 64 KiB import stub buffer with type `0x3000`. The old predicate missed it. `stub=0 native_perm=5` meant read/execute when Wine needed to write. |
| `eb14bf5901d1` | SD prefix `wf10-`. Confirmed `stub=1 native_perm=3` (read/write), game code running and over 174,000 direct links on WiFi. User reported another crash. Last SD output cuts off during an API-set load around 4 seconds. No terminal stack. Three missing imports below. |
| `ad4653a98f1b` | Latest installed and read back over FTP. Includes missing exports and denser startup sampling. No matching SD logs retrieved yet. WiFi at 01:06:43 is consistent with this build by timing, sample interval and symbol offsets. No user-confirmed result. |

Full installed SHA-256 is `ad4653a98f1b69acb46b8c546a413ff3c1b4f129d30730b8921385ed2c3f1061`. Rechecked the local NRO at handover. The last readback was at installation.

The newer WiFi progress records at 3310, 3411 and 3511 ms show guest RIP moving from `0x140173260` to `0x140253241` and `0x14025a1f6`. The last two targets were `0x1800d077c`. With the latest ELF, native frame `0x83be3bc` minus base `0x8000000` resolves to `run_guest`. Last heartbeat at 3536 ms had zero reported faults and presents. Packets can arrive out of order. Use the record sequence and elapsed time. These observations cannot establish the faulting instruction.

## Changes already made

- `dlls/ntdll/signal_arm64ec.c` adds MEM_RESERVE on a null-base commit. In `dlls/ntdll/unix/virtual.c`, `kaihen_guest_stub_page` accepts both forms for the matching ntdll allocation, keeps guest execute semantics and maps the host buffer RW. `horizon-wine/source/runtime.c` registers the mapped EC ntdll range and logs permissions. This fix is hardware-confirmed.
- `horizon-wine/assets/steamworks/source/local.cpp` now exports `SteamGameServer_RunCallbacks` (no-op), `SteamInternal_GameServer_Init` (false) and `SteamGameServer_GetHSteamUser` (zero). The local library has no dedicated server. Wine previously created missing-function stubs, but no trace proved a call to one.
- Rebuilt only `horizon-wine/assets/steamworks/steam_api64.dll`. SHA-256 `b719a02db353c40c69f46bb6969be0b01f4c2aeba254eb93e5af5cb2772b9703`, 587776 bytes. Export comparison showed exactly three additions. `horizon-wine/source/steam/steam_local.c` accepts the previous hash for upgrades. The new DLL was found byte-for-byte in the installed build's local NRO. If rebuilding the DLL, use the asset source above, which differs from `tools/steamworks/local.cpp`. Local rebuild script and headers are in `$D/wf-abi/`. Review the script before use. CMake embeds the DLL but does not regenerate it.
- `horizon-wine/source/diagnostics/crash_recorder.c` samples at 25 ms in the first second, 100 ms through second ten and 2 s thereafter when execution enters a sampling point. `runtime.c` flushes Wreckfest loader lines immediately. Review diagnostic overhead once stable.

## Collect and symbolize

Run from the repo root. These paths are local to this Mac. Temporary files can disappear, so preserve matching ELFs and logs before rebuilding. FTP was last available at `192.168.1.182:5000`. The receiver used Mac address `192.168.1.214` on UDP 32145. Confirm addresses if the network changes.

```sh
export D=/private/tmp/corkdeck-kaihen-memory/round2/d3d12
mkdir -p "$D"
lsof -nP -iUDP:32145
tail -n 12 "$D/hen-health.log"
```

If no listener is bound, run this in a separate terminal before testing. The receiver expires after two hours. A bound socket alone does not prove new packets are arriving.

```sh
python3 horizon-wine/tools/crash_receiver.py "$D/hen-health.log" \
  --bind 192.168.1.214 --source 192.168.1.182 --seconds 7200
```

Read-only SD download when FTP is open. Keep the printed directory for symbolization.

```sh
export RUN=$(mktemp -d "$D/wreckfest-XXXXXXXX")
echo "$RUN"
python3 - <<'PY'
from ftplib import FTP
from pathlib import Path
import os
with FTP() as ftp:
    ftp.connect("192.168.1.182", 5000, timeout=20)
    ftp.login()
    ftp.cwd("/switch/wine/logs")
    for name in ("Wreckfest_x64.log", "autorun_runtime.log", "crash-stacks.log"):
        with (Path(os.environ["RUN"]) / name).open("xb") as out:
            ftp.retrbinary("RETR " + name, out.write)
PY
tail -n 25 "$RUN"/*.log
python3 horizon-wine/tools/crash_receiver.py "$RUN/crash-stacks.log" --elf "$D/ad4653a98f1b.elf"
```

Use `$D/eb14bf5901d1.elf` for `$D/wf10-crash-stacks.log`. The symbolizer handles native addresses. Guest RIPs and Wine PE targets require their own module bases. The local Wine ntdll disassembly is `$D/ntdll-dis.txt`.

## Test, build and deploy

These four checks passed for the current build. They do not execute Wreckfest.

```sh
python3 horizon-wine/tests/check_steam_payload.py
python3 horizon-wine/tests/check_crash_recorder.py
python3 horizon-wine/tests/check_box64_links.py
python3 horizon-wine/tests/check_kaihen_stub_page.py
git diff --check
env DEVKITPRO=/opt/devkitpro PATH="/opt/devkitpro/tools/bin:$PATH" \
  cmake --build horizon-wine/build-switch2 --target wine-nx-runtime-nro -j 10
```

After a successful build, archive its symbols. Confirm that FTP is open and the user is done testing before replacing the main app.

```sh
B="$PWD/horizon-wine/build-switch2/wine-nx-runtime"
shasum -a 256 "$B.nro"
prefix=$(shasum -a 256 "$B.nro" | cut -c1-12)
cp "$B.elf" "$D/$prefix.elf"
```

The previous deployment helper was `$D/../install-main.py`. It imports `/private/tmp/corkdeck-dll-ftp.XYKUK2nb/ftp-transfer.py`. Both existed at handover. Review the helper's hardcoded endpoint and obsolete test-file cleanup list before use. It stages the NRO, saves the previous build locally and verifies by downloading and hashing the installed file. If either helper is missing, use the same staged replacement and readback procedure. Keep the previous NRO recoverable until verification succeeds.

```sh
python3 "$D/../install-main.py" "$B.nro"
```

Require the printed installed hash to match the local SHA-256. Do not commit logs, game files, session data or temporary build products.

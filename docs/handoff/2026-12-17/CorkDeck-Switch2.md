# CorkDeck on Switch 2 with kaiHEN · 17 December 2026

**Active experiment — Vulkan polling and relocatable DLLs**. Build `83190abcc631`. Run Goddess Reflux twice through score, wait 15 s after each count, exit with + and − each time. First run rebuilds the cache. Compare [BOX64-DLL] hits and rebased (subset of hits at a different image base), [BOX64-CACHE] overall hits, [VK-QUERY] cumulative fast_query/fast_fence/fast_event, not_ready, yields, wait, max_us, submit_errors and [VK-POLL] longest sampled streak per reporting window. Relate polling TIDs to [EVENT-SET], [EVENT-WORK] and [EVENT-DEPENDENCY] at the long frame. Concurrent submits cover all queues. No per-query submission attribution. Symbols in $D/83190abcc631.elf and host checks in $D/vkops, tests/box64_vk_host.c and tests/check_box64_disk_cache.py.

Repeated nonblocking VK_NOT_READY may yield after 64 polls and 100 µs, spaced at least 250 µs apart. Every query still reaches the driver. Signature-checked native calls use Wine handlers. Blocking queries retain the ordinary transition. Same-image DLL literals require Box64 relocation metadata. Unsupported blocks recompile. Check for regressions in first-launch compilation, warm hit rate and latency.

**Hardware baseline**. Build 022138cf14bf logs in $D/workerplay. Warm 47,468/132,637 hits, 316/1,893 DLL hits. Last 50 s 42.22 FPS with 23 gaps ≥50 ms and 9 ≥100 ms. Warm frame 1792 took 824 ms. TID 4 spent 689 ms on event 6324 with 686 timeouts. Setter 120 had waited ~378 ms for 116 on 1204. Separate worker 120 samples showed vkGetQueryPoolResults at winevulkan+0x4366c. Query contention remains a hypothesis.

**Previous experiment — score event setters, synchronization and DLL translations**. Build `022138cf14bf`. Compare two runs of Goddess Reflux through score, wait 15 seconds before each + and − exit. [SINGLE-OBJECT] id joins to [EVENT-SET] and [EVENT-WORK] records after repeated timeouts on an auto-event. [EVENT-DEPENDENCY] identifies the worker’s most recent queued single wait ≥100 µs within one second, when observed. Guest points are sampled boundaries at least 20 ms apart. A setter may run after the frame. Only one event is watched at once for up to 500 ms after each 16th timeout. A signal does not prove which task imposed a dependency.

[NATIVE-LEAF] adds batched cs_enter, cs_leave and srw_enter counts. Shared waiters may be invisible, so exclusive SRW release stays in Wine. [BOX64-DLL] shows eligible mapping count and DLL subset of [BOX64-CACHE] counters. Largest ordinary RX range of nonhybrid AMD64 DLLs only, same address and code digest, 24 descriptors and 16 MiB DLL budget within 48 MiB shared buffer. Check cold saves and warm hits. Tests and symbols in $D/workerops and $D/022138cf14bf.elf.

**Hardware baseline**. 52d54bc94d10 logs in $D/scoreplay. Warm hits 47,140 of 132,436 (35.6%). Last 50 reported seconds 41.14 FPS, 31 gaps ≥50 ms and 13 ≥100 ms. Warm frame 2008 took 806 ms with 665 timed-out waits on event 6436. Last setter 356. Frame 2010 showed one wake, last setter 120. Neither is confirmed as the source of the delay.

**Previous experiment — score waits and native runtime calls**. Build `52d54bc94d10` skips the extra migration yield on a timeout after a direct condition wait. Unqueued timeouts and polls retain the original yield. No forced signals or shortened deadlines. Score freeze cause is still unconfirmed. Compare [SINGLE-WAIT] total, max, polls, timeouts and extra_yields_avoided against [SINGLE-OBJECT] queued time, wake latency and creator/setter for the busiest queued object. Object metadata describes its longest wait. These are completed waits between presents. [WAIT-EDGE] still only retains waits of at least 10 ms. See source/single_report.h and tests/check_timed_wait_yield.py.

[NATIVE-LEAF] reports cumulative batched inline TlsGetValue (first 64 slots), RtlQueryPerformanceCounter and RtlQueryPerformanceFrequency calls, in batches of 256 per thread. Installed DLL disassembly in $D/scoreops. Cache adds symbolic Box64 helper and SIMD mask rebinding and replay for blocks with only static lock registrations. Mixed lock queries and registrations use regular compilation. Test twice through scoring with 15 s after each count before clean exit. Measure the warm run against $D/memplay/autorun_runtime.log.

**Hardware baseline**. ae3e21c0f86f reused 46,922 of 132,613 publications (35.4%). The 19.83 s loading stall did not recur. Warm load transition 1.09 s, scoring frame 1726 took 810 ms with 34/39 samples in single wait at guest 0x1411c497c, handle 0x1928. Only 13 µs of futex waiting. No matching queued wait above 10 ms in retained history.

**Previous experiment — ARM64EC memory calls and cache coverage**. Build `ae3e21c0f86f`. Switch ucrtbase.dll SHA-256 matched local 6021e65a3088. At a native Box64 dispatch stop, the pinned memcpy, memmove and memset entries use host operations up to 16 KiB on ordinary committed pages. Fallback for other signatures, nested calls, stepping, native returns, large copies or unusual memory. See `source/box64_memops.h` and `tests/box64_memops_host.c`. The cache now handles fixed-image data literals, checked cross-page code and up to six read-only lock queries, rechecked before reuse. No DLL translation caching. Host tests passed, device measurements pending.

Test twice, using the same timing when leaving the title screen. Compare the second launch to `$D/futexplay/autorun_runtime.log`. Check [CRT-GATE] seen/mismatch masks (1 copy, 2 move, 4 set), [CRT-MEM] busiest three workers by interval_calls. Other counts and sample_ns are cumulative per TID. Timing samples every 256th call cover successful inline operations only. Check last_return near 0x1412b8359 across workers. Compare [BOX64-CACHE] to db_pub in WiFi, [FUTEX-ALERT] to [FRAME-STALL]. Wait 15 seconds after scoring before clean quit.

**Previous device results**. Build `909a90dc3c86` warm cache 35,931 hits of 132,759 publications (27.1%). Frame 252 lost 19.833 s, 18.092 s in 1,403 alert waits, 1,086 timeouts, max observed wake 170 µs, no wake errors. Worker 132 repeatedly returned to ucrtbase+0xf8db8 (memcpy), with about 15 million guest runs during the gap. That counter includes other calls. No proof that copies caused the stall. Separate 836 ms frame 1014 at scoring was mostly single-object waiting.

**Previous experiment — Wine alert deadlines and expanded Box64 cache.** Build `909a90dc3c86` keeps direct links, guarded native returns, recycling, heap and decoder settings. Relative alerts now use a monotonic deadline. A final atomic exchange consumes a signal racing with timeout. Kernel wait errors terminate the retry loop. The per-thread alert slot is shared across Wine address waits. RtlWaitOnAddress passes NULL to NtWaitForAlertByThreadId, so the slot cannot identify the original guest lock.

Check `[FUTEX-ALERT]` on long frames. Calls and total time cover completed game-thread alert waits between presents. Long waits spanning frames are attributed to the completion frame. guest_rip and requested_us describe the longest wait. sender and sender_pc describe the longest observed signal-to-return delay, using the sender's last guest entry when available. Matches are approximate. All wake failures include other threads and keyed waits. Drops count skipped diagnostic updates. See `source/alert_report.h` and `tests/check_alert_deadlines.py`.

The main EXE cache now accepts checked prefixes, secondary entries, CALL/RET metadata and symbolic CALL cells rebound before publication. Test Goddess Reflux twice through score count, waiting 15 seconds before each + and − exit. First launch should reject the old runtime cache and save on clean exit. Compare loaded, hits, added, rejected and saved on the second run. Host tests passed. Device performance pending.

**Baseline** `9df1a9d5d54f`, logs in `$D/objplay`. Cold prev1.log saved 17,242 records. Warm autorun_runtime.log loaded them in 52 ms and hit 17,215 times across 132,661 publications. Frame 100 at 47.4 vs 47.1 seconds. Warm frame 543 showed a separate 13.536 s loading gap, guest RIP 0x1412d3544 and futex 0x5738440000 in the final sample window. Compare separately with scoring at 0x1411c497c. No confirmed cause yet.

`[WAIT-EDGE]` associates up to four completed queued single-object waits ≥10 ms with each retained frame by overlap. Use object ID, handle and guest RIP together. Owner refers to a thread or mutex owner on entry. Events have a creator and last setter. Notifier identifies the connection that satisfied the wait. notifier_rip is its last guest entry if the signaling thread ran that guest directly. Zero means unavailable. wake_us measures the time between signaling and the waiter resuming under the object lock. Negative means no matching signal observed. A timeout, polling wait or legacy path may lack a notifier. An outstanding wait may cross a report boundary. See `source/wait_report.h`, `source/wait_trace.h` and `dlls/ntdll/unix/horizon.c`.

**Captured on hardware** in `$D/threadplay`. Frame 1420 took 831,488 µs. TID 4 spent 135,235 µs on CPU over 811,613 µs observed. 33/41 samples were in NtWaitForSingleObject. All seven retained single-wait PCs showed guest 0x1411c497c (EXE+0x11c497c), handle 0x1934. The same pair recurred on frames 1421 and 1422. This PC appeared with other handles earlier. No object type, signaling thread or timeout result was recorded. Correlate timed wait begin/end with the underlying object identity, signaler TID and guest RIP in the next diagnostic. Do not hardcode the handle. Aggregate translator time across threads was 367 ms. No main-thread translator sample. A separate 296 ms gap at frame 1488 showed 278 ms CPU over 284 ms. Close balanced all 9,752 maps.

The previous run `$D/slotsplay` on `0335237a6c12` reached 125 MiB and completed without recycling, JIT faults or leaked guest maps. Windows ending 412/422/432/442 averaged 29.3 FPS with 120 gaps ≥50 ms and 17 ≥100 ms. Frame 16478 at second 424 took 622,898 µs after four worker joins. The 464 new blocks, 156 ms translator time, 109 maps and decoder replacement coincided with the gap. Aggregate wall times overlap. No sweep ran. Compare the next first score transition by media and worker events.

Run `python3 horizon-wine/tools/game_stalls.py "$RUN" --from-second 40` on a directory holding both SD logs. For gaps ≥150 ms, `[GAME-THREAD]` reports sampled states, CPU time across the sample span and the actual Wine TID. Prior sessions matched launch handle 81ff to TID 4. Check that association per run. `[GAME-PC]` retains up to eight observations from the last 64 heartbeat samples (~20 ms apart, variable during log flushes). guest_rip is the last guest entry or dispatch boundary. It can lag a linked chain. Detail is entry RIP during guest execution, host exit target in host state, handle for single waits, count for multi, or key for keyed events. Low-level futex and pipe observations overlap the outer states. The CPU delta excludes unsampled edges. CPU −1 indicates unavailable. Main-thread samples do not cover other workers. Wait 15 seconds after scoring before quitting to allow reporting.

Compare active gameplay against `$D/fastplay` on `6b3a42f7dc88`. Four nonoverlapping PERF-FPS windows ending at seconds 140, 150, 160 and 170 had 1,072 frames (26.8 FPS), 177 gaps of at least 50 ms, 27 of at least 100 ms and one 813 ms stall. Older `$D/baseplay` measured 26.9 FPS, 161/27 and 830 ms. Match scenes before comparing. Both used full recycling bypass.

At relative second 153 in fastplay, WiFi ms 178018–178523 showed zero presents, 1,019 new blocks and 93 maps before score counting according to the player's recollection. Check `[FRAME-STALL]` records by frame and second against GPU and stack logs. The flusher retains up to 16 longest gaps ≥150 ms per interval. Counter deltas include overlapping completed calls on all threads. Publication is inside translation time. Last timeout RIP may be stale. No causal attribution yet.

The legacy shared reader counter, global invalidation and 96 MiB threshold are available via `/switch/wine/legacy-box64-recycle.txt`. Remove the marker for per-thread slots and selective invalidation. The smooth bypass uses `BOX64_DYNAREC_PURGE=0`. Keep direct links enabled.

Workspace `/Volumes/Data/Dev/CorkDeck`, branch `main`, source base `62cccd6c` plus the local decoder, heap, JIT recycling and branch changes. The main app at `/switch/wine/wine-nx-runtime.nro` was verified by FTP readback. Its SHA-256 matches the local build.

```text
9df1a9d5d54f0c3328de5281c16d035c6601c36fb22b8efa4d7d25e579b794e7
```

## Next console run

1. Check the WiFi listener below before launch. If a game is already running, preserve the session. The latest SD logs are in `$D/threadplay` from build `0e390325957f`.
2. Launch Goddess Reflux through CorkDeck. Stay on the first screen for 10–15 seconds. Count visible repeats of the squishy Famm animation and watch for a black rectangle, frozen pose or disappearing layers. Check the intro for stale text. Capture a Switch video if symptoms recur.
3. Play through two drinking rounds and both score counts. Check audio, flicker and pacing. Keep the game running long enough for worker turnover. Hold **+ and −** to exit to HOME, then verify HBMenu reopens and start FTP. Record the exact HOS message if it fails. An app error alone does not establish a kaiHEN failure.
4. Save the three SD logs before another launch. Match the session by time, reset of heartbeat `ms`, and the new log markers below. Verify animation visually even when all counters balance.
5. If the run passes, repeat the same scene for timing, check memory headroom through longer play and smoke-test Animal Well. Then resume [Wreckfest startup and Steamworks investigation](../2026-12-16/CorkDeck-Switch2.md) with fresh logs and matching symbols. Its startup crash remains unresolved.

## Build history and evidence

Prefixes identify NRO SHA-256 values. Directory names are local under `$D` below.

| Build | Evidence | What changed or happened |
| --- | --- | --- |
| `9df1a9d5d54f` | `objcache/build2.log` | Wait signaling and persistent cache. Awaiting console runs. |
| `0e390325957f` | `threadplay/` | Previous reference. Main thread state and address sampling. |
| `0335237a6c12` | `slotsplay/` | Per-thread readers and stall diagnostics. No sweep needed. |
| `6b3a42f7dc88` | `fastplay/` | Smooth with full recycling bypass and fast branches. |
| `f333e48e8598` | `baseplay/` | Smooth reference with original branches and full recycling bypass. |
| `aa0a6469b1f2` | `branch1/` and `off1/` | Fast direct and native returns active. Disabling sweeps alone left stutter and reader synchronization in place. |
| `a3505995af05` | `reuse1/` SD logs | Recycling confirmed, 23,661 allocations reused space. Peak observed active maps 3,295. Manual quit balanced all 9,529 maps. |
| `9c3dcbc15434` | `roundfreeze/build.log` | Superseded before testing. Groups eligible 64 KiB commitments below 4 GiB. |
| `fb6e6b400b80` | `roundfreeze/` SD logs | Intro and gameplay flicker fixed per user. End-of-round freeze after 8,682 presents. Manual exit clean, all 18,455 mappings released. |
| `faf9b85b175e` | `loop3/` SD logs and `intro.mp4` | Intro froze and Skip worked. The strict timestamp filter rejected the second frame on all three hardware sessions. |
| `53825de14711` | `loop2/` SD logs and `intro.mp4` | Animation repeated but jumped and flashed. Link tables reached 22 reuses with zero fallback attempts in the final sample. |
| `8de54adf7cde` | `loop1/restart.log`, `repro.log`, `retest.log` | Intermediate loop fix. Host reproducer failed before the change and passed four 24-frame passes afterwards. Superseded before console testing. |
| `497d4412010d` | `loop1/` SD logs | Gameplay looked fine and flicker appeared resolved. Opening animation seemed to stop after one pass. 7,324 presents over 284.183 s including startup and exit. Clean quit, 11,351 maps balanced by 11,351 unmaps. |
| `3566e13c1865` | `sync1/` | RHI thread on. Wine recorded 422,735 direct waits and zero pipe waits. About 26.45 FPS over the last 30 s before quit, peak observed active mappings 3,398. |
| `42a92c40829f` | `rhion/` | RHI thread restored, about 10.6 FPS over the last 30 s. |
| `8839cf92efea` | `smooth/` | Unreal `-norhithread` experiment, about 18.8 FPS over the last 30 s. |

These runs covered different scenes. Calculate presentation rate from two WiFi samples in one active session using `1000 * Δpresents / Δms` before `quit=1`. Avoid averaging overlapping `[PERF-FPS]` windows. Keep Unreal's RHI thread enabled by default. The results do not isolate the effect of any single optimization.

## How to triage the next logs

### Direct branches and native returns

On the earlier fast build, verify `[CPU] Box64 fast_direct=1 fast_ret=1` and guarded CALL/RET. Compare the same sequence and duration with the previous build. The new direct stub receives a constant precomputed table row for nonzero immediate destinations. Indirect branches keep the existing lookup. Native returns load both saved pairs relative to one stack base and pair the budget and return counter loads. Both retain target validation. All four combinations passed host ARM64 tests. For an isolated A/B test use `/switch/wine/disable-box64-fast-direct.txt` or `/switch/wine/disable-box64-fast-ret.txt` and restart the game. Remove the test flags afterwards.

### Persistent translations — first implementation

At 55 seconds fastplay and slotsplay each held 108 MiB, with 122,289 and 122,288 translator lock acquisitions respectively. All 72 DLL names matched on guest base and size. Both EXEs loaded at 0x140000000. None of these measurements identifies individual blocks. The 20.36 s startup gap in slotsplay recorded 50,227 publications and 6.85 s translator time including 2.07 s publication across threads. Reusing compiled code still incurs validation, SD reads, pointer reconstruction and kaiHEN publication.

- `source/wow64_box64_dynarec.c` disables dynacache and stubs SizeFileMapped and IsAddrNeedReloc. `vendor/box64/src/dynarec/dynarec_native.c` uses that last predicate to emit relocation metadata. `cmake/Box64Core.cmake` builds dynacache_reloc.c but the upstream tools/dynacache.c and custommem.c mmap loader do not implement CorkDeck's split code arenas.
- `source/box64_disk_cache.h` persists a bounded 32 MiB per code-section fingerprint in `/switch/wine/box64-*.bin`. The loader checks a local HMAC using `.box64-cache-key` in the same trusted installation directory. The SD card and runtime installation must be trusted. Never import cache/key pairs. A marker at `/switch/wine/disable-box64-cache.txt` skips the cache.
- Fixed guest code base and length, SHA-256 fingerprints of the main executable code section, runtime text and Box64 options, then per-block guest bytes. Lookup is under Box64's existing translator lock. Only single-page clean blocks with recognized literals are eligible. Skip SEP, native call metadata, jump cell dependencies, lock tracking and unsupported literals. Reconstruct the DB, literal bindings and jump stub in a fresh arena allocation. Run the normal kaiHEN publication path before installing any jump cell. Ordinary misses compile as usual. Publication failure still invokes the existing backend failover.
- Run `python3 horizon-wine/tests/check_box64_disk_cache.py` for the host cold/warm round trip with distinct mock RW/RX arenas. Verify actual hits, stability and crash recovery on hardware before expanding eligibility. Inspect `$D/threadplay` frame 460 separately for the 16.13 s loading gap. The final samples showed a futex wait near guest 0x1412d3544, separate from the score wait.

### Staged code recycling

On `a3505995af05`, 73 sweeps reclaimed 36,599 blocks and 45 MiB in 51 ms cumulative. Three attempts deferred. Final progress showed 95 MiB held of 112 MiB and 141 MiB translated cumulatively. There were no VAFAILs, publication faults or slot exhaustion in 162 s. No low heap grouping marker appeared, so do not attribute the lower peak to grouping or assume the earlier 397 s freeze is resolved. Sixteen pre-existing fixed replacement warnings remain.

- Check `[DYNAREC] per-thread recycling at 192 MiB`, `[PROGRESS] code_mb`, `code_all_mb`, `purged=` (passes, blocks, MiB, ms) and `[DYNAREC] code reuse allocations=… deferred=…`. Link table reuse is a separate counter. Check for fresh translations after 192 MiB of held code. The previous run reached 124 MiB.
- The Switch 2 path excludes active native chains, invalidation and gate creation before sweeping one arena, up to 512 blocks. Busy readers can defer the sweep. Cold age is estimated from dispatcher visits, so direct-link-only targets can be evicted and translated again. Time alone never authorizes reuse. Keep an eye on frame pacing, repeated deferrals, instruction cache synchronization, publication failures and worker exit.
- See `source/box64_recycle.h`, `source/box64_staged_sweep.h` and both `wow64_box64_*.c` engine and dynarec files under `horizon-wine`. Host tests exercise a held reader, nested worker exit, jump cell ownership, secondary entry points and 5,000 reuse cycles. No hardware speedup measured. Set the game's advanced Box64 option `BOX64_DYNAREC_PURGE=0` to isolate recycling if necessary. Keep direct linking on.

### End-of-round freeze

At 3,575 active mappings, kaiHEN refused a 64 KiB image with `0x416`. Thread `0084` failed a 4 KiB commit at `0x9cf40000` and held critical section `0x81196A68` while the main thread and others timed out waiting. The run still had 4,507 MiB free in the heap.

The new profile-specific path in `dlls/ntdll/unix/horizon.c` backs four adjacent allocation units at once when a small RW commit has at least 256 KiB available in the same anonymous reservation in the 2–4 GiB window. The tail stays inaccessible. Host checks passed for commit chunks, backings, guest reservations and reservation transitions. The failed reservation's actual extent is unknown. Check `[HMAP] low heap groups`, peak active mappings, `VAFAIL` and partial unmap errors. If grouping rarely applies or pressure persists, record the remaining reservation sizes and backing size distribution before increasing the span.

### H.264 playback

The earlier `sync1/flicker.mp4` showed the character and backdrop disappearing for one or two frames while UI remained visible around 5.60, 7.60, 11.73 and 23.80 seconds. Keep full resolution. Build `497d4412010d` copied the first decoded NV12 frame for reuse after a flush when the compressed IDR matched, returned hardware surfaces after copying and matched durations to packet timestamps.

The first clip logged two 24-in/24-out hardware passes before close. Hardware receipt did not establish how many frames reached the game. Eleven cached previews across the run had timestamp mismatches. The old path could forward the first hardware frame again after delivering the preview. Build `53825de14711` suppressed the first hardware output and retimed unmatched pictures. In `loop2`, all 23 completed replays had 24 retimed frames each. The first timestamp drifted from 958 ms to 667 ms against an expected zero. See pose jumps around 17–20 s of the recording. Later gameplay clips reported zero retiming, so their regression needs separate verification.

Build `faf9b85b175e` offsets hardware timestamps after flush, restores the exact input PTS and duration by lookup, and releases unmatched surfaces without consuming current frame counts. The cached preview remains. A synthetic delayed-output test failed before this change and passed afterwards. The console returned 41,666,000 ns at 24 fps and 33,333,000 ns at 30 fps. Both triggered receive timeouts and fallback. Truncating the mock decoder timestamps to microsecond precision reproduced the exact first mismatch. Build `fb6e6b400b80` aligns tags before submit and lookup. Four 24 fps and four 30 fps mock passes succeeded with delayed previous-loop frames injected. Verify the intro plays past the red screen and check for fallback across the full run.

- Check `H264 unmatched` against the logged base and `H264 flush submitted=24 received=24 delivered=24 pending=0 cached=1 stale=…`. Watch for receive timeouts or FFmpeg fallback. If the service changes valid stamps, inspect per-frame timestamps and pixel fingerprints before assuming stale surfaces.
- If the counts balance but motion jumps, check Electra presentation and the order of drain, flush and seek. Compare the same scene with the cached preview disabled in isolation.
- Investigate five later `HW create rc=0x17bc6f` software fallbacks if they recur. Check overlapping decoder lifetimes and release order before attributing slowdowns to them.
- Start in `horizon-wine/source/media_hw.c`, `media_unix.c`, `media_nv12.h` and `dlls/winegstreamer/video_decoder.c`.

### Box64, waits and mappings

- Keep dynarec, direct block linking and native CALL/RET enabled with the dispatcher fallback. kaiHEN publishes staged code. Link targets live in writable guarded two-way tables. The new pool recycles cleared tables on pthread exit, removing the previous lifetime limit of 128 allocations. Capacity is 128 concurrent tables across workers and modes. Exhaustion falls back and periodically retries. Check `[DYNAREC] link tables active=… reused=… fallback_attempts=…`. Reuse should rise with worker replacement. Investigate sustained fallback or growth after workers exit. Entry and instruction counters can lag by up to 255 entries per worker due to batching.
- Inspect `horizon-wine/source/wow64_box64_engine.c`, `wow64_box64_dynarec.c`, `runtime.c`, `horizon-wine/cmake/Box64Core.cmake` and `dlls/ntdll/unix/thread.c`. If new crashes correlate with churn, check table lifetime and mode ownership first.
- Six cores were available with `app_mask=0x3f`. Wine select accepts bounded context snapshots and copies on suspension. Forced request tracing was removed. Check `[SYNC] cumulative waits` in context of Wine select only. See `dlls/ntdll/unix/server.c` and `horizon.c`.
- Track peak simultaneous `maps - unmaps`. An earlier score crash had nine VAFAIL events and `0x416` near 3,575 active Wine mappings plus eight arenas against a 3,584 per-client limit. The Goddess-specific heap grouping in `horizon_kaihen_group_heap` reduces mapping pressure. Check whole-image unmap constraints before generalizing it. Separate fixed replacement warnings from slot exhaustion.

## Collect logs and build

These Mac files are temporary. Keep the matching ELF and run logs together. The receiver expires, so verify incoming timestamps on every run. Confirm addresses if WiFi changes.

```sh
export D=/private/tmp/corkdeck-kaihen-memory/round2/d3d12
mkdir -p "$D"
lsof -nP -iUDP:32145
tail -n 5 "$D/hen-health.log"
# Only if no listener is bound, in a separate terminal with D exported
python3 horizon-wine/tools/crash_receiver.py "$D/hen-health.log" \
  --bind 192.168.1.214 --source 192.168.1.182 --seconds 7200
```

With FTP open, collect the installed build's logs in a fresh directory. Change the prefix and ELF for later builds. Native stacks require the exact matching ELF. Guest addresses require Wine module bases.

```sh
export RUN=$(mktemp -d "$D/6b3a42f7dc88-XXXXXXXX")
echo "$RUN"
python3 - <<'PY'
from ftplib import FTP
from pathlib import Path
import os
with FTP() as ftp:
    ftp.connect("192.168.1.182", 5000, timeout=20)
    ftp.login()
    ftp.cwd("/switch/wine/logs")
    for name in ("autorun_runtime.log", "crash-stacks.log", "PUKEY_GODDESS_SHOT_TRICK-Win64-Shipping.log"):
        with (Path(os.environ["RUN"]) / name).open("xb") as out:
            ftp.retrbinary("RETR " + name, out.write)
PY
rg 'H264 (loop|flush|unmatched)|HW receive|HW create|fast_direct|code reuse|purged=|FRAME-STALL|WAIT-EDGE|BOX64-CACHE|recycling|link tables active|cumulative waits|VAFAIL|low heap groups|0x416|RtlpWaitForCriticalSection' "$RUN"/*.log
python3 horizon-wine/tools/crash_receiver.py "$RUN/crash-stacks.log" --elf "$D/6b3a42f7dc88.elf"
```

When a fix is supported by evidence, run host checks and rebuild. The media test uses simulated hardware. It cannot validate console presentation.

```sh
sh horizon-wine/tests/check_media_transform.sh || exit 1
for t in box64_recycle box64_link_pool kaihen_box64_publish box64_links switch2_worker_exit horizon_fast_sync horizon_wait_context horizon_backings; do
  python3 "horizon-wine/tests/check_$t.py" || exit 1
done
git diff --check || exit 1
env DEVKITPRO=/opt/devkitpro PATH="/opt/devkitpro/tools/bin:$PATH" \
  cmake --build horizon-wine/build-switch2 --target wine-nx-runtime-nro -j 10 || exit 1
B="$PWD/horizon-wine/build-switch2/wine-nx-runtime"
shasum -a 256 "$B.nro"
prefix=$(shasum -a 256 "$B.nro" | cut -c1-12)
cp "$B.elf" "$D/$prefix.elf"
```

Replace only the main NRO when testing is finished and FTP is open. Review the temporary helper and endpoint before running `python3 "$D/../install-main.py" "$B.nro"`. If unavailable, back up the previous NRO locally, stage the replacement, verify it, rename and verify the installed SHA-256 by downloading it. Preserve Steam data, profiles, shader caches and DLL backups. No extra HBMenu entries. Avoid restarting the host title, which launches the Stellar Blade forwarder. The user's kaiHEN checkout is `/Users/xitrix/Documents/Dev/kaihen`. No HEN change is planned for this test.

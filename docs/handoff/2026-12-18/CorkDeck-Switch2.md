# CorkDeck on Switch 2 · 18 December 2026

**Wreckfest startup investigation**. Main NRO `5aa4fd1f5b89` installed and read back. Symbols in `$D/5aa4fd1f5b89.elf` where `D=/private/tmp/corkdeck-kaihen-memory/round2/d3d12`. Keep direct links and native returns enabled. Replace only the main runtime.

Previous run with `83190abcc631` in `$D/wreck18` passed the Steamworks imports that failed on 16 December. No terminal fault in either log. Last loader call returned success for api-ms-win-core-file-l2-1-1. Last progress sample at 3502 ms shows guest entry 0x1402587e4 and native target 0x1800d077c (ntdll RtlEnterCriticalSection). This is a sample, not the fault PC. HEN reported zero presents and faults at 3552 ms.

New build re-arms 96 Wine syscall traces after that loader milestone. Look for [EC-START] in Wreckfest_x64.log and autorun_runtime.log, [LDRCALL] begin/end matches and [STACK] records in crash-stacks.log. Sampling accelerates for 3 s. For the next 4096 ARM64EC transitions on that thread a bad native target (unaligned or non-executable mapping) raises a guest access violation. Look for reject=1 before attributing the failure. Only selected transitions are logged. Host checks in tests/ec_startup_host.c and tests/check_crash_recorder.py. FEX context test requires AArch64 Linux.

**Goddess Reflux**. [17 December notes](../2026-12-17/CorkDeck-Switch2.md). Logs in $D/vkplay. Warm 48,382/132,466 cache hits, 1,240/1,241 loaded DLL records reused, rebased=0. Last 50 s 40.90 FPS. Score frames 2551–2553 combined 957 ms. TID 120 waited for 116. Investigate 116 directly before additional Vulkan tuning.

**Update**. Build `5aa4fd1f5b89` in $D/wreck18b showed zero rejected targets, five NtCreateNamedPipeFile (id 85) failures with c000000d and access c0180000 (duplex). Last progress 4313 ms guest entry 0x14027ea84 target RtlAllocateHeap, no fatal record. Main NRO `3e8832e83109` installed and verified. Added independent channels for synchronous, single-instance duplex byte pipes and fixed double-close on handle allocation failure. Host test tests/check_horizon_duplex.py. Check [PIPE] flags, options, instances and status before assuming the mode is covered. Async, message and multiple-instance modes still unsupported.

**Update**. $D/wreck18c showed five c00000bb results on duplex flags=3 options=20 instances=2 in=512 out=512. Build `0c38dd190591` installed and verified, with synchronous duplex message framing, up to two server instances, and paired tracing after guest 0x1402733de. No overlapped I/O or general named pipe control operations added. Host tests check 20,000 pairs, partial reads and wrapped messages, instance counting and descriptor cleanup. Hardware check required.

**Update**. $D/wreck18d confirmed successful pipe creation (handle 5a4). Steam initialized. The separate stderr.txt file showed SteamNetworkingUtils004 missing immediately before the crash. Always download stderr.txt alongside both runtime logs and crash-stacks.log. Build `3692bd331fcf` installed and verified. Rebuilt embedded AMD64 local Steam API using $D/wf-abi/build.sh. SHA-256 c3d031c2adb5b74fad02b32558a45e7cb9812536a7f4b0028e5bb305e59de301, 602624 bytes. Added exact offline Utils004, Sockets012 and 013 and Messages002 interfaces, unavailable relay and online service responses, and a monotonic timer. Preserved all previous exports. Crashpad no longer replaces the chain target. Check stderr for actual activation and any further missing interfaces. The 32-bit and client DLLs remain unchanged.

**Update**. $D/wreck18e and Error.log. Hardware confirmed SteamNetworkingUtils004 ready twice and Settings displayed. Play ended by NtTerminateProcess(self) with 0xffff7001, no HOS fault. Game Error.log line 513 in hardwareconfigdialog_pc.cpp said ValidateHardwareSettings() failed, no valid adapter found! DXVK created FL11_0 but warned of unassociated monitor and missing EDID. Build `672949c96ecb` enabled core Vulkan GPU discovery for OunceVK, supplied virtual monitor SDR timing EDID, replaced hardcoded Tegra X1 name with enumerated identity, capped reported registry dedicated memory at 2 GiB and requested 2 GiB in Wreckfest DXVK profile. Installed and verified. Host display, pointer and popup tests passed. Check [NXGPU], DXGI messages, first presents, Error.log timestamps and exact user observation.

**Update**. 672949c96ecb in $D/wreck18f removed the monitor warnings. Error.log unchanged, zero presents, guest exit 0xffff7001. Sixteen failed HMAP replacements (errno 134) overlapped larger low heap mappings. Installed and verified e382a17f3488. Wreckfest now splits eligible low private allocations up to 2 MiB at 64 KiB boundaries. Host checks include both affected spans. Look for [WF-OPEN] and [WF-EXIT] on self termination. These report the terminating thread's recent file basenames and native targets, with guest block entries, not exact call sites.

**Update**. $D/wreck18g confirmed zero fixed replacement failures, still 0xffff7001 after 7 s. 23 consecutive STATUS_OBJECT_PATH_NOT_FOUND for loose *.vs_dx11 probes. No such loose files in DataCleanerKeep.txt. Do not assume missing installation. Main runtime 28b3f83f1fea verified on SD. Observe [WF-FILE], [WF-READ], seh warnings and filtered [WF-EXIT]. Run python3 ../wreckops/labels.py from the downloaded log directory for native names.

**Update**. $D/wreck18h logged 16 complete 128 KiB reads from handle 648 (00__wreckfest__) interleaved with loose shader probes. Reflection calls succeeded. The last failing API before the C++ exception was user32+0xc6320 SetWindowsHookExA, id 2 (WH_KEYBOARD), return NULL. Wine Horizon server has no set_hook implementation. Added a current-thread keyboard/mouse hook registry in dlls/win32u/hook.c using Wine call_hook and normal user32 callbacks. No global or cross-thread hooks. tests/check_input_hooks.py covers order, isolation, removal, capacity and re-registration. Look for [NXHOOK] then check exception/presents.

Installed and read back 9ffa782aa3af as the only main runtime. Direct linking unchanged.

**Update**. $D/wreck18i confirmed [NXHOOK] keyboard and mouse registered. No early C++ exit. Three DXVK swapchain attempts failed VK_ERROR_NATIVE_WINDOW_IN_USE_KHR after the Zink compositor detached. The user saw the cursor over black and manually quit after 70 s. All 8,578 maps returned and all 36 kaiHEN requests answered. Installed and SHA-256 verified 07cb8c497e4f with the UE framebuffer handoff also selected by default for Wreckfest_x64.exe under DXVK. Explicit profile and experiment overrides still win.

**Update**. $D/wreck18j confirmed a visible Wreckfest loading screen and three Vulkan presents. Manual exit at 149 s returned all 9,145 mappings. Loading was advancing through vehicle files, with 27,085 SD stats at 115 s, 40,322 at 145 s. Main TID 4 guest 14028a4b4 frequently called kernelbase+0x93760 FindNextFileA. Horizon reopened and replayed the directory per entry. Switch 2 now keeps up to 12 directory streams, closing on error, exhaustion, restart and final object release. tests/check_directory_cursor.py exercises the actual handler with host stubs. Compare time to vehicle scan completion and next presents. Per-file stat metadata still comes from normal SD stat. No measured hardware speedup yet.

Verified fd4fe11183cd as the main NRO over FTP. Next test starts here.

**Wreckfest 9%**. $D/wreck18k, fd4fe11183cd. First progress beyond three presents at ~273 s, then stalled at 26. SD logs and Error.log show a modal OUT OF MEMORY dialog, kaiHEN 0x416 at 3,580 live Wine mappings (32,767 maps minus 29,187 unmaps), 6,131 MiB free heap, no Vulkan submit errors. RO allows 3,584 mappings per client including JIT arenas. Manual quit returned all code mappings. Wreckfest now retains fine splits in the first 128 MiB of the 2–4 GiB heap window to cover observed startup releases and uses existing grouped allocations higher up. This cutoff is empirical. Check peak maps minus unmaps, partial unmaps, 0x416 and progress past 9%. Tests cover 0x85e30000, 0xab230000 and 0xabf00000. Temporary FTP helper is pinned to fd4fe11183cd as the previous build.

**First completed Wreckfest race**. b9ef65f7b026 in $D/wreck18l. 2026-12-18T19 WiFi, 857.8 s. First three frames by 13.05 s, next frame burst at 266.09 s, 12,360 presents. 2,884 peak observed active mappings, zero VAFAIL, 9,930/9,930 returned. SD read time 3.8 s at 265 s, 27.1 s at 486 s. The full time waiting for directory metadata isn't included in these read counters. Main-thread samples repeatedly hit GetLastError, RtlSetLastWin32Error and FlsGetValue in startup. Race proxy 516–757 s, 10.38 FPS (7–13 one-second buckets), TID 4 average 98.15% of a core. Thread 76 often hits GetCurrentThreadId. Zero Vulkan submit errors. First run cache loaded 0, added 24347, saved=1.

**Performance build**. c12c21a90bb3 installed and verified on main NRO. Guarded direct last-error operations, first FLS chunk, kernel32 TID and tick calls, recursive critical section handling. Six new signatures verified against on-device Wine. Unknown versions fall back, including a different kernelbase in build-switch2/offline-dlls. Verbose-only extended EC ring. Wreckfest chain budget 1024 (legacy-box64-budget.txt selects 256) with outer 32768 limit. Next compare [NATIVE-TEB], [BOX64-CACHE], time from 3 to >3 frames and similar race/AI settings. Warm caches may confound gains. Temporary FTP helper is pinned to previous b9ef65f7b026. Do not claim a speedup until hardware measurements.

## General compatibility audit · latest installation

Installed and read back the main runtime at `/switch/wine/wine-nx-runtime.nro`, SHA-256 `26b238a6b50b03d46da47f6deea4a1cc81b929b581acff1947aec9fcf0d10c5e`. Symbols are in `$D/26b238a6b50b.elf`. The intermediate 2695cf9c72fe build was superseded before testing. The pre-audit c12c21a90bb3 backup is on the Mac in `$D/..`. No user profiles or game data were edited over FTP.

Use games as regression cases. Keep automatic choices based on runtime capabilities, resource pressure, backend or package evidence. Avoid executable or Steam ID branches. The following supersedes earlier title-specific tuning.

- Direct linking, native returns and guarded Wine fast paths remain. Restored the shared 256-block budget. Removed named scheduling, priority and tracing exceptions. Use verbose mode for startup traces.
- Eligible heap grouping starts at 1,536 live mappings. Check Wreckfest loading past 9%, early trims and peak mapping usage through a race. Compare frame times and loading against the earlier builds.
- Switch 2 DXVK defaults to 2,048 MiB reported device memory. Vulkan startup windows use framebuffer handoff by default. VKD3D uses its normal cache and extension policy. Retest Animal Well startup and warm launches.
- Hardware H.264 is available for eligible streams. Matching Unreal Win64 shipping packages request 720p system-memory video output. Retest intro, looping animation and scoring in Goddess Reflux. A matched bootstrapper can still require custom arguments.
- Steam library repair checks ownership, installed depot IDs and exact manifest versions before normal license checks. Only known missing paths qualify. Multiple installed Steam SDK versions do not select a DLL directory automatically.
- Host regression checks passed including mapping pressure, linking, sync, codec-adjacent presentation, PE launch, prerequisites and parallel Steam repair with alternate and multiple depots. macOS installer fixtures used a memalign shim and deferred minizip linkage. Archive extraction and on-console gameplay remain untested in this build.

## FEX 2612.1 and ARM64EC DXVK investigation

**Installed and read back** main NRO `e835943e5994`, `drive_c/windows/system32/libarm64ecfex.dll` `725583dadb7b`, and `libwow64fex.dll` `73a31b4db3f7`. All under /switch/wine. Original NRO and both previous DLLs in `$D/fex/original`. Symbols in `$D/e835943e5994.elf`. No kaiHEN changes. Installed DXVK remains AMD64 3.1.1 for the comparison.

- Run `horizon-wine/build-kaihen-fex.sh` with WINE_NX_LLVM_MINGW pointing to LLVM-MinGW. The script checks out FEX 2612.1 at 89de358992ff7d14a789010f320d067866d9697d, applies `fex/kaihen-2612.1.patch`, and builds the two CPU modules in `toolchains/kaihen-fex-2612.1`. Optional final arguments are the installed ntdll.dll and wow64.dll paths. Standard horizon-dlls packaging still targets the OG coherent FEX 2609 ABI. Reinstalling that library package can restore old CPU modules. The new NRO checks for a compatibility tag and negotiates ABI 4. Explicit Box64 choices remain respected.
- Disjoint libounce JIT buffers, range publication, readback, overlap checks, RW link slots, complete header/tail publication and emulated unaligned accesses. No live instruction backpatches or persistent FEX code loads with process-local slots. Preflight executes an ARM64 probe before selecting FEX. Startup failure after entering Wine requires a relaunch with Box64. Choose Box64 in Translation or use /switch/wine/disable-fex.txt. Box64 links and native returns remain intact.
- Receiver at UDP 32145. Look for fex_pub, fex_bytes, fex_error and presents, then check SD logs for [FEX] and [CPU]. Initial hardware validation still pending. Test AMD64 Wreckfest loading and race first, then a 32-bit title. Prior Box64 race was roughly 10–11 FPS and rendering resumed at 182 s.
- ARM64EC DXVK 3.2.1 source 83247ae03db742faee609d31619a86dcdbfe0a3e. Run `build-dxvk-arm64ec.sh` with glslang, ninja, meson and LLVM-MinGW in PATH. Mac glslang wrapper for this session in `$D/fex/glslang/16.7.0/bin`. Five EC-only DLLs in `toolchains/build-dxvk-ec/src`. CHPE and 926 named imports checked assuming CRT API sets map to ucrtbase. Dynamic Vulkan entry points, callbacks, x64 COM transitions and on-device rendering remain untested. Keep the installed AMD64 DXVK available. Test native graphics separately after establishing FEX startup.
- Host checks include `WINE_NX_FEX_DIR=$PWD/toolchains/fex-2612 python3 tests/check_kaihen_fex.py` from horizon-wine, check_fex_contract.py against installed DLLs, check_fex_memory.py, check_fex_heap.py, check_fex_smc.py and app_settings.c. Host code tests simulate the kaiHEN publication API. They do not execute the full Windows CPU DLLs.

### First FEX startup crash and follow-up
Wreckfest on e835943e5994 passed the on-device JIT probe and mapped the EXE and ntdll. The buffered SD log ended mid-line and the last WiFi sample was at 27 ms with no FEX publications. No fault PC. Logs and previous runtime and EC DLL are in `$D/fex/run1`.

Installed and read back NRO `0daf6a1f06c9` and ARM64EC DLL `8fd01541eac5`. Symbols in `$D/0daf6a1f06c9.elf`. WoW64 and DXVK unchanged. Added ARM64EC allocation, protection and redirection checks and forced early loader and FEX-BOOT logs to SD. Host FEX tests and DLL contracts passed. Cause still unconfirmed. Reproduce with FEX, inspect the last PEMAP, LDRCALL and FEX-BOOT records and first publication status. Remove forced startup flushing before timing performance.

### Second FEX launch
Run 2 on 0daf6a1f06c9 ended after entering the ARM64EC loader, before any LDRCALL or FEX ABI query. No fault PC. Logs and previous NRO in `$D/fex/run2`. Installed and verified `fc946f32353c` (symbols `$D/fc946f32353c.elf`). Switch 2 uses the direct native restore at LdrInitializeThunk and RtlUserThreadStart to avoid BRK on startup, preserving FEX's full restore elsewhere. Check for the first LDRCALL next. No hardware result yet.

### Third FEX launch
On fc946f32353c the direct startup restore got through 54 loader calls, mapped libarm64ecfex.dll and reached the ABI query at CRT startup. No first heap request, fault PC or JIT publication recorded. Logs and previous binaries in `$D/fex/run3`. Installed and read back NRO `8c6e495e93a8`, EC `74c76b055a3f`, WoW64 `4ffcb2af2d7f`. Environment is now bounded by EnvironmentSize, allocated via HorizonHeap and initialized directly before the constructor arrays. Path conversions checked. Query trace now logs after exception attachment. Check first heap, environment ready, constructor indices (descending), CRT ready and next ABI query. New tests/check_fex_environment.py and heap, memory, SMC, JIT, DLL contract checks passed. Hardware confirmation pending.

### Fourth FEX launch
Run 4 completed environment setup, stopped at GNU constructor 0. First instruction in JIT.cpp RNG seed at EC RVA 0xd1cd8 read CNTVCT_EL0 (WoW64 RVA 0xcb638). Replaced builtin with physical counter and prevented virtual counter emission in the ECV path. New contract test rejects both old payloads and passes both replacements. FTP readback verified EC 2aeb2bacd683 and WoW64 e022e798dac8, same NRO 8c6e495e93a8. Old DLLs and logs in `$D/fex/run4`. Look for constructors ready, CRT ready and first publication. No hardware run on new modules yet.

### Fifth FEX launch
Run 5 reached CRT ready and published the 8624-byte dispatcher. The 96 syscall trace ended in VirtualQuery, with no fault PC. Logs and previous binaries in `$D/fex/run5`. Installed and verified runtime 2829cbdb20a7, EC a900a5a0e3c4 and WoW64 a7d07f1fe497. Reuse Wine-owned EC stacks, prepare guest RET as RW then RX, commit L1 directly when L2 disabled and clear without decommitting, guard scan progression. Added FEX-BOOT milestones 4–16 through main thread initialization. Host tests passed including extracted cache branches in `$D/fex/test5.cpp`. Hardware confirmation pending. Check last milestone and whether first guest block publishes.

### Sixth FEX launch
Run 6 passed all 16 checkpoints. WiFi at 3564 ms showed 23,175 publications, 11,519,776 bytes, zero reported faults or publication errors, zero presents. DXVK 3.1.1 enumerated the Vulkan physical device while a worker loaded crypt32 and dependencies. Error.log stale. No fault PC. Logs and previous files in `$D/fex/run6`. Installed and verified runtime 490758e9c04a, EC 2281c6146f88, WoW64 e6bd88d225c9. Replaced debug BRKs in FEX continuation and suspension paths with UDF traps. Host exception fixture with simulated SVC passed on Apple Silicon using Darwin's reserved x18 value. Hardware trap delivery and crash cause unverified. Look for fex_compile records (last compiled RIP and block header address, not actual executing PC), fault and HEN counters.

### Seventh FEX launch
Run 7 on 490758e9c04a stopped around 3509 ms with 23,150 publications, 0 publication errors and 0 presents. The final compilation samples were DXGI+0x5cf60 and WINHTTP+0x53acd. No fault PC was recorded. WineVulkan was mapped at 3451 ms. The concurrent RPC activity makes attribution uncertain.

Installed and read back NRO 290952a44759, EC c52f69326e26 and WoW64 e4b106490bc5. FEX now implements SwitchToThread, GetThreadId and WaitForSingleObjectEx and fixes condition variable and address wait return values. Host sync fixture, FEX tests and import checks passed. Hardware validation pending. On run 8 check crash-stacks.log for vk_enter and vk_leave pairs matched by far (serial). Code is the Unix table index on entry and NTSTATUS on return. Only the first invocation per index is sampled, excluding probes. Abrupt termination may lose buffered events. Run 7 backups are in /private/tmp/corkdeck-kaihen-memory/round2/d3d12/fex/run7.

### Eighth FEX launch
Run 8 ended at 3556 ms, 23233 publications, zero publication errors, zero presents. All ten recorded Vulkan entries returned NTSTATUS zero. DXVK found the GPU. Worker b101bc sampled secur32+359cc and the log cut off while resolving rpcrt4 import 0 (I_RpcExceptionFilter) after NdrClientCall2. Prior Box64 run wreck18m caught the unavailable LSASS RPC, failed to start SamSs and proceeded without those packages. No confirmed fault PC.

Installed and read back NRO 9c9ab0c07de4 and ARM64X secur32.dll 94a1e889f3dc. Build via horizon-wine/build-secur32-pe.sh with WINE_NX_LLVM_MINGW set. Switch packaging must preserve this system32 override if the DLL pack is refreshed. Only LSASS provider discovery is omitted, with registry and Schannel initialization unchanged. Both export tables matched, new handler import verified. Backups and logs in $D/fex/run8. Check next run for secur32 attach completion, wine_raise and wine_unhandled events in crash-stacks.log. Hardware result pending.

### Ninth FEX launch
Run 9 reached 6160 ms with 25503 publications and no reported publication errors or presents. secur32 attached. The next RPC sequence came from sechost.dll with a worker compiling at +0x2c13e. No wine_raise recorded. ARM64EC RtlRaiseException can handle locally via dispatch_exception and resume through NtContinue without calling NtRaiseException.

Supersedes run 8 override. Restored stock secur32.dll ddd0c2839ee2 and removed the experimental source workaround. Verified main NRO c24ab385a9f0. Switch 2 cooperative ARM64EC restores use the native path instead of a synthetic FEX trap. Hardware fault resumes retain full register restore. Look for wine_continue events and completion of both RPC sequences. Host startup, exception frame, FEX and dual-mode continue tests passed. Hardware confirmation pending. Backups and logs in $D/fex/run9.

### First completed FEX race and performance follow-up
Run 10 c24ab385a9f0 finished a race with stock secur32, clean exit at 524.347 s, 9482 presents, peak sampled 2742 live mappings, 6849/6849 released, 34100 publications and no reported publication errors. See $D/fex/run10/compare.py. First WiFi sample past three presents at 114.006 vs 182.120 seconds in wreck18m. Same DXVK 3.1.1 and 720p FIFO. Compare nine ten-second PERF-FPS records ending at 269–349 against 330–410 (wreck18m). FEX 1305 frames, 22 ge100ms, 14.50 FPS vs Box64 960 frames, 190 ge100ms, 10.67 FPS. All 24 FEX complete racing windows averaged 15.60 FPS. Separate plays, race boundary inferred from sustained FPS transitions.

Main Wine thread averaged 967 permille during racing. Only nine more FEX publications from 350–500 s. Standard sync used 1692115 pipe waits overall. Main NRO e062f2b07eb2 installed and verified on Switch 2. New defaults are Horizon direct waits and fixed L1 using already committed table. Standard and dynamic modes remain available in UI. Next run verify direct vs pipe counts and L1 setting, check race and startup against run 10. Isolate settings individually before attributing gains. Settings, direct synchronization and wait context tests passed.

### Second completed FEX race
Run 11 e062f2b07eb2 showed fixed L1, 4,273,999 direct waits and zero pipe waits. See $D/fex/run11/compare.py. First WiFi sample past three presents at 112.486 vs 114.006 s, then WiFi stopped during a long menu gap. SD logs covered the race. Approximate loading-screen cadence of 32 FPS lasted 79 vs 85 seconds. PERF-FPS windows 2891–3101 vs 259–469 yielded 3552 vs 3258 presents, 16.91 vs 15.51 FPS, 8 vs 23 frames >=100 ms. Main thread about 98% of one core. Cannot isolate fixed L1 from direct waits. No new per-game settings.

Uploaded and read back b1a8d873e4c8 NRO, b1784580ec7c EC and ba591bc6530e WoW64. Link cells now target the RX slow entry on misses and invalidation. The hot path uses ldr, ldar, br. Wait replies skip reverse register conversion when no context was returned, keeping updates across APC retries. FEX ARM64 execution fixture, DLL contract, SMC, context and fast wait tests passed. Hardware retest pending. Backups and previous patch in $D/fex/run11.

### Third completed FEX race
Run 12 b1a8d873e4c8. See $D/fex/run12/compare.py. First ten complete racing intervals (FPS clock 267–367 vs 2891–2991) yielded 1742 vs 1663 frames, 17.42 vs 16.63 FPS, worst 98 vs 123 ms. Latest race was shorter. First WiFi sample past three frames at 112.042 vs 112.486 s. Approximate 32 FPS loading cadence 193–262 vs 2805–2884. The estimated 69 vs 79 seconds is not a timed game event. Main thread 98.5%, direct waits 6756322, pipe 0, maps 7042/7042 released, zero FEX publication errors. No isolated measurements of link vs wait changes.

Installed and read back NRO be41a819f8a2, EC 47b3aa454b36 and WoW64 3f6cb68e5ed4. Fixed L1 uses UBFIZ in indirect exits, matching returns fall through to RET, dynamic mask and miss paths remain. Direct Wine waits borrow validated context tails while the caller is blocked and copy on suspension. FEX emitter/contract, fast sync, wait, suspend and continuation tests passed. Hardware check pending. Rollback files in $D/fex/run12.

## 23:42 — Switch 2 HOT50 profiling build 195245754c21

Runtime SHA-256 `195245754c2199874bf651f25807f7ea5570aec79cee11e0cac0ca88a2edfc83`. Matching hot50.bin SHA-256 `bb5c41923f5f1942be3f60fc9aa0f45b37fd33324afc872d153f46d5272418be`. No FEX DLL changes. Previous runtime be41a819f8a2 backed up in /private/tmp/corkdeck-kaihen-memory/round2/d3d12/fex/hotprev.

* From horizon-wine, after each runtime rebuild regenerate with `python3 tools/hot50_symbols.py build-switch2/wine-nx-runtime.elf hot50.bin`. Install beside wine-nx-runtime.nro in /switch/wine/. Remove hot50.bin to opt out. Two text offsets guard against a stale index.
* Hold L3 + R3 for one second at the race countdown. It switches once from loading (including menus) to gameplay. Exit with + and −. Fetch /switch/wine/logs/hot50.tsv before another launch. Look for [PROF] and [HOT50] in the runtime log if missing. Check final=1, nonempty gameplay, jit_samples, block_only, unmapped, missed, resume_errors and dropped. gameplay_ms is the transition time relative to startup. Reports refresh at the phase change, every 30 s and on sampler exit.
* Four busy registered threads sampled at roughly 5 ms intervals with jitter. CPU percentages use sampled thread tick deltas. Wait rows count observations of selected native wait syscalls. Interpret as estimates. Treat region64 as unresolved. Guest rows use PE unwind ranges, native rows use ELF names. The example LR is a raw host register. FEX mapping depends on the pinned 2612.1 tail and vl64pair encoding. Recheck on upgrades.
* Host checks passed for tests/hot50.c under ASan/UBSan, check_fex_context.py, check_kaihen_fex.py and a simulated PE/FEX phase change. Actual device sampling, overhead and coverage await a race.

## 2026-12-19 — Race-start descriptor and lock work

* Profile of 4075c323df9b in /private/tmp/corkdeck-kaihen-memory/round2/d3d12/fex/race4075. Last ten complete ten-second FPS windows averaged 16.17 vs 16.89 for 195245754c21. First two of these windows averaged 14.20 vs 18.05. Last eight were 16.66 vs 16.60. The logged windows have different offsets from the manual marker. The second post-marker PERF-FPS report had 241 submits over 1 ms in that PERF generation vs 13 previously. Native memory sync was 6.632% and mutexUnlock 1.244% during gameplay. An example LR reached nvk_UpdateDescriptorSets for the former and pthread_mutex_unlock for the latter. The lock identity was unknown.
* Build 813e2a82ff00 uses dxvk.enableDescriptorUpdateTemplates = True by default on Switch 2. The selected drive_c/dxvk64/d3d11.dll (DXVK 3.1.1) contains the option. The Wine converter is excluded by default. To reproduce the old converter path set WINE_NX_DESCRIPTOR_CONVERTER=ON at CMake configure and override dxvk.enableDescriptorUpdateTemplates to False in dxvk-experiment.conf. Leave GPU memory visibility barriers intact.
* Next race check DXVK effective options, [VK-DESC] direct_templates and ordinary_calls (per-thread batches of 256), cumulative submit_ge1ms and submit_ge5ms deltas and interval_max_us. HOT50 appends # sync lines for loading, first20 after marker and later. Resolve native_mem_sync_caller_rva against 813e2a82ff00.elf. mutexUnlock_x0 is a sampled register, a likely lock address on the fast path only. No race on this build measured yet.

## 2026-12-19 — Native ARM64EC DXVK and submission pacing

Baseline 813e2a82ff00 with x64 DXVK 3.1.1 and direct templates completed the race. See $D/fex/race813e. Aligned after the last race-loading stall at FPS second 238, the first 20 s averaged 16.05 FPS and the first 100 s averaged 16.86 FPS. 15,467,264 direct updates vs 587,520 ordinary, native_mem_sync 1.12%, estimated mutexUnlock 0.09%. Queue submissions consumed 10.19 seconds cumulatively, including 513 over 5 ms. This measures wall time inside the driver and cannot establish GPU saturation.

Build e9b5d1f6bfba. Symbols $D/e9b5d1f6bfba.elf, installer and previous runtime $D/fex/ec1. Rebuild EC DLLs with horizon-wine/build-dxvk-arm64ec.sh (dependencies above), including dxvk-arm64ec-queue.patch. Upload the five DLLs to /switch/wine/drive_c/dxvk-ec-321 and the generated enabled manifest last. Keep dxvk64 intact. For bundled official AMD64 DXVK under FEX, unconfirmed startup leaves pending in place of enabled and falls back on next launch. Rename pending to enabled for a retry after diagnosing a failure. To opt out, move enabled aside. Local graphics DLLs, alternate releases, VKD3D and 32-bit games retain existing selection.

Check [DXVK-EC], DXVK version 3.2.1, [EC-QUEUE], [VK-QUERY], [VK-DESC] and HOT50 for the first hardware test. Each EC-QUEUE report covers 512 command lists. Finishing counts lists in the completion queue, not physical GPU occupancy. The runtime keeps the WSI timeline signal in a separate ordered batch inside one Vulkan submit. When slow command lists recur with outstanding depth at least 12, the producer may wait for a completion with a one-millisecond timeout. Static CHPE and named import checks, feature comparison against previous logs, and host package fallback tests passed. No on-device execution result yet.

## 2026-12-19 — kaiHEN CPU clock request

Build 24f9f1d04e53 requests 1700000000 Hz from the CPU bus on kaiHEN game startup, following GamePorting/Pukey/switch2/main.c. The global settings.json boolean `switch2-cpu-boost` defaults to true. A higher initial CPU clock is preserved. No GPU or memory clock writes. Check [CPU-CLOCK] original_hz, requested, actual_hz and read_rc, the ten-second readbacks and the exit restore result. A clock service readback is a configured rate. No reassertion after clock changes. The normal shutdown path and manual quit restore the initial rate if the runtime changed it. Abnormal process death can bypass restoration. tests/switch2_cpu_clock.c exercises the lifecycle with a mocked service.

The EC baseline e9b5d1f6bfba passed a complete race with DXVK v3.2.1+ and PE D3D11 samples. $D/fex/racee9b5/compare.py compares the aligned 100-second windows when run in $D/fex. Baseline 16.68 FPS, 15.85 first 20 s, 98.00 s initial loading stall, 235.95 s to marker. Queue pacing did not trigger. Hardware CPU rate before this build was unmeasured.

## 2026-12-19 — Native queue batching and GPU timestamps

Build acf768d45e8f. Symbols at $D/acf768d45e8f.elf, installer, symbol map, previous payload and isolated host checks under $D/fex/gpu1. Keep the NRO, hot50.bin and the five EC DLLs with their size manifest together. Unmodified x64 fallback remains in dxvk64. Rebuild EC from the pinned clean checkout using build-dxvk-arm64ec.sh with the updated dxvk-arm64ec-queue.patch.

The prior 24f9f1d04e53 race in $D/fex/race24f9 ran at a reported 1689600000 Hz CPU. The first 100 seconds after the final race loading stall averaged 23.57 FPS (14.65 first 20 s, 25.80 next 80 s), initial load stall 63.67 s. The previous custom 1 ms waits all timed out during gameplay. Native D3D11 now extends a small submission by up to one weak hint when three or more submissions remain outstanding and repeated CPU submission delays raise queue pressure. Retain the DXVK hard queue bound and all stronger flushes. Check [EC-QUEUE] deferred and slow counts per 512 lists. A zero deferred count means no batching benefit.

[GPU-CLOCK] reports GPU and EMC configured Hz at startup and periodically, using the Moonlight module IDs. Both are read-only. Check read_rc before using values. Supported discrete extrema are separate from current rates. The older check_no_clock_control.py still flags the existing CPU request and restore. The updated switch2_cpu_clock.c mock verifies writes only target the CPU.

[EC-GPU] samples the first graphics execution segment of every seventh initialized list if used. Readbacks follow the timeline wait without WAIT_BIT. Per 512 completed lists divide gpu_us by samples for mean sampled interval. wait_us covers the CPU completion thread across the whole window. Intervals may overlap and exclude transfer work. Do not treat sums as GPU utilization. Verify nonzero samples, errors, not_ready, ge5ms and max_us. Mark the next comparable race with L3+R3 at countdown, close with + and − and retrieve the game log from SD. Actual GPU/EMC clocks and performance are pending hardware validation.

## 2026-12-19 — CPU-guarded game GPU boost

Build 083cc6d0cc84. Matching ELF at $D/083cc6d0cc84.elf and installer, symbol map, previous runtime and host tests under $D/fex/maxgpu. The launcher sweeps in $D/fex/probe2/wifi.log and $D/fex/probe3/wifi.log measured a GPU range of 306 to 1389.75 MHz. CPU held 1689.6 MHz and EMC held 2133 MHz through 402 samples. Both runs restored 1100.8 MHz CPU and 561 MHz GPU. These were launcher checks only.

In kaiHEN game sessions, switch2-gpu-boost defaults to true. Requires active CPU boost and the monitoring thread. The requested GPU rate is bounded by the reported maximum and 1389750000 Hz. Check [GPU-BOOST] stage=active, fallback and restore lines plus periodic [CPU-CLOCK] and [GPU-CLOCK]. Sampled approximately every 200 ms. A CPU drop or read failure triggers rollback without another boost attempt that session. Normal exit restores GPU before CPU. Abrupt process termination can bypass cleanup. Memory clocks remain read-only. The original check_no_clock_control.py rejects the intentional clock writes. Host fixture tests/switch2_cpu_clock.c covers requests, drops, failures and cleanup.

For comparison use $D/fex/raceacf7/transition.py. The stock GPU race with adaptive batching averaged 26.00 FPS over 100 seconds starting at second 276, with 14.85 FPS first 20 s and 28.79 FPS next 80 s. Initial load stall was 63.70 s. In-game maximum GPU performance and sustained clocks remain unverified.

## 2026-12-19 — Tekken 8 import and Steam missing-file check

The SD retail tree moved from /switch/tekken8/retail to /switch/wine/drive_c/Steam/TEKKEN 8. Verified all 206 original names and sizes. The standalone repro now lacks its original retail path. Steam app 1778820 launches Polaris/Binaries/Win64/Polaris-Win64-Shipping.exe with DXVK + VKD3D. No depot IDs were available. The game's own steam_api64.dll from runtime-inputs was copied alongside its executable. tbb.dll is a normal import, libxess.dll, OpenImageDenoise.dll and XAudio2_9Redist.dll are delay imports. No DLLs from other games were installed.

Build 59675dfa6897 adds Manage > Check for missing files. For an import without depot pins, it checks the selected executable's SHA-1 against the licensed Steam manifests and only offers the depot containing that executable. A version mismatch stops repair. For pinned installs the recorded depots must match. Existing files are left untouched. The file count and installed size are shown for confirmation before file transfer. The host mock passed cancellation, build mismatch, restoration, preservation and rescan. Live Steam download remains to test. Artifacts and backup in $D/fex/tekken. For errors check the [STEAM] Library repair line in autorun_runtime.log.

### 2026-12-19 — Incremental Steam updates

Installed and FTP readback verified 73c24156e41b and matching hot50.bin. Backup of 59675dfa6897 in $D/fex/update1/previous.nro. Tekken repair previously returned 3113. Test TEKKEN 8 > Manage > Check for updates while signed into Steam. The registered import needs an initial scan. Review estimated network and temporary space before accepting. A live Steam update still needs device testing. Look for mask=40000000 in the Steam runtime log.

Changed files are staged in steam/updates/<appid>/new, verified, then published via steam/update.pending with rollback on startup and cleanup via steam/update.committed. Repeat the check to resume. Matching depot pins skip the scan. Use the separate missing-file check for missing files on current builds. Local edits to manifest files may be replaced. Obsolete files are retained. The host installer suite passed with ASan and UBSan, including older imported EXE, older depot pins, reordered chunks, duplicate paths, decline, cancelled download before commit, resume, and interrupted publication rollback.

### 2026-12-19 — Per-file Steam updates and interruption recovery

Build 5fd606869bd6 and hot50.bin installed and read back over FTP. Backup of bd7650bc151c under $D/fex/update3. The previous Tekken scan needed 96.63 GiB with the old all-files staging policy. The new estimate must be measured via Manage > Check for updates. Check [STEAM] Update in autorun_runtime.log. No update was initiated remotely.

Changed data files with safe offsets are patched directly with verified Steam chunks. New files, EXEs, DLLs, SDK mirrors, partial staging and moved source chunks use individual verified replacement with a file1 journal. The marker uses the prior update1 format. The presence of .corkdeck-update-incomplete in the game folder blocks Play and bypasses the depot fast path. Resume via Check for updates. Never remove the sentinel by hand or downgrade while an update is incomplete. Recovery finishes forward, with no global rollback. The ASan/UBSan host suite passed torn chunk recovery, corrupt CDN, same inode and shrink, cancelled marker commit, old and new rename journal replay, moved chunks and prior installer tests. Hardware update and free space estimate pending.

### 2026-12-19 — Saved update checks

Build 5fd606869bd6 took 505649 ms to check Tekken, with 498 changes, 32 in place, estimated network 49228385840 bytes and disk estimate 59537054805 plus 32 MiB reserve, free 50467962880. Error 3102 occurred before file transfers. No reusable scan was written by that build.

Build 8960a3540917 adds steam/manifests/<appid>/update-scan-v1.bin. The first run requires one fresh scan. Subsequent low-space retries use per-file checked local chunk digests keyed by Steam manifest, game path, expected file hash, chunk layout, local metadata and file samples. A failed disk check or declined prompt retains the report. The live manifest still controls paths and writes. After update start, recovery uses a full verified rescan. Look for [STEAM] Scan and [STEAM] Update in autorun_runtime.log. Peak space now follows actual install order within depots, reclaiming space from shrinking files before net growth. Host tests passed low disk, changed file, corrupt and truncated report, cancellation, out-of-order shrink before growth and prior regression suite. Artifacts under $D/fex/update4.

Installed 8960a3540917 with matching hot50.bin and verified both by FTP readback. Tekken retry and new peak estimate pending.

### Tekken 8 first launch, 2026-12-19

8960a3540917 logged PEMAP end=1 status=c000007b and parked before the WiFi sender started. $D/fex/tek1/header.bin from installed 168634952-byte Polaris executable confirms final raw section ends exactly at EOF, 440 bytes short of the sector-rounded read. The parked loop never serviced the manual quit request. No matching shutdown stack was captured. 12347986a0a1 now limits reads to EOF after validating declared bytes, starts diagnostics before main image loading and runs normal Switch 2 manual cleanup on mapping failure. Host PE, views, recorder, quit guard and manual exit checks passed. Main NRO and hot50.bin FTP verified. Next check PEMAP, first FEX publications and presents. SD destination 192.168.1.214 UDP 32145, log $D/hen-health.log.

### Tekken 8 second launch, 2026-12-19

12347986a0a1 mapped Polaris and 56 DLLs. $D/fex/tek2 and WiFi ended at 4026 ms, fex_pub=928, zero presents, no recorded exception. Last sampled D3D11 compilation does not identify a faulting instruction. Installed and verified 658b3db93e98 and matching symbols. First translated block starts three seconds of 5 ms compilation and Wine syscall sampling. Sort STACK by seq, pair sys_enter/sys_leave by handle and code (syscall ID), far on leave is low 32 bits of result. rip is last compiled guest address on that thread. Check new trace for terminal events and outstanding calls before changing runtime behavior.

### Tekken 8 third launch, 2026-12-19

658b3db93e98 repeated 928 FEX publications / 2745296 bytes, no fault packet or presents. All 84 sampled calls returned, 82 NtQueryPerformanceCounter. Last sampled compilation was in x64 D3D11. No definitive faulting instruction. Installed and verified f60d271019de and matching symbols. Mixed bundled VKD3D + ARM64EC DXVK opt-in verified with $D/fex/tek3/enable.py against gpu1/enabled. Check [DXVK-EC] and actual loaded images next. The mixed mode uses enabled-vkd3d and pending-vkd3d independently of the DXVK-only manifest. Before 30 successful presents an exit leaves pending-vkd3d and the next mixed launch selects AMD64. No game-specific overrides.

### Tekken 8 fourth launch, 2026-12-19

f60d271019de selected EC DXVK with VKD3D. 194 publications, zero presents and faults, last sampled syscall NtAddAtom returned success. No terminal record. Installed 0f762d6a9447, rearmed enabled-vkd3d from pending-vkd3d with the verified gpu1 manifest. Next FEX launch consumes /switch/wine/fex-single-block-once.txt before entering Wine. Check [FEX] multiblock=0 maxinst=250, fex_main (first main image compilation only), sys_terminal (2c termination, d5 raise, d6 hard error). FEX direct links remain enabled. Backups and logs in $D/fex/tek4. Hardware outcome pending.

### Tekken 8 sixth launch, 2026-12-19

67a6ec40a5a7 cleared the observed execute AV and partial unmap failure. Wine now reports NtTerminateProcess(self) 0x35 with zero frames. Last sampled NtQueryFullAttributesFile returned c0000034. Valve engine was skipped due to unavailable automatic sign-in. Neither observation establishes why the program exited. Logs in $D/fex/tek6. Installed and verified d2ae996a5836 with an optional Play prompt using the existing Steam sign-in and save UI. A passphrase session needs user confirmation to replace. Check [STEAM ENGINE], [FILE-PROBE] (last eight unsuccessful program filename probes on frameless exits), and exit status on the next launch. Both EC profiles were pending on the SD card, x64 DXVK used. No change to renderer settings.

### Steam launch unlock, 2026-12-19

d2ae996a5836 asked users who unlocked a passphrase vault to resave it as automatic. Installed and verified f76a65582960. Play offers Unlock for this launch, using the existing local vault without rewriting it. A single launch is bound to the exact selected executable. Existing automatic sign-in and explicit launch without the engine remain available. Synthetic vault and offline launch tests passed. Check for [STEAM ENGINE] vault unlocked for this launch and whether the client starts. No Tekken launch verified yet.

### Tekken 8 eighth capture, 2026-12-19

f76a65582960 one-launch unlock succeeded. Valve signed in after 3965 ms, settled, then kaiHEN refused maps at 3582 tracked active with rc 0x416. Steam reported OOM for 1842 bytes and exited 1. SDL3.dll and video64.dll also reported missing before OOM. See $D/fex/tek8. Verified 99c5a2c1c0d4 installed. At 1536 active mappings, pool unrestricted null-base private committed 4 KiB RW VirtualAlloc calls, 16 aligned slots per 1 MiB image. Check [HMAP] pooled pages and [VA] private views by size if OOM recurs. Pressure fallback remains. Host allocator tests passed, device outcome pending.

### Tekken 8 ninth capture, 2026-12-19

99c5a2c1c0d4 stopped during sign-in at 2033 active mappings without a terminal fault record. Repeated fixed replacement errors at 0x81240000 (64 KiB) and 0x81220000 (192 KiB) also occurred on the preceding run. Installed and verified 01d3790dcbc6 with private RW partial decommit up to 256 KiB, idle pool slots using local page state for VirtualQuery, and deferred pooling at 2304 active mappings. Five host checks passed. Next check sign-in completion, HMAP failures, pooled pages and peak active mappings. Hardware result pending. Logs and prior NRO in round2/d3d12/fex/tek9.

### Tekken 8 tenth capture, 2026-12-20

01d3790dcbc6 stopped at 5732 ms with Steam logon pending, 2186 tracked mappings, 11876 FEX publications, no faults or frames and 43 dropped records. The two smaller replacement failures disappeared. The 4 MiB replacement at 0xfe7d1000 also occurred in the prior successful sign-in, so causality is unknown. Captures under $D/fex/tek10. Verified cd3508c2657a with private decommit support up to 4 MiB, lower routine trace rate and first terminal syscall tracing beyond the initial three seconds of FEX. Six host checks passed. Next look for sys_terminal, HMAP, lost count and Steam engine progress. Hardware result pending.

### Tekken 8 eleventh capture, 2026-12-20

cd3508c2657a signed in after 2116 ms, settled and reported engine ready. No fixed replacement errors. Pool reached 2880 pages in 180 images. At 13362 ms, 2948 active mappings, no recorded fault, no dropped records. See $D/fex/tek11/autorun_runtime.log lines 1394-1451. CClientGame::Init reported own process ID, followed by Steam application load error 6:0000065432. The current runtime starts the Valve client inside the game and lacks concurrent separate Windows processes. Causality unconfirmed. Six failed framebufferCreate calls with 0x2559 prevented the dialog from appearing. HOS closed software. Installed and verified 1ec54967c5f4. Check [NXFB] launcher VI2 release, framebuffer status and shutdown phase. The exact Steam load dialog, if undrawable before any frames, requests controlled quit and leaves a numeric-error notice for the next launcher visit. Does not resolve Steam launch rejection. Host dialog, window destroy, list, zorder and recorder checks passed.

### Tekken 8 twelfth capture, 2026-12-20

1ec54967c5f4 confirmed controlled HOS exit by user and logs ($D/fex/tek12). Steam ready after 2294 ms sign-in and 3 s settle. CClientGame::Init again reported own procID, followed by application load error 6:0000065432. Launcher VI2 release succeeded but framebufferCreate still returned 0x2559. The failed-dialog guard requested shutdown. 25/25 parked, 27/27 joined, final heartbeat maps=3645 unmaps=3645 faults=0. The report's generic fault label reflects [FAIL] from the guard. No evidence of a host crash. Do not retry the same build to test sign-in. Investigate support for a real separate Steam client process. NtCreateUserProcess in dlls/ntdll/unix/process.c on Switch currently queues a child for a later run instead of hosting two concurrent processes. The PID warning is a lead, not a confirmed explanation for the load error.

### Process query build, 2026-12-20

Verified c69ed89bbe13 installed as the main NRO with matching hot50.bin. Backup of 1ec54967c5f4 in $D/fex/tek13/previous.nro. Switch 2 normal and extended SystemProcessInformation now enumerate the live guest process and non-system threads. ProcessBasicInformation validates non-pseudo handles using existing process query access checks. No additional process is created. Clean exits on an invisible Steam 6:0000065432 dialog are classified as launch errors in the session and report. Six host checks passed. Next check [NXPROC] snapshot and open caller/target/status, steam-engine.log thread census, own procID and exit. The previous launch notice can appear on the next visit to the launcher. Concurrent guests, framebuffer initialization and Steam launch acceptance remain unresolved.

### Windows launch preflight, 2026-12-20

c69ed89bbe13 stopped before Wine initialization. $D/fex/tek14/autorun_runtime.log shows the host heap at 0x15e00000 with a live RW extent spanning 0x7ffe0000, required by virtual_alloc_first_teb. No hardware evidence yet for the process-query changes. Installed and verified 2b6578cb001d with explicit address checks, stage diagnostics, Play retry on recoverable failures and retention of both reservation and backing on failed cleanup. A true layout collision requires a fresh host process via HOME, X, then launch HBMenu again. Four host checks passed.

### Tekken 8 process trace, 2026-12-20

2b6578cb001d passed the memory check. See $D/fex/tek15. Signed in after 2292 ms. Engine census 1 then 21 threads, five successful opens of PID 1, same PID warning then PID 0 open with SYNCHRONIZE rejected c000000b. Steam error 6:0000065432 and framebuffer 0x2559 remain. Controlled exit, 28 joined and 3689 maps released. Installed and verified 21f98ec2fef6 with steam-start-trace-once.flag. Next compare [NXPROC] zero target tid and that thread's basic query and child creation history against [STEAM START TRACE]. These events do not prove where the PID came from. No changes to process identity or Steam behavior.

### Tekken 8 thread 16, 2026-12-20

21f98ec2fef6 trace in $D/fex/tek16 confirms registration, ActiveProcess and PID 1 opens succeeded. Thread 16 requested SYNCHRONIZE on PID 0 after one basic query (PID 1, parent 0), no child creations. This does not establish where PID 0 came from or that the lookup caused the Steam load failure. Do not treat 0 as a live process. 22 threads at engine ready, same PID warning, Steam 6:0000065432, framebuffer 0x2559, clean shutdown 28 joined 3729 maps released. Verified 08b711a13700 on device with a fallback layer for the undrawable launch error only. Check NXCOMP, NXFB and dialog dismissal. Five host suites and 25 Mac compositor checks passed. Steam still shares the guest process and launch acceptance remains unresolved.

### Tekken 8 interrupted sign-in, 2026-12-20

08b711a13700 logs in $D/fex/tek17 stopped before confirmed sign-in or fallback display. Last heartbeat 5655 ms, 11906 FEX publications, no faults or presents. tek16 passed the same publication count and guest PC. No evidence that this PC or the wait timeout caused the failure. Installed and verified 5c58deb6a13e with explicit exception SP alignment, first fault_regs snapshot before TLS and stack inspection, and 12 s syscall sampling after first translation (100 ms per thread after 3 s). Compare next WiFi and SD traces for fault_regs, fault, sys_terminal and Steam logon progress. Neither the intermittent crash nor the later Steam load error is confirmed fixed.

### Tekken 8 visible error, 2026-12-20

5c58deb6a13e in $D/fex/tek18 signed in after 2163 ms. Steam reported own PID and application load error 6:0000065432. Framebuffer 0x2559, EGL displayed the dialog, then abrupt stop without input, dismissal, terminal event or fault. Last heartbeat 13583 ms, 14999 FEX publications and no FEX error. Last DNS success does not establish a cause. Installed and verified 70f7cbca6eb4, using controlled shutdown and a one-shot launcher notice instead of opening EGL for this framebuffer failure. Check shutdown and next launcher notice. Steam process separation remains unresolved.

### Tekken 8 repeat early stop, 2026-12-20

70f7cbca6eb4 in $D/fex/tek19 stopped at 5747 ms with sign-in pending, 11914 publications, no faults, quit or dialog. NtDelayExecution returned success. The first idle server retired before rsaenh loaded, also seen on successful sign-ins. Installed and verified d3d1a43bb0ed to isolate thread churn. FEX delays idle retirement for six seconds from first idle timeout below 24 connections. Compare HEN connections, deferred, parks and resumes against stop time. A stop with zero parks excludes idle parking as necessary for reproduction. Reassess the experiment then. Later Steam 6:0000065432 still unresolved.

### Tekken 8 clean shutdown, 2026-12-20

d3d1a43bb0ed in $D/fex/tek20 signed in after 2290 ms. WiFi shows no parks through 11.035 s, 292 deferrals, then 21 parks and 8 resumes by exit. One success does not prove the intermittent early crash fixed. Same PID warning, thread 16 opened PID 0, Steam 6:0000065432. Controlled exit, 30/30 joined, 3665 maps and unmaps. Installed and verified cc73bf5e0373 with full SD health lines and bounded process-wide NtCreateUserProcess trace. Next check NXPROC create, all_requests and zero_pid_successes. The Switch child scheduling path in dlls/ntdll/unix/process.c can return success with zero PID for queued launches. Do not assume it occurred or caused the error.

### Tekken 8 client library discovery, 2026-12-20

cc73bf5e0373 in $D/fex/tek21 signed in after 2083 ms. Thread 16 PID 0 lookup had all_requests=0 zero_pid_successes=0, ruling out queued child creation. Same Steam error, 32/32 joined, 3769/3769 unmapped. /switch/wine/steamworks-local/valve-client/logs/content_log.txt reported 0 apps loaded. No ACF in steamapps. Install marker has 3 depot manifests, size 141130021014. Verified 3314ab1599da on device with per-launch ACF from completed install metadata and scoped Wine mapping to existing files. Check [STEAM LIBRARY] depots, lookups and latest content_log.txt for app count and errors. ACF is removed at session end if created by CorkDeck and unmodified. Interrupted launches or client edits can leave a manifest behind. Same-process warning remains unresolved. Nine host tests passed.

### Tekken 8 library enumeration, 2026-12-20

3314ab1599da in $D/fex/tek22 signed in after 2298 ms, created the 3-depot entry, 0 game directory lookups. Valve content_log.txt at 01:08:28 loaded 0 apps. Steam 6:0000065432 and controlled exit, 29/29 joined. Installed and verified 8959423f6218 with Universe 1, install language metadata when available, real empty mount directory for enumeration and bounded Wine manifest scan, entry and open tracing. 11 host tests passed. Check [STEAM LIBRARY] events and current content_log.txt before drawing conclusions. Same-process warning unresolved.

### Tekken 8 first confirmed library recognition, 2026-12-20

8959423f6218 in $D/fex/tek23: Steam content_log.txt 10:30:48 app 1778820 Fully Installed, App Running. No load error despite same PID warning and failed PID 0 lookup. Main guest RIP 1407640c0, no presents, last heartbeat 13620 ms without fault, last GAI pki.goog on cryptnet path. Client rewrote ACF. Verified 81bd5801e6ad on Switch with semantic ACF reuse (tested owner-redacted actual file), native DNS input copies and IPv4 result validation. Check whether next run gets past this point. DNS causality unconfirmed.

### Tekken 8 FEX startup buffer experiment, 2026-12-20

81bd5801e6ad in $D/fex/tek24: reused Steam manifest, Fully Installed and App Running. No pki.goog query this time. Last heartbeat 13265 ms, 15686 FEX publications / 16697856 bytes, zero faults or presents. tek23 had passed 16 MiB, so growth is a hypothesis only. Installed and verified NRO 5798d11e3bb2 and ARM64EC FEX 25b99a0bba04 (old DLL in tek24/previous.dll). Check FEX-BOOT size 67108864 or fallback to 32/16 MiB, subsequent allocations and samples after 15 MiB. Direct linking unchanged.

### Tekken 8 host heap collision, 2026-12-20

5798d11e3bb2 in $D/fex/tek25 stopped before FEX initialization. HOS heap 0xeba00000..0x3eba00000. After ARM64EC ntdll mapped, 64 KiB probes from 0x100000000 through at least 0x2ffff0000 rejected rc=0xdc01 with active=45. Installed and verified ecf4cdb49228 with bounded VA search skipping high host exclusions and fixed probe checks. Eight host suites passed including the observed heap layout. FEX DLL unchanged. Check new HMAP and FEX-BOOT lines. The later game startup crash and 64 MiB experiment still need hardware verification.

### Tekken 8 resolver isolation, 2026-12-20

ecf4cdb49228 in $D/fex/tek26 cleared heap initialization, published 19,189,184 bytes through FEX and stopped at 18.8 s without a recorded fault or present. Steam reported Fully Installed, App Running. The pki.goog lookup had no logged completion while the main thread continued translating. Causality unknown. Installed and verified e4c9f3ce4955 with native DNS worker, heap-owned request, inline fallback, WiFi dns_started/dns_finished and a renewed syscall sampling window at 15 MiB. Check the next run for lookup completion and last syscalls before attributing the exit to DNS.

### Tekken 8 profiler target lifetime, 2026-12-20

e4c9f3ce4955 in $D/fex/tek27 reached engine ready. Last WiFi heartbeat 18938 ms, 17/17 DNS completions, 20422 publications, no faults or presents. Last sampled main thread query performance counter returned success. No proof of a DNS or profiler crash. Installed and verified 344eec659b16 with registry revalidation to prevent retired targets returning after CPU snapshot and bounded fex_exec samples from the resumed main thread's captured context. Look for pc, sp, LR in frames and rip (0 when unavailable, code=1 for precise mapping). Compare with fex_compile which only records compilation. Seven host checks passed.

### Tekken 8 WinINet request lifetime, 2026-12-20

344eec659b16 logs in $D/fex/tek28. WiFi ended at 18803 ms with 13/13 DNS, no fault, no frame. Sampled main PC 97421d8 is svcSendSyncRequest during publication and later activity confirms it returned. Both tek27 and tek28 include worker c801a0 compiling 7ffa3ff856 near the end (cryptnet RVA 1f856, delay slot 40228 HttpEndRequestW). No proof this request caused the exit. Rebuilt ARM64X cryptnet.dll with sh horizon-wine/build-switch2-cryptnet.sh for direct imports and synchronous GET/read with timeouts. All 36 exports matched and tests/check_switch2_cryptnet.py passed. Installed and read back system32/cryptnet.dll ab4ab2032d21 only, previous.dll 5553f73c8473 saved in tek28. Main NRO and hot50.bin remain tek27. Confirm DLL remains installed after launcher, check request progress, faults and first frame.

### Tekken 8 early self-termination, 2026-12-20

tek29 verified cryptnet ab4ab2032d21 remained installed, but initialization stopped before loading it. NtTerminateProcess(self) 0x35 at 15.8 s, no frame, all 29 ended threads joined. Steam logged on, loaded one library app but no App Running transition. appcache/appinfo.vdf absent. Steam appinfo_log requested metadata at 11:11:43 and had no subsequent full-data request unlike tek27 and tek28 (roughly five seconds after sign-in). Timing hypothesis only. Installed f65f006e3baf and matching symbols with 9 s settle when no nonempty appinfo cache (3 s otherwise), longer initial trace window and last 16 non-polling syscall result groups for nonzero self-exit. Six host checks passed. Check [EXIT-CALL], metadata timings, App Running and whether cryptnet loads. Last hot50 before this was tek27.

### Tekken 8 first sustained stall, 2026-12-20

$D/fex/tek30 on f65f006e3baf passed cryptnet and reached pakchunk411. autorun_runtime.log:1601 onward shows 14 kaiHEN rc=0x416 refusals at 3582 active mappings, main thread 4 returned STATUS_NO_MEMORY for 104, 116, 236, 64 and 64 KiB. No presents, manual clean quit. hot50.tsv condition-variable waits 67.674% of aggregate loading wait samples, example tid 4, exact object unidentified because wait diagnostics disabled. Installed and verified 52f3da468eee and matching symbols. One-shot wait-trace-once.flag armed. Pooled unrestricted private committed RW 4-64 KiB views at 1536 active maps, independent partial release, 512 slabs and 32768 mapping metadata entries. 11 host suites passed including synthetic 4287-view mix in 268 images. Check active maps minus unmaps, pooled views, VAFAIL, REQUEST-PENDING, WAIT-PENDING and first present.

### Tekken 8 invisible startup popup, 2026-12-20

$D/fex/tek31 on 52f3da468eee packed 4224 views into 264 images without the mapping refusals. TID 4 repeated NtUserGetMessage delays (caller 81857a4). autorun_runtime.log around 1779 shows hwnd 0x10036 "Message | OK" followed by framebufferCreate 0x2559. Zero presents until manual chord exit at 79s. Build 4e22276f9dba adds a Switch 2 startup popup EGL fallback after framebuffer failure, preserving the fatal Steam notice and handing the screen to Vulkan on swapchain creation. Look for [NXWIN] text, [NXFB] startup popup, [NXCOMP], popup VI2 release and first Vulkan presents. Underlying dialog content and console handoff still need hardware verification.

### Tekken 8 DirectX support check, 2026-12-20

$D/fex/tek32 has both 11:36 screenshots and SD logs from 4e22276f9dba. EGL worked, but the selectable edit field appeared blank. autorun_runtime.log:1741 captured "DirectX 12 is not supported on your system. Try running without the -dx12 or -d3d12 command line argument." No args supplied, DXVK + VKD3D selected, no observed D3D12 DLL load. Both DLLs present in C:\vkd3d64 and system32, local D3D12/D3D12Core.dll also present. Windows version registry defaults absent and shared version fields uninitialized. Build 56db0e2b9c22 supplies missing registry defaults, fills shared OS fields, suppresses automatic keyboard on read-only edit focus, traces D3D12 file probes. Check [WINVER], [FS], [NXLDR], [NXWIN] and VKD3D next. DirectX rejection cause unconfirmed. No renderer override.

### Tekken 8 Windows compatibility manifest, 2026-12-20

tek33 on 56db0e2b9c22 logged WINVER defaults added=8 status=0, no new D3D12 file probes after launcher setup, same DX12 box. Earlier local Polaris.exe has a VerifyVersionInfoW >= 10.0.15063 check immediately before DXGI adapter discovery. Local EXE is an older Steam build. FTP read of installed EXE resource confirmed Windows 10 supportedOS and mandatory amd64 Microsoft.Windows.Common-Controls 6.0.0.0. drive_c/windows had no winsxs, but system32/comctl32_v6.dll is ARM64X with Wine 6.0.2600.2982 manifest. A failed dependency can discard the activation context and make GetVersionExW report an older OS. 4abedd409a47 provisions the missing AMD64 assembly on launch using the prefix DLL and Wine XML, with no executable changes. Host test tests/check_switch2_controls.py passed with SD DLL. Check [SXS] ready, [NXWIN] popup process activation context, DXGI and D3D12 probes on next run. Actual guest version and DX12 success unverified.

### Tekken 8 first VKD3D submissions, 2026-12-20

tek34 on 4abedd409a47 confirmed [SXS] ready=1, VKD3D device initialization, 74 Vulkan submits without submission errors, zero presents. At 43s reached active=3582, kaiHEN ro::mapJitImage 0x416 (no free image entry). At active=3581 a 16 MiB request mapped 64 KiB then failed the 0xff0000 tail and retried every 64 KiB. HOT50 memset and cache flush accounted for about 43% combined. On manual quit the retry continued through phase 9, 58/62 parked, unparked 16/120/284/288, no fault in recorder. Build 5a30f730ffe9 starts small-view pooling at 512, heap grouping at 1024, propagates slot exhaustion separately from address collisions and page shortages. Test 16 MiB rollback, one-probe termination, 6080 pooled views and early Wreckfest split boundaries passed. Check active maps, VAFAIL, first frame and parked count. Underlying HOS termination reason unverified.

### Tekken 8 early graphics regression, 2026-12-20

tek35 on 5a30f730ffe9 stopped at 5731 ms with 1062 live images, 0 recorded faults. First 11 Vulkan calls matched tek34 with successful Unix returns. No 0x416 or recorded quit. Grouping threshold 1024 crossed just before termination, exact cause unconfirmed. b0bff705fa5d restores 1536 for larger heap groups and delays small pooling to 1152, keeps ENOSPC scan termination and rollback. WiFi now includes live size buckets and cumulative img_full refusals. Check for progress past DXVK initialization, VKD3D submissions, active images by size and any 0x416. Backup and logs in $D/fex/tek35.

### Tekken 8 delayed pool growth, 2026-12-20

tek36 on b0bff705fa5d ended at ~5747 ms, no recorded fault or mapping refusal. SD at 4932 ms shows 1102 live images (748 exactly 64 KiB), img_full=0. First pooled view during cfgmgr32, before DXGI adapter detection. First 11 Vulkan calls completed. Build d5122d768f69 restores small pooling and heap grouping to tek34's 1536 threshold, retaining ENOSPC scan stop. After 1024 concurrent pooled views new slabs try 64 slots instead of 16 with a 16-slot fallback. Host replay with one injected fallback used 128 images at 5056 live views versus 316 before. Nine checks passed. Console progress past 5.7 s, first frame, and later mapping pressure unverified.

### Tekken 8 medium view pooling, 2026-12-20

tek37 on d5122d768f69 reached VKD3D and graphics pipeline creation. Final WiFi at 49.46 s had 3549 live images and img_full=0, but Polaris-Win64-Shipping.log extended beyond autorun_runtime.log and recorded four rc=0x416 refusals at 3581 live images, failed 8 MiB top-down allocation, and failed commit for TID 007c. No exception PC. 4992 pooled views used 138 images, 620 low private views were 68 KiB to 1 MiB. Build 8b22d8cbe3b1 pools eligible private RW allocations up to 512 KiB by rounded size after 1024 concurrent pooled views. Released fragments remain guarded until final release. Ten host tests passed, including 620 synthetic medium views in 105 images with isolation, partial release and allocation failure checks. Watch [HMAP] medium=, img_full, first frame and BOTH logs. Actual on-device distribution, savings and stability unknown.

### Tekken 8 early worker startup, 2026-12-20

tek38 on 8b22d8cbe3b1 ended at 5729 ms, 1322 live images, no recorded faults, img_full=0, 11 paired Vulkan calls. Main and workers compiling steamclient64 and tier0_s64, very similar to tek35. Missing optional crashhandler64 also seen on tek37, which went further. Stack allocator already rounds emulator stacks to >=1 MiB. Build 74b89ecc5522 installed and FTP readback verified with hot50.bin. Attempts per-worker exception attachment before Wine server initialization, retaining FEX ThreadInit retry. Adds bounded worker fex_exec samples during focus. Ten host checks passed. Cause unconfirmed. Compare worker handle/tid, PC, SP and RIP against fex_compile on retry, and check Polaris log for late 0x416 if past early startup. Medium pooling retained.

### Tekken 8 high address pool fallback, 2026-12-20

tek39 on 74b89ecc5522 passed the early worker startup and reached PSO precompile. Last pool report 5568 views, 192 images, 512 medium. Five rc=0x416 refusals at 3581 active around 51s, tid cc unconstrained RW 0x3000 requests of 0x10000, 0x40000, 0x3c000 twice. Last heartbeat 111.295s, 56/56 replies, no fault, zero presents. Final crash cause unresolved. Earlier partial unmap errno 134 at 0x1d117a0000 is separate. Build 7f017b1cf11a verified and installed with symbols. When low 2-4 GiB slab reservation fails, try Wine map_free_area above 4 GiB within both address limits. Ten checks passed including mock low exhaustion, high failure, rollback, request replay and release. Check for [HMAP] high slabs created, img_full, VAFAIL and first presents next run.

### Tekken 8 first present, 2026-12-20

tek40 on 7f017b1cf11a used at least 48 high slabs and reached 7488 pooled views, one successful present at ~68s and 87 submits with zero submit errors. Last WiFi 94.439s, 3420 active, img_full=0, faults=0. Last interval 185 compute pipelines and five active PSO workers. Late FEX compiles in libxess and d3d12core, no terminal trace. Build ca40117d1d01 installed and verified. Both 64-bit VKD3D pipeline paths now use the 8 MiB native job until second successful present, falling back inline if launch fails. Tracks startup GPU pipeline counters and restarts FEX sampling once at 128 MiB published. Eleven checks passed. Check for additional presents, pipeline return codes and late execution samples. Stack pressure a hypothesis only.

### Tekken 8 high reservation commits, 2026-12-20

tek41 on ca40117d1d01 reached one present. Last heartbeat 73.602s, 3572 active, img_full=0, no faults. SD subsequently logged two rc=0x416 refusals at 3581 active committing 64 KiB at 0x992130000 tid 01d4, status c0000022. Graphics 652/652, compute 495/500 completed, no GPU errors recorded. Build 1057e3cfa3b6 installed and verified. Groups up to eight aligned RW units within high anonymous reservation tails under pressure, with single-unit ENOMEM retry. Pools four fully committed ARM64EC worker emulator stacks per high image. Eleven host checks passed. Check SD for late refusals even if last WiFi img_full=0, high heap groups and second present. Exact terminal fault remains unconfirmed.

### Tekken 8 loader image budget, 2026-12-20

tek42 on 1057e3cfa3b6 reached one present, 87 submits without errors, 7552 pooled views in 245 images. Last heartbeat 63.928s, 3573 active, img_full=0. Polaris log then recorded 0x416 at 3581 active mapping 512 KiB for 64 KiB commit at 0x210a6e0000. At 6s already 1072 exact 64 KiB images. Build fb0364061433 installed and verified. Small view pooling now starts at 768 live images, heap trimming threshold remains 1536. Adjacent PE data sections up to 4 MiB share one backing from the untouched reservation, excluding executable, code, discardable and shared sections. 13 host checks passed. Check for [HMAP] PE data runs, first 6s image counts, module protection errors, 0x416 and further presents. No terminal fault captured.

### Tekken 8 descriptor transfer exit, 2026-12-20

tek43 on fb0364061433 reached 97 PE data runs, 7808 pooled views, one present, 3379 live images, img_full=0. crash-stacks.log seq=10683 ms=68518 event=exit code=1. Symbolized with matching ELF, return 80c9f78 follows the dup failure branch in horizon_server_queue_fd from horizon_server_handle_get_handle_fd. Exact errno unavailable. 110 connections on a 1024-descriptor newlib table. Build 928a07414cf8 FTP readback verified. Switch 2 synchronous select uses the normal reply so omit unused wait pipe and its duplicate (3 descriptors per thread). Return noncacheable NT error on failed get_handle_fd transfers, log [FD] failures. Nine host tests passed including 24 concurrent senders and injected errors. Check for [FD], [THREAD], further exit events and presents. Bootstrap and client-to-server protocol transfers still require successful duplication.

### Tekken 8 intro freeze, 2026-12-20

tek44 on 928a07414cf8 advanced to 1657 presents. RenderThread tid 0108 failed unconstrained RW 0x3000 requests of 0x6c1000 and 0x94c000 twice at ~309s. Physical backing allocation failed first, then smaller chunk retries hit 0x416 at 3581 active. Last pre-stall report 783 MiB heap free. Manual quit clean, 6328 maps and unmaps. Build 7354b9735016 installed with symbols and FTP readback verified. New unrestricted RW fallback in map_view aligns unused native VA before mapping exact host bytes, dropping separate leading image and partial edge trims. Retains physical fragmentation retry and ENOSPC rollback. 13 host checks passed including both request sizes at all 16 offsets. Check img_full, mapping distribution, VAFAIL and progress past intro on device. No confirmation of hardware fix yet.

### Tekken 8 loading stall, 2026-12-20

tek45 on 7354b9735016 stopped presenting at 490 (~198 s) until manual exit at 395 s. All 198 HEN probes answered. Vulkan submissions stopped at 5979 without reported errors. GameThread tid 4 had 7448 completed single waits. The last logged auto-event at frame 490 was signaled by tid 112 and completed successfully. Background workers 120/124/128 continued pipeline compilation. No evidence that this event or a GPU fault caused the freeze. There were 16 earlier partial unmap failures (errno 134) exceeding the previous 4 MiB limit.

f1b436f4f8e4 extends private partial decommit with rollback to 16 MiB. A device-local Vulkan cache handles null cache requests in the native and inline 64-bit compute and graphics paths. Explicit caches take precedence. Check shared pipeline cache result, with_cache, memory headroom, HMAP and frames. During a stall look for WAIT-ACTIVE at 10/15/20 s. A prior setter is only a possible dependency. Absence of queued waits warrants checking non-server waits. Confirm on hardware before treating the freeze as resolved.

### Tekken 8 early startup regression, 2026-12-20

tek46 on f1b436f4f8e4 ended at 5747 ms, 0 presents, 11 Vulkan calls entered and returned. No terminal fault record. The previous cache edit also changed VkPhysicalDevice_T and VkDevice_T (client physical-device stride and queue array offset) relative to the shipped Windows DLL. bbcda33c813a restores client layouts and keeps nx_pipeline_cache only in the Unix vulkan_device before its flexible queue array. check_native_pso.py now compares preprocessed client declarations. Recheck startup and then the separate frame 490 stall on device.

### Tekken 8 initialization timeout, 2026-12-20

tek47 on bbcda33c813a recovered startup. After present 267 the hidden popup in autorun_runtime.log said "Tekken | OK | InitializeSequence TimeoutError 1". Same message on tek45. Native 81869a4 resolves to NtUserGetMessage polling every 10 ms. 3302 submissions, 0 submit errors. Last four long waits on event 401c completed in ~14–16 s each. VK-PIPELINES intervals before the popup sum to 10601 compute and 1968 graphics creations. Shared cache selected, actual cache hits unknown. Workers continued compiling after the popup, then CPU dropped to ~0.03 cores. The game's exact timeout condition remains unknown.

88a26f6811d2 uses a launch-local Engine.ini copy for recognized Unreal VKD3D packages, deferring global and file-cache compute precompilation. No game name check. The original Windows settings file is unchanged by CorkDeck. Global ue-defer-compute=false disables the overlay. WiFi ue_ini bit 0 means overlay armed, bit 1 means opened. Expect 3, or 2 after a write. popup=1 indicates a captioned popup with children. Check SD NXWIN text if it appears. FEX now registers the primary Wine tid for WAIT-ACTIVE during wait queueing. Compare VK-PIPELINES totals before/after, frame gaps and popup timing before drawing conclusions. The overlay selection test passed with tek47/original-Engine.ini.

### Tekken 8 intro playback, 2026-12-20

tek48 on 88a26f6811d2 reached 1953 presents at 82478 ms on WiFi, popup=0 ue_ini=2. Last complete PERF-FPS window 600 frames, worst 29 ms. 2843 compute creations reported over the shorter run, 16938 Vulkan submits without errors. No terminal stack before user-reported HOS error. Unreal wrote the overlay back into its own Engine.ini (exact diff against tek47 original is the two keys and section only). It may do this again. Do not promise nonpersistence or assume disabling the overlay removes saved keys.

91387c6bf3a9 reserves writable section address space before MAP_FIXED to avoid partially unmapping a larger aligned image (tek48 sizes a4000 vs aa000 and 101000 vs 10c000 during controller IPC setup). kaiHEN still uses copied section fallback, so true shared alias semantics remain unavailable. Check for replacement failures and controller mapping assertions. Low-rate main/worker FEX samples after startup and queue submission telemetry use the existing sender. Last samples indicate activity only, not necessarily the faulting instruction.

### Tekken 8 opening cinematic, 2026-12-20

tek49 on 91387c6bf3a9 stopped at 82117 ms / 1955 presents vs 82478 ms / 1953 previously, during the beginning of the long cinematic. WiFi vkQueueSubmit2 entered=returned=23557 failures=0, 42/42 HEN replies, popup=0 ue_ini=2. Two complete 600 frame / 10 s windows. No HMAP replacement failures this run. Steam controller size warnings remain. Main tid 4 last sample 142ee0c07, busy worker tid 324 14671bcaf, neither confirmed faulting. No terminal record. Startup media are USM (35869216 and 1172593568 bytes) in Polaris/Content/Movies/usm/StartUp.

6302ac871c56 keeps the synchronous offset read's cursor update under the positioned IO mutex and uses bounded native buffers for large read-only movie transfers. WiFi movie_reads, movie_bytes, movie_err, movie_busy cover requests >=64 KiB only, aggregated across movie files. Look for last byte count against the repeated ~1955 presents, new progress or a terminal record. Cause not proven. Eight checks including concurrent cursor, short reads and SD cache passed.

### Tekken 8 repeated cinematic termination, 2026-12-20

tek50 on 6302ac871c56 ended at 82384 ms / 1957 presents (prior 1953, 1955). 1931 movie reads, 126505504 bytes, 0 read errors, no active transfer, popup=0, 42/42 HEN replies. Last GPU poll had 23590 vkQueueSubmit2 entered, 23589 returned and zero errors. One in-flight call does not prove a hang. Last two complete windows each 600 frames. No fatal PC. The previous streaming changes did not resolve this. ue_ini=0 is consistent with the previously observed settings saved back by Unreal. User wants full cinematic working and controller skip solely as a diagnostic, no asset changes.

7120e220955c is the initial diagnostic candidate, prior to upload. Shorten heartbeats to ~40 ms during playback and for three seconds after a large movie read. Main/worker sample intervals use existing profiler context. Record vkAcquireNextImage and vkQueuePresent and drain urgent records ahead of GPU output. Seven targeted checks passed. User launched another test on 6302ac871c56 while building, skipped via controller, reached a different popup at frame 1001 after 69009408 bytes. Check tek51, not tek50 for this run.

### Tekken 8 controller skip, 2026-12-20

tek51 still ran 6302ac871c56. Controller skip reached a hidden out-of-video-memory dialog at frame 1001. See autorun_runtime.log lines 3242–3251 and NXWIN hwnd 0x10072. Wine backing failures at 16/8/4 MiB preceded VK_ERROR_OUT_OF_DEVICE_MEMORY on a 64 MiB type 1 allocation. Clean quit, HEN 97/97. This explains the black screen after skipping. The unskipped HOS termination remains unconfirmed.

Installed and readback verified 7a31389bdecf and matching hot50.bin from tek51. Includes playback diagnostics from 7120e220955c plus Switch 2 host import retry on device OOM for eligible host-visible allocations. Eight checks passed including sanitized mapping and movie tests. Run unskipped first. Inspect final WiFi samples, NXVK fragmented retry and NXWIN. If still failing, compare a controller skip on this same build. No movie or game configuration changes.

### Tekken 8 second skip comparison, 2026-12-20

tek52 on 7a31389bdecf. autorun_runtime.1.log unskipped. Final WiFi at 16:04:06.800, ms=89235, 1975 presents and acquires, 23799 submits, all returned successfully. 1931 movie reads / 126505504 bytes exactly like tek50, last increase ms=88728. Last sampled FEX compile RIP 14323a880, no fatal record. No evidence that this termination was an allocation failure.
autorun_runtime.log skipped. Frame 748, vkAllocateMemory 64 MiB type 1 flags 7 failed -2 retry_available=0 without any retry trace, same hidden OOM. Clean manual exit. Installed b6cc248b89bd with matching symbols, both FTP readback verified. Switch 2 retry supports aligned dedicated requests and zero-initialized memory with fresh zeroed committed pages and original memory type. Eight checks passed. Test controller skip first. Check NXVK retry request and fragmented retry results, plus HMAP and NXWIN. No confirmed unskipped fix.

### Tekken 8 skip on b6cc248b89bd, 2026-12-20

tek53 stopped at frame 872. autorun_runtime.log:3161 shows rc=0x416 at 3581 active images during a 16 MiB private allocation. At 3182 the 64 MiB Vulkan request had flags 0xa, type 1, non-dedicated. Mapping succeeded but import returned -8, followed by hidden video memory dialog. Previous log suppressed -8 as import=0 mapped=0. Clean manual exit.
Installed and readback verified 07e192bdea59 plus matching symbols. Host import now allows an equivalent coherent host type on the same heap with optional additional caching for ordinary allocations. Dedicated resources retain their exact type. Under sustained load medium views try 4 MiB slabs before falling back to 2 MiB. 620 synthetic views took 52 vs 105 images. Ten checks passed. Test skip again, check NXVK host types, candidate properties, retry, HMAP image exhaustion and VAFAIL. Unskipped cinematic remains separate.

### Tekken 8 pre-intro stall, 2026-12-20

tek54 on 07e192bdea59 stopped at one present, 89 completed submits, zero movies, eight rc=0x416 refusals at 3581 active, no Vulkan retry. autorun_runtime.log:2792 first refusal on the 0xb70000 tail of a 0xb7e000 commit starting 0x2000 into a granule. Six failed commits on tid 4, plus a failed 1352 KiB allocation on tid 100. At 7168 pooled views the new slabs used 222 images vs 240 previously.
Installed and readback verified a9e9f9c80526 with matching symbols. Start independent small view pooling at 384 active instead of 768. Keep trimmable heap threshold 1536. High private RW commits with partial first granule and aligned end above 2 MiB through 16 MiB now use a single image with inaccessible prefix. Replay covered ENOSPC, ENOMEM fallback and page protections. Eleven local checks passed. Check startup img_full, active maps, frames and movie_reads before testing skip. Vulkan fallback from 07e192bdea59 still awaits device coverage.

### Tekken 8 coherent upload memory, 2026-12-20

tek55 on a9e9f9c80526 reached frame 770 after skip with no img_full. Hidden OOM followed failed 64 MiB type 1 flags 0xa allocation. Host import mask 0x4 permits only type 2 (0xb), missing HOST_COHERENT requested by type 1 (0x7). Do not silently substitute. Installed e93de140126e and matching symbols with readback verification. One native 64 MiB coherent spare per eligible device when at least 2 GiB free at creation. Only a matching failed request can claim the unused block. Check NXVK coherent spare creation and claim, subsequent OOM, img_full, and frames. Twelve local checks passed. Unskipped crash remains separate.

### Tekken 8 native heap fragmentation, 2026-12-20

tek56 on e93de140126e after skip. Two successful type 1 spare creation logs across device creations, no claim. The first 64 MiB failure moved to type 0 (flags 1, mask 7) at frame 802, 64 MiB less live Vulkan memory, same hidden OOM. No mapping-limit failures. At 97s heap_free_mb=614, backed_mb=4160, pooled_allocs=51, shared_allocs=4857. The reserve worsened pressure.
Installed and readback verified 26db0ecefc13 with matching symbols. Removed spare. kaiHEN non-swap backing now pools small allocations using page-aligned arenas and tries exact large allocations. 15 local checks passed. Compare MEMPOOL hits, shared allocations, heap free and frame progress after skipping. Synthetic page-alignment-only test pooled 1024 x 64 KiB in 32 arenas, no device measurement yet. Unskipped crash remains separate.

### Tekken 8 idle title screen, 2026-12-20

tek57 on 26db0ecefc13 after intro skip reached Press Any Key. User confirmed HOS error with no input, title still visible. Final WiFi ms=119137 presents=1832 submits=25055/25054, 60/60 HEN replies, img_full=0 popup=0 faults=0. Steady 34-35 FPS, reads flat at 1056, live GPU bytes 1411593728. Last full SD interval heap_free_mb=784, pooled_allocs=4005, shared_allocs=0. No terminal stack. No evidence of previous OOM or fresh playback. 
Installed and readback verified 5a30db8d5c52 with matching symbols. Removed periodic successful-present window queries and Switch 2 scaled readback, fixed blit failures and pool cleanup. First swapchain scaled, second appears unscaled, no proof these changes address the cause. Faster WiFi and broader Vulkan sampling for presents 1650–2150. Sixteen checks passed. Repeat skip and idle 60s at title to isolate termination. Compare additional GPU operations, FEX samples and memory counters. Unskipped cinematic remains unverified.

### Tekken 8 second idle title crash, 2026-12-20

tek58 on 5a30db8d5c52. Last heartbeat 169679 ms / 1879 presents, 25296 submits, 85/85 HEN replies, img_full=0 popup=0 faults=0. Steady 23–24 FPS before rapid capture vs 34–35 previously, 810 MiB free, same 1411593728 GPU bytes. No new movie reads or reported GPU error. Different elapsed times, similar submission count to tek57. No terminal stack. Removing periodic display diagnostics did not resolve it.
Installed b7f6ed7bbb5e with matching symbols, FTP readback verified. Armed /switch/wine/vkd3d-single-queue-once.flag for next VKD3D launch only. Look for VKD3D_CONFIG, NXVK queue family and GPU op=vkDriverStats (OunceVK totals, peak inflight, no reset). Repeat same skip/idle. Single queue is a diagnostic only. Thirteen local checks passed.

tek59 on b7f6ed7bbb5e. VKD3D_CONFIG=single_queue confirmed, still requested family 0 and 1. User pressed A this time. Last 10s window 234 frames, worst 44ms same as tek58. 1603 presents, 21210/21210 vkQueueSubmit2 returned, 0 failures, +40 MiB live GPU allocations after last present sample. Polaris log (check separately from autorun) has four tid=0004 commits of 0xb7e000 failing STATUS_NO_MEMORY, absent in idle tests. Heap small free 761728 KiB, aligned free zero, scan incomplete. First 64KiB prefix succeeded after 0xb80000 failure but 0xb70000 tail still too large. New generic aligned private RW ENOMEM fallback retries smaller runs, bounded to current span. Look for [HMAP] fragmented commit and check VAFAIL 0xc0000017, img_full on retest with A. Idle crash cause remains open.
Installed 0ac7301d1ecb and hot50 symbols, verified via FTP. Single queue flag not rearmed.

tek60 on 0ac7301d1ecb. A after intro skip froze on frame 1429. No repeated STATUS_NO_MEMORY commits. Hidden NXWIN dialog explicitly reported out of video memory at 1480.27/2132.00, vkAllocateMemory 67108864 type 0 flags 1 mask 7 failed -2, retry_available=0. Post-failure heap free 518 MiB, img_full=0, 85/85 HEN replies. On manual quit only 118/119 parked after 5 s, 524w wine_dinput_worker held out, phase 9 forced host exit. No terminal fault packet. Test new device-local-only non-dedicated same-heap cached host import on native allocation failure, plus quit checkpoint at message poll timeout. Watch NXVK retry request, host types, import candidate, fragmented retry, OOM, img_full, QUIT. If type 2 is rejected do not drop requirements for coherent memory. No evidence yet that the title idle crash is the same fault.
Installed 1fafa27902b2 with matching profiler symbols, verified both by FTP readback. 15 local checks passed. Hardware test pending.

tek61 on 1fafa27902b2. After A, frame 1301. Polaris log 3927-3956 is critical. 64 MiB type 0 flags 0x8 non-dedicated native OOM, imported type 2 same heap successfully, then d3d12_resource_create_placed failed to bind image vr -8. Subsequent 0x1be000 guest allocation on tid=0188 hit kaiHEN 0x416 at 3581 active, 483 MiB free afterward. No popup. 97/97 HEN replies. Manual quit 117/118 parked, 268w RenderThread 0 unparked, phase 9. Avoid device-only type substitution despite successful host import. New test pools small views starting at 192 active and keeps one unused native zero-init device-only 64 MiB block per device after second eligible request with >=2 GiB free. On different ordinary allocation OOM release it and retry unchanged. Check native image block created/claimed/released, image bind, OOM/VAFAIL/img_full. Watch for earlier pressure as with tek56, revert reserve if counterproductive. 15 local checks passed.
Installed c39678dd1878 and profiler symbols, verified both by FTP readback. Device test pending.

tek62 on c39678dd1878. SD Polaris logged native image block type 0 created successfully, no claim or release before two 0x416 refusals at 3581 live. Last WiFi 140908 ms frame 1643 with 20576/20576 successful submit calls, 71/71 HEN replies, img_full still zero. Main thread 0xb7e000 commit failed on 64 KiB piece at +0x940000 from aligned base, returned STATUS_ACCESS_DENIED instead of OOM. Another 0x821000 allocation failed on 0x82000. 506112 KiB free. No terminal stack. New allocator re-probes larger split commits every four successes, tries exact sub-arena malloc on pool miss, pools medium views earlier, avoids extra split for eligible lone PE data spans and reports ENOSPC commits as STATUS_NO_MEMORY. Synthetic transient fragment replay required 23 mappings vs 184 with the old sticky minimum. 19 local checks passed. Check for 0x416, live mapping counts, memory failures, native image block claim, and frame progress after pressing A.
Installed 76cfe7bcbce7 and matching profiler symbols, both FTP readback verified. Hardware test pending.

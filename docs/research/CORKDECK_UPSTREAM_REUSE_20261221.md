# Reusing upstream Wine and Steam projects on Switch 2

21 December 2026 · Initial review at 2656 · Implementation through 2692

Use games as regression cases. Select runtime behavior from executable metadata, runtime capabilities, engine configuration and user preferences. Keep title, folder and AppID overrides out of compatibility decisions.

## Implemented and verified on the host

| Upstream source | Change in CorkDeck | Evidence and limits |
| --- | --- | --- |
| Wine 11.18 [objects](../../server/object.c), [handles](../../server/handle.c), [waits](../../server/thread.c), [events](../../server/event.c), [mutexes](../../server/mutex.c) and [semaphores](../../server/semaphore.c) | The [generator](../../horizon-wine/tools/wine_server_core.py) selects 50 definitions from seven source files including object.h. No server C file needs a standalone Unix build. One thread identity spans pipe and direct requests. Owner exit now reaches a mutex even when its last handle closed during a wait. | The [regression guide](../../horizon-wine/tests/wine_server.md) covers lifetime, handle recycling, abandonment, selected upstream tests and the Windows probes. Native scheduling, names, process state, APCs and unsupported polling sources remain in Horizon. |
| [DepotDownloader shared manifests](https://github.com/SteamRE/DepotDownloader/blob/master/DepotDownloader/ContentDownloader.cs#L199-L231) | [Resolve](../../horizon-wine/source/steam/steam_backend.c) the requested depot ID in the source app. Keep the game's original selection and group sibling lookups. Bound redirects and refuse cycles. An unusable 64-bit entry no longer suppresses a valid 32-bit alternative. | [Synthetic metadata](../../horizon-wine/tests/steam_shared_depots.c) covers grouped and chained lookups, architecture, public branches, cycles and size estimates. Live Steam entitlement and CDN checks require a signed-in device. |
| [Winetricks VC runtime checks](https://github.com/Winetricks/winetricks/blob/master/src/winetricks#L12645-L12653) and [Valve first-run checks](https://partner.steamgames.com/doc/sdk/installscripts) | The [prerequisite inspector](../../horizon-wine/source/steam/steam_prerequisites.c) matches missing imports to files present in the pinned package for that architecture. A prior attempt marker cannot suppress a repair. Game and Wine files take precedence. | [Host tests](../../horizon-wine/tests/steam_prerequisites_host.c) verify 25 x86 and 26 x64 files, then remove and restore one per architecture with network access disabled. The NRO contains no Microsoft installer. |

Run `sh horizon-wine/tests/check-steam-host.sh` for the offline fixtures. Set `CORKDECK_VC14_X86` and `CORKDECK_VC14_X64` to the corresponding pinned installer paths for the optional package checks. The tests read the archives without executing them.

### Build 2662 verification

- The Switch 2 FEX build generated both the NRO and the 51,496-function symbol index. An independent extraction matched byte for byte. Ninja recorded both Wine includes as production dependencies. All 45 top-level server C files still match Wine 11.18.
- The host ran 10,220 synchronization assertions and 6,000 cross-thread waits per configuration under ASan with UBSan and separately under TSan. The selected kernel32 DuplicateHandle tests passed 27 checks. The handle table test exercised 800,000 randomized operations across 20,000 slots.
- The host reproduced [kernel32 tagged-handle behavior](../../dlls/kernel32/tests/sync.c) and checked process self-waits. [Wine handle enumeration](../../server/handle.c) now reports inheritance and close protection, including when a recycled slot sorts before older handles.
- The [Mono installation test](../../horizon-wine/tests/check_mono_install.py) detected Celeste as managed x86 and verified 345 files against the staged MSI after installation and repair. Adding x64 support brought the count to 356. The local script test read DiRT 2's install metadata.
- The i686 and x86-64 synchronization probes compiled. Running them under reference Wine and through the Switch guest ABI remains pending. Offline installation tests do not establish that a game starts or presents a frame.

The [Proton prefix tracker](https://github.com/ValveSoftware/Proton/blob/proton_11.0/proton#L580-L613) is worth revisiting for a versioned prefix migration. CorkDeck shares Windows files across games. Deleting a tracked file during a game update would first require a reliable record of ownership across those games.

### Device results on 2662 and changes in 2663

The tester reported that Wreckfest and Animal Well still ran. The three startup failures persisted. The logs point to different problems, so passing the server tests alone cannot establish compatibility.

| Game | Evidence on 2662 | Change and next device check |
| --- | --- | --- |
| Tekken 8 | Four failed mappings at 3,581 active images. Wine returned `STATUS_NO_MEMORY` for repeated requests of `0xb7e000` and `0x821000` bytes. | Preserve aligned high private buffers found with `MAP_FIXED_NOREPLACE` as one backing when possible. Retry larger pieces after four successes under fragmentation. [Host replay](../../horizon-wine/tests/check_commit_chunks.py) used 25 images for the second request under a simulated temporary 32 KiB cap. Check `high_exact`, `regrows`, `img_full` and continued presents after input. |
| Celeste | Wine Mono loaded and both named threads resumed. The report ended during managed startup without a terminal exception. | [Request](../../horizon-wine/source/runtime.c) the [Wine Mono interpreter](../../dlls/mscoree/metahost.c) only for Celeste.exe on PE32 FEX. The [environment test](../../horizon-wine/tests/check_mono_launch.py) checks scope. Confirm the MONO log entry and first frame, then measure playability. The cause remains open. |
| DiRT 2 | The dialog DLL loaded and the program exited with code 1. No missing drive was reported. | [WoW64](../../dlls/wow64/virtual.c) now splits the low reserved gap at the guest image and preserves native addresses when queried directly. The [walk test](../../horizon-wine/tests/check_wow64_image_walk.py) verifies that enumeration advances through both ranges. This fixes a query bug. Its connection to the dialog is unconfirmed. |

Build the ARM64 `dlls/wow64/aarch64-windows/wow64.dll` target separately in `horizon-wine/build-wine-amd64-pe` and use `llvm-strip --strip-debug` for the deployed System32 file. Rebuilding the NRO alone does not update that DLL.

### Device results on 2663 and changes in 2664

- **Tekken 8** used the exact high allocation path 222 times. No fragmented allocation recovered a larger chunk. The same four requests still failed at 3,581 active images. Build 2664 backs the initial committed stack granules in one inaccessible image before Wine applies stack and guard permissions. The [allocator replay](../../horizon-wine/tests/check_commit_chunks.py) checks one image for a 1 MiB worker stack, a larger reservation with room to grow, and fallback to 16 images on allocation failure. With at least 2,048 live pooled views, grouping starts at 1,024 active mappings. Other workloads keep the 1,536 threshold. Check the guarded stack count, active mappings and frame progress after input.
- **Celeste** reached an execute access violation on a read-write page at 0x0ef21038 after roughly three seconds with the interpreter. Build 2664 removes that override. The [FEX patch](../../horizon-wine/fex/kaihen-2612.1.patch) adds Wine Mono's PE32 DLL name to the existing Mono detector. Automatic code checks now cover managed x86 images and respect explicit settings. The [launch test](../../horizon-wine/tests/check_mono_launch.py) exercises the CLR header bounds and DLL recognition. Check for PE32 CLR detection, `smc=mtrack`, D3D11 initialization and a first frame.
- **DiRT 2** reported 4,465 successful protection changes, one missing output pointer and no other protection errors. The same dialog appeared and the user closed the application. Build 2664 reports whether an invalid basic query ended a normal address-space walk and classifies rejected memory releases. These diagnostics leave Windows status codes unchanged. The activation failure remains unresolved.

The 2664 device set includes the runtime NRO, its matching symbol index and the updated ARM64 `libwow64fex.dll` in System32. It retains the WoW64 DLL from 2663. Host tests establish allocator and translation behavior in fixtures. Each game still needs a device run.

### Device results on 2664 and changes in 2665

- **Tekken 8** recorded 129 grouped stacks and a last sampled backing count of 2,754. The earlier image limit error did not appear. The separate `Polaris-Win64-Shipping.log` captured a failed 11,768 KiB commit at `0xa078d2000`. Even the first 64 KiB backing failed with `ENOMEM`. The [allocator](../../dlls/ntdll/unix/horizon.c) now drops speculative extensions and can use 32 KiB pieces for private read/write commits under pressure. The [replay](../../horizon-wine/tests/check_commit_chunks.py) tests the prefix, sustained fragmentation, larger subsequent allocations, and refusal to split on `ENOSPC`. Check `half_commits` and the game log after pressing a button.
- **Celeste** reached D3D11 again. Its last sampled FEX compilation was inside a window procedure called from `NtUserSetWindowPos`. No fatal exception was recorded. The [WoW64 CPU module](../../horizon-wine/fex/kaihen-2612.1.patch) restores each outer dispatcher's stack state after a nested simulation exits through `NtCallbackReturn`. The [host test](../../horizon-wine/tests/check_fex_callback.py) covers two nested returns and the disabled return cache. Look for the Mono detection and nested return markers, then verify the first presented frame.
- **DiRT 2** reached the SecuROM dialog. A basic memory query reached the address limit, a release used a null base, and 5,945 protection changes succeeded. One call omitted its old-protection output pointer. Twelve mapped-file comparisons returned `STATUS_NOT_SAME_DEVICE`. Following [Wine's mapping server](../../server/mapping.c), the Switch 2 server now distinguishes unknown bases from known, different mappings. The [view test](../../horizon-wine/tests/check_kaihen_image_views.py) covers both cases and fileless sections. The next log records the view types without paths. There is no evidence yet that the comparisons caused the activation error.

The 2665 device set updates the runtime NRO, its matching symbol index and System32's ARM64 `libwow64fex.dll`. The three games still need a device retest.

### Device results on 2665 and changes in 2666

- **Tekken 8** presented 995 frames before a native Rust abort. The last memory sample recorded `half_commits=0`. The 32 KiB fallback still needs a device run under pressure. Five worker threads were building graphics pipelines during the last reporting interval. The available stack does not identify the operation that aborted. On Switch 2, the [runtime](../../horizon-wine/source/runtime.c) now limits Unreal VKD3D pipeline construction to two simultaneous calls by default. Set `ue-limit-pipelines=false` to compare. Look for `[VKPSO-LIMIT]` and an abort code of 1 if the abort happened inside a tracked pipeline call. The [host test](../../horizon-wine/tests/check_native_pso.py) runs six callers and checks reentry and fallback.
- **Celeste** logged Mono detection and nested callback restoration. Execution reached SDL3, but the trace ended without recording the fault. The [FEX patch](../../horizon-wine/fex/kaihen-2612.1.patch) uses guest return lookup for managed PE32 processes so that a replaced JIT method cannot leave a stale host return address in the predictor. Check for `[MONO] managed x86 using guest return lookup` and the first frame. The [return test](../../horizon-wine/tests/check_guest_return_bounds.py) exercises the runtime setting, FEX reader and thread initialization.
- **DiRT 2** compared known images in all twelve cases and exited with status 1 after the SecuROM dialog. The logs do not establish why activation failed. Two 160 KiB regions remained lent during shutdown. The [server](../../dlls/ntdll/unix/horizon.c) now registers the socket poller for shutdown, keeps joinable threads attached and queues retiring workers before unregistering them. A failed join blocks process reuse. Check for zero remaining CorkDeck regions and a return to the launcher after dismissing the dialog.

The 2666 host run passed 52 targeted checks, both sanitizer runs of 10,220 Wine synchronization checks and the guest image and FEX options probes. The independently generated 51,500-function symbol index matched byte for byte. All three games need a new hardware run.

### Device results on 2666 and changes in 2667

- **Celeste** logged managed x86 guest return lookup and reached DXVK. The low 4 MiB import at `0x12f90000` failed with `VK_ERROR_FEATURE_NOT_PRESENT`. The driver returned a fallback mapping above 4 GiB, which WoW64 correctly rejected. FNA then failed to create the backbuffer vertex buffer. The invalid handle came later when Celeste tried to open its error log.
- On the wide Switch 2 host the [Vulkan bridge](../../dlls/win32u/vulkan.c) can now use a cached, same-heap UMA import for a 32-bit coherent buffer. It cleans and invalidates the CPU cache on mapping, submission, successful fence and timeline observations, idle completion and unmapping. Dedicated images remain excluded. Check for `[NXVK] WoW64 cached import`, a first present and any visual corruption or stalls. The [mapping replay](../../horizon-wine/tests/check_vulkan_wow64_mapping.py) checks type selection, cache calls and lifetime. GPU visibility and cost need hardware testing.
- **Tekken 8** logged 2,799 waits at the two-call pipeline limit and 858 presents at the final progress sample. The per-game log subsequently recorded repeated allocation failures, including failed 32 KiB retries and an 11,768 KiB commit with 466,624 KiB still reported free. The earlier Rust abort did not appear in this capture. The last 15 mapping retries returned kernel invalid memory state at adjacent destinations with the same backing address.
- The runtime now returns the unused 64 MiB image reserve when free heap falls below 1 GiB at presentation. The [UE configuration helper](../../horizon-wine/source/ue_compute.h) requests on-demand pipelines for the Polaris package under TEKKEN 8. It accepts the exact previous compute defaults and leaves custom sections alone. The game may save settings it reads. Check for `[UE] Polaris requests on-demand pipelines`, the reserve release, pipeline counts, frame progress and remaining memory. Large eager anonymous mappings check for native overlaps before allocating backing. If the mapping still fails with invalid memory state, the log now records source and destination region information.

The 2667 runtime and matching 51,502-function symbol index use the 2666 WoW64 module. Host verification covered 55 targeted checks, the device Engine.ini fixture, free-range tests and both runs of 10,220 Wine synchronization checks. DiRT 2 was skipped this round.

### Device results on 2667 and changes in 2668

Celeste used the cached 4 MiB WoW64 Vulkan import and presented at least 237 frames. The last snapshot recorded no fatal exception and the last game message was `DIA/FONT LOAD`. The user saw a Switch system error. The stack log ended mid-record and the game error file was from an older run. The faulting instruction remains unknown.

Build 2668 addresses two possible races in the [WoW64 FEX port](../../horizon-wine/fex/kaihen-2612.1.patch). For managed x86 code, FEX validates the bytes used during decoding so a later Mono call patch cannot silently change the expected checksum. It also ends writable blocks at branches or 16 instructions. Invalidation now holds the thread registry lock while walking the registry. The [host regression](../../horizon-wine/tests/check_managed_smc.py) simulates changing a call displacement and concurrent thread registration.

The 32-bit Vulkan thunks now record submissions, presentation, image acquisition, waits and mapping. Managed sessions collect extra detail for the first 480 presents. Check the last paired GPU counts, the first three managed invalidation messages and whether Celeste reaches `LEVELS LOAD`. An outstanding call in a sample alone cannot identify the cause of a crash.

The 2668 symbol index matched all 51,503 functions in an independent extraction. All 56 targeted host checks passed. Both synchronization runs passed 10,220 assertions and 6,000 cross-thread waits each. Reaching the title screen remains a hardware check.

### Celeste on 2668 and changes in 2669

FEX reported managed guest return lookup and revalidation of three code pages. The last samples show matched entry and return counts for 1,776 submissions, 571 presents, 572 acquisitions and 1,086 semaphore waits, with zero recorded failures. The final game message was again `DIA/FONT LOAD`. Celeste calls `AreaData.Load` next. All 27 installed binary maps parsed through EOF over FTP. No fatal PC survived in the log.

The [WoW64 continuation path](../../dlls/ntdll/unix/server.c) now honors the FEX suspend request after the translator has saved its x86 state and left simulation. Previously only ARM64EC could enter the suspension wait there. [Host tests](../../horizon-wine/tests/check_horizon_suspend.py) exercise the register and callback guards, nested suspension and final resume. Whether this path caused Celeste's exit remains unknown.

The [launcher](../../horizon-wine/source/runtime.c) requests Mono's nonconcurrent major collector for Celeste alone. Observation mode adds GC logging and bounded map read diagnostics. Check for `[MAP-READ]`, GC events, `wow64_suspend` and `wow64_resume` around level loading. The managed recorder reopens syscall sampling at first presentation and retains the guest stack pointer in translated worker samples. A hardware run through `LEVELS LOAD` and the title screen is still required.

### Celeste on 2669 and changes in 2670

The recorder saw all 542 presents, 1,689 submissions, 543 acquisitions and 1,092 semaphore waits return without errors. Five maps reached EOF. The game log ended after the 23-byte probe of `2H-OldSite.bin`. Mono completed major collections and five nursery collections. The loader's suspend and resume calls returned success at 45,036 and 45,037 ms. Neither WoW64 wait marker appeared, so this run leaves the new continuation path unverified.

At 45,227 ms the main thread sampled at guest address `0x7eb6a310`. The installed x86 Mono DLL matched the local file byte for byte. With image base `0x7e900000`, RVA `0x26a310` is the loop after the “Unknown thread state” log call in `mono_threads_exit_gc_safe_region_internal`. This was a translated execution sample. No fatal PC or corresponding assertion message was recorded.

Build 2670 requests cooperative suspension and a 16 MiB nursery for Celeste alone. The [map trace](../../horizon-wine/source/sd_cache.c) skips short header probes and reports the reading thread's handle. The [profiler](../../horizon-wine/source/thread_profile.c) can sample that worker even below the usual CPU cutoff. Check the next run for map completion, `LEVELS LOAD`, the title screen and any Mono assertion. Host tests validate environment selection and sampling, while the actual suspension policy and game progress still need device validation.

### Device results on 2670 and shared runtime changes in 2671

All 27 maps reached EOF. Celeste printed `DONE LOADING` at 99,597 ms on its own clock. The loader exited with code zero, a major collection finished and another worker began compiling code. The recorder counted 2,905 successful presents. Submission 8,780 was in flight at the final sample. Neither a Vulkan error nor a fault PC survived, so that submission alone cannot identify the cause of the exit.

The [FEX bridge](../../horizon-wine/source/fex_unix.c) now serializes publication, profiler registration and the last read of the executable mapping with release. A [concurrent regression](../../horizon-wine/tests/check_fex_publication.py) closes the mapping before the trace callback consumes its copied metadata. The profiler follows JIT activity directly. The recorder captures five seconds of detailed GPU events after the first worker exits during presentation.

The [launcher](../../horizon-wine/source/runtime.c) now selects cooperative suspension and serial major GC with a 16 MiB nursery for FEX-translated PE32 CLR images. Diagnostics only control the optional GC log. The map path filter and the title-specific [Unreal pipeline override](../../horizon-wine/source/ue_compute.h) were removed. The shared Unreal compute defaults leave existing pipeline settings intact. Device validation through the title screen and gameplay remains pending.

### Device results on 2671 and profiler changes in 2672

Celeste reached dialogue and font loading. The last GPU counters show 782 presentations, 2,408 submissions, 783 acquisitions and 1,572 semaphore waits, all returned with zero recorded errors. The last stack record was truncated. The run did not record a fatal instruction or a completed level load.

The launch report selected Observation and logged the profiler as off. The presence of `hot50.bin` nevertheless started the 5 ms thread sampler. At 85,247 and 85,267 ms the main thread was sampled inside the table move in `nx_hot_publish` (return address `0x8369ba0` for the 2671 runtime). A lower-address JIT arena could cause a move of all previous higher-address entries on every block publication. These samples establish overhead but cannot establish what terminated the process.

Build 2672 honors the resolved profiler setting independently of symbol installation. Explicit profiling now uses a [fixed-capacity address index](../../horizon-wine/source/diagnostics/hot_blocks.h) with constant-time insertion. [Host tests](../../horizon-wine/tests/check-app-host.sh) cover startup with and without symbols, collision handling, block boundaries, full capacity and slot reuse. The next Observation run should keep the GPU, syscall and translation logs without pausing threads or generating new `fex_exec` stack samples. Verify progress through loading and the title screen on hardware.

### Device results on 2672 and managed x86 dispatch in 2673

The Celeste run at 13:41:43 logged the profiler as off. There was no sampler startup or `fex_exec` entry, and `hot50.tsv` matched the previous run byte for byte. The game logged dialogue and font loading as complete. At 76,869 ms all 703 presents, 2,172 submissions, 704 image acquisitions and 1,414 semaphore waits had returned with zero recorded failures. Both the main and worker threads compiled guest code in the last 150 ms. The trace ends without a fault PC. Compilation samples alone cannot identify the instruction that stopped the process.

The earlier return policy still allowed FEX to patch direct exits with a shared host target. Build 2673 tests whether a link becomes stale when a managed JIT changes code. For PE32 CLR processes, direct exits use the existing per-thread L1 lookup with a guest address. A cache miss or active single-step trap reaches the dispatcher. Native processes retain direct linking. The [branch tests](../../horizon-wine/tests/check_guest_return_bounds.py) exercise constant, entry-relative and register targets.

On the next device run check for `[MONO] managed x86 using guest lookup for direct branches` and progress through level loading to the title screen. The crash recorder now tags sampled `fex_invalidate` events with the page in `code` and the thread in `handle`. It records the first four changes and subsequent powers of two to bound overhead.

### Device results on 2673 and managed translation in 2674

The 13:53:12 run confirmed guest lookup for direct exits. All 11 sampled invalidations came from the main thread. The last sample was at 59,415 ms for page `0x1b666000`. The process-wide counter skipped changes between powers of two, so the gap to the last record at 74,823 ms does not rule out later invalidations. Dialogue and font loading completed. All 661 presents, 2,046 submissions, 662 acquisitions and 1,330 semaphore waits returned successfully. The main and loader threads both allocated memory and translated code in the last 150 ms. No fatal PC survived.

WoW64 holds its memory notification mutex across a Wine memory operation and the corresponding update of executable ranges. FEX could previously start decoding between those steps. In build 2674, a managed PE32 cache miss drops the shared invalidation lock, takes the notification mutex, reacquires the shared lock and rechecks the cache before decoding. The notification mutex stays held through publication. Single stepping follows the same lock order. Existing translations retain their fast path. New compilations can now wait for one another, so measure startup time on hardware.

The [concurrency test](../../horizon-wine/tests/check_managed_compile.py) races two cold lookups and a single step against the WoW64 allocation callback. The next device run should log `managed x86 compilation synchronized with memory notifications`. In the crash recorder, `fex_reuse` marks a sampled cache hit after waiting and `fex_rwx_reserve` marks a successful writable executable reservation. Invalidation sampling now gives each thread its own initial samples and records occasional changes between log messages. Check for level loading and the title screen. The recorded activity does not prove that the mapping race caused the crash.

### Device results on 2674 and managed branch targets in 2675

The 14:33:30 run logged the managed compilation lock and four sampled cache hits on the second lookup. FEX recorded 24 writable executable reservations and 188 sampled invalidations across three threads. The loader reserved code at `0x1ac20000` at 73,782 ms. At 76,747 ms its last recorded translation was `0x1ac261c8`. At 76,748 ms the main thread invalidated the same page, `0x1ac26000`. The loader's next sampled allocation succeeded at 76,778 ms. All 668 presents, 2,067 submissions, 669 acquisitions and 1,344 semaphore waits had returned successfully. The trace ends at 76,779 ms after dialogue and font loading. The translation address is a compilation breadcrumb. The fault PC and the bytes that changed are unknown.

The WoW64 memory lock covers mapping notifications and compilation. Mono can also patch the target of an existing call without any memory notification. Previously the validator read a five-byte relative branch in two pieces and the translation held a fixed destination. Even a change confined to the four-byte displacement triggered page invalidation.

Build 2675 validates the opcode and emits a single ordered load of the aligned displacement for eligible managed x86 near calls and jumps. The load precedes the call's stack write. Other encodings retain full validation. The [host test](../../horizon-wine/tests/check_managed_rel32.py) exercises the selection, validation and IR builder with a mock backend. Check for sampled `fex_live_call` and `fex_live_jump` compilation events on hardware, compare invalidation counts at equivalent loading stages, and verify progress through level loading and the title screen.

### Device results on 2675 and managed allocation and file reads in 2676

The 14:46:02 run recorded 14 sampled live call sites and nine sampled live jumps. At exactly 606 completed presents, the recorder showed 186 sampled `fex_invalidate` events on 2674 and zero on 2675. Neither run reported dropped records. These events cover FEX's runtime checks for changes to translated instructions. File and mapping notifications take separate paths.

Celeste reported dialogue and font loading. Mono logged a full nursery and a completed minor collection with 6,203 KiB promoted. The last two sampled loader reads returned success. The final GPU totals at 71,466 ms included 610 presents, 1,892 submissions, 611 acquisitions and 1,228 semaphore waits, all successful. The crash left no fault PC. The last GC message alone cannot establish the cause.

Build 2676 requests [Mono's runtime allocation path](https://www.mono-project.com/docs/advanced/garbage-collector/sgen/dtrace/) via `MONO_GC_DEBUG=no-managed-allocator` for FEX-translated PE32 CLR programs. The 16 MiB nursery and cooperative suspension remain in place. Check loading time and frame pacing since allocation may cost more. The recorder tags `gc_minor` and `gc_major` with the presentation count and `gc_read` with elapsed microseconds to the first sampled successful read per thread within one second. The runtime leaves routine GC messages to the normal log flusher.

The WoW64 read callback skips empty reads and ordinary data ranges. It retains invalidation for executable intersections, including pages promoted by the guest execute policy, and conservatively handles aliased images. The [range tests](../../horizon-wine/tests/check_guest_permissions.py) cover cross-page reads, no-op requests and failed reads. Check sampled `fex_read_data` and `fex_read_code` markers during loading and verify progress through level loading and the title screen.

### Device results on 2676 and translated pages in 2677

The 15:20:34 run requested the runtime allocator. Mono logged no option error, but the trace cannot establish which allocator it used. Two major collections preceded the first presentation. The minor collection was logged at 71,502 ms after 612 presents. The same loader thread returned success from sampled reads 21 and 56 ms later. All 613 presents, 1,900 submissions, 614 image acquisitions and 1,234 semaphore waits had returned successfully at 71,566 ms. The log stops after dialogue and font loading with no fault PC.

The legacy x86 execute policy promotes readable data to executable memory. Fourteen power-of-two samples of `fex_read_code` imply at least 8,192 read-triggered invalidation passes. None of the eight sampled starting pages matched a sampled compilation page. These samples cannot rule out translations elsewhere in a buffer or between samples.

For managed PE32 programs, build 2677 records the pages FEX marks during translation. A successful read can skip the walk through all code buffers and threads when the entire destination misses those pages. The managed compilation lock serializes publication with read notifications. Marks survive cache changes and page reuse. Aliased images retain conservative invalidation and other programs retain the permission check. Mapping changes still invalidate as before.

On the next run compare `fex_read_data` and `fex_read_code` and check for progress through level loading. For one second after a sampled collection, `gc_io` reports regular-file completions. The file handle, buffer and completion status (`code`) are hexadecimal. Requested bytes, returned bytes and microseconds since the collection log are decimal. Each thread samples full reads, short reads and nonzero statuses separately. The [recorder tests](../../horizon-wine/tests/check_crash_recorder.py) cover sampling, expiry and reset on a new collection.

### Device results on 2677 and managed memory ordering in 2678

The 15:30:54 run recorded 14 sampled data reads and zero code reads. All 15 sampled regular-file completions had status zero. The only short read was at 15,132 ms, before presentation. After 613 presents the loader logged a minor collection at 72,994 ms. The main thread published a translation of guest address `0x1a455750` in the same millisecond. The loader then received 4,096 of 4,096 bytes into `0x1aba4130` at 73,002 ms. All recorded Vulkan operations returned successfully. The trace ends here, with no fatal PC or proof of the cause.

The [FEX defaults](../../horizon-wine/source/fex_options.h) enabled scalar total store ordering but left vector accesses and string operations unordered. Build 2678 opts managed PE32 programs into FEX's existing vector and REP MOVS/STOS ordering paths. A collector can copy references using either path before other threads resume. Explicit program settings take precedence and FEX still gates both settings on its master TSO switch. Additional barriers and scalar copies can slow loading. The [settings regression](../../horizon-wine/tests/check_mono_launch.py) exercises defaults, overrides and aliased images.

Check the next run for `TSO=1`, `vector_tso=1` and `memcpy_tso=1`. During the second after a sampled collection, the recorder tags the first sampled system call on each thread during presentation as `gc_sys` and pairs returning calls with `sys_leave`. It also records the first translation publication per thread as `gc_compile` and the first successful presentation that started after the collection log as `gc_present`. The presentation count is hexadecimal. Compare level loading and frame progress with 2677.

### Device results on 2678 and worker stacks in 2679

The 15:50:43 run logged all three ordering settings enabled and printed `DONE LOADING` after 77,963 ms on the game clock. Ten threads made recorded system calls after each of the first three minor collections. The first new present completed 19, 7, 15, 7, 17 and 19 ms after the six minor collection markers. New presents also completed after both major collections during rendering. All 83 sampled regular-file completions had status zero.

On the recorder clock the loader exited with status zero at 92,664 ms. The main thread logged a major collection at 93,062 ms. Worker `105019c` published code at 93,105 ms, reserved writable executable memory at `0x1b420000` at 93,550 ms and published a translation of `0x1b422e41` at 93,730 ms. The last GPU sample recorded 1,870 successful presents, 5,674 completed submissions and one semaphore wait still in flight. No Vulkan failure or fatal PC was recorded. An earlier build also reached loading completion, so this run alone cannot establish that ordering caused the improvement.

The native TIB follows the libnx stack while `DeallocationStack` retains ownership of Wine's separate reservation. Wine's [stack check](../../dlls/ntdll/unix/virtual.c) previously treated the gap between these allocations as stack space or rejected the active stack, depending on address order. Build 2679 uses the active lower bound when the native range belongs to the current libnx stack. The [regression](../../horizon-wine/tests/check_native_stack.py) reproduces the original mismatch and checks both address orders, WoW64 guest guard pages and ordinary Wine reservations. The link to the device crash remains unconfirmed.

The original syscall window expired 20 seconds after the first presentation, before the fourth minor collection. The [recorder](../../horizon-wine/source/diagnostics/crash_recorder.c) now samples system calls for one second after sampled collections during presentation and five seconds after the first worker exit during presentation. A `worker_start` marker records the Windows thread ID and guest entry address in `code` during these intervals. Check the next run for startup and return statuses on the new worker and continued title screen progress.

### Device results on 2679 and FEX cache synchronization in 2680

The 16:55:46 run reached `DONE LOADING` after 78,343 ms on the game clock. Thread 60 exited successfully at 93,117 ms on the recorder clock. The main thread logged a major collection at 93,517 ms. Thread 100 started 44 ms later at `0x7eacb700` inside Wine Mono. Its initial memory allocation, query and update of the WoW64 thread context all succeeded. The next present completed at 93,574 ms. All 1,911 recorded presentations and 5,797 submissions succeeded. No fault PC or stack growth failure was recorded. The trace cannot establish whether the new stack check ran.

Thread 100 received `STATUS_CONFLICTING_ADDRESSES` at 93,994 ms. In the same millisecond FEX reported a successful executable reservation at `0x1b440000` on that thread. It published translations there through offset `0x2c28` at 94,152 ms. The previous run reached offset `0x2e41` in a different reservation. Those are compilation samples. The 25 ms syscall filter suppressed any immediate retry and the trace cannot identify the faulting instruction.

The [FEX patch](../../horizon-wine/fex/kaihen-2612.1.patch) adds an ARM64 instruction synchronization barrier when a WoW64 thread adopts a translation from the shared map. The publisher already flushes the executable alias. A different core can acquire the map lock without synchronizing instruction fetch. The new barrier runs before filling the local caches, leaving local hits unchanged. The [concurrent compiler regression](../../horizon-wine/tests/check_managed_compile.py) checks the ordering with a mock barrier. ARM64 disassembly confirms the barrier on the shared hit path. Its effect on the crash needs a device run.

The [recorder](../../horizon-wine/source/diagnostics/crash_recorder.c) includes native and guest bounds and a native stack address in `worker_start`. For late managed workers it samples translation publication every 5 ms for the first second and records up to 16 local allocation results in the first two seconds. Check `worker_alloc` for the requested address, result, size, flags and protection in hexadecimal. Compare the next run against progress after the loader exits.

### Device results on 2680 and native worker stacks in 2681

The 17:22:25 run completed loading in 55,675 ms on the game clock. Thread 60 exited successfully at 63,578 ms on the recorder clock. The main thread logged a major collection at 63,983 ms. Thread 100 started at 64,026 ms. The GPU completed another present at 64,038 ms and recorded 1,900 completed presents and 5,763 completed submissions. The last sample showed one pending semaphore wait, zero Vulkan failures and no fatal PC. The FEX instruction barrier did not resolve the crash. Different loading times and more frequent sampling prevent attributing changes in progress to the barrier.

Eight of nine worker allocations succeeded. At 64,507 ms the 64 KiB fixed executable request at `0x1beb0000` failed with `STATUS_CONFLICTING_ADDRESSES`. The immediate retry with a null base succeeded at `0x1b3e0000`. The worker compiled past offsets `0x2c28` and `0x2e41` from the last two runs. Its last recorded syscall committed 256 KiB at `0x23fc0000` with read/write access at 64,704 ms. That call returned success.

The native worker stack address `0x25d2ed2e28` fell outside `0x101882000–0x10197fd20`. The `worker_start` marker ran before `call_pe_entry_point` bound the TIB to the libnx stack. This establishes a startup ordering issue, but it does not demonstrate overflow or stale bounds during guest execution. The guest stack had its own bounds at `0x1bd42000–0x1be40000`.

Build 2681 binds WoW64 workers before [server registration](../../dlls/ntdll/unix/server.c). [Wine memory queries](../../dlls/ntdll/unix/virtual.c) now include the native stacks of live threads, which otherwise appeared in gaps between Wine views. Tracking follows the lifetime of the existing TEB list. Ownership of the native memory stays with libnx. The uninterrupted read path accepts ranges on the caller's own native stack. The [stack test](../../horizon-wine/tests/check_native_stack_write.py) covers gap enumeration, read boundaries, short queries and removal on thread retirement.

On the next run, check that `worker_start` and `worker_alloc` stack addresses are within the native range. Allocation records include the first and last requested byte's kernel permissions (`ffffffff` for unavailable), and the last saved WoW64 EIP and ESP. The saved context can predate an internal native allocation. Neither it nor a translation sample is a fault PC.

### Build 2682, shared PE sections and FEX memory ordering

The 17:49:00 Katana ZERO run on build 2681 stopped in the first executable mapping with `STATUS_NOT_SUPPORTED`. The PE32 header contains eight sections. The section at RVA `0x1d30000` has eight virtual bytes, a 512-byte raw extent and flags `0xd0000040` (initialized, shared, readable and writable). The Switch mapper rejected those flags before the Windows entry point ran. The shutdown records show the runtime exiting after that error.

[GameNative Proton-Wine](https://github.com/GameNative/proton-wine/blob/d81f43c64726517f7e2b062f3b7cd646757310e8/dlls/ntdll/unix/virtual.c#L3383-L3412) and [Hangover Wine](https://github.com/AndreRH/wine/blob/4ddf1ba125d126a583e064172e1c114a3f0e6de0/dlls/ntdll/unix/virtual.c#L2986-L3015) use the server's packed shared file. CorkDeck already prepares that file. Build 2682 routes these sections through Wine's file mapper, advances the shared offset by the rounded virtual extent and keeps import pages private. It splits the mapping before installation because kaiHEN cannot replace part of an image. The existing Horizon fallback uses copies with writeback when section aliasing is unavailable. Concurrent visibility across separate mappings is limited in that mode.

[Hangover revision 27d73d7](https://github.com/AndreRH/hangover/tree/27d73d7c99b2976c422078c8f78a5fbd08f5f47f) pins [FEX d4cfb13](https://github.com/AndreRH/FEX/tree/d4cfb1374afbbda8f3c81bd447eea2c76f41fcc7). GameNative maintains its release changes in the [gamenative patch series](https://github.com/GameNative/FEX/tree/1afd77deea6135c4f5985ffdf1cfec030918e7b2/gamenative) based on FEX-2611.1. The main branch at 555e8bd alone misses these changes. CorkDeck remains on FEX-2612.1 with the staged Horizon ABI. Its WoW64 handler already protects the early thread initialization case covered by patch 0010. Both Wine forks and CorkDeck check for an image before invoking the WoW64 mapping notification.

The [CorkDeck FEX patch](../../horizon-wine/fex/kaihen-2612.1.patch) incorporates Utkarsh Dalal's [GameNative patch 0005](https://github.com/GameNative/FEX/blob/1afd77deea6135c4f5985ffdf1cfec030918e7b2/gamenative/patches/0005-fexcore-fence-plain-loads-before-volatile-metada.patch). It inserts a load fence when transitioning from plain loads to metadata-forced ordered loads and resets the bookkeeping at each translated block. It applies to both CPU modules. This depends on PE volatile metadata and does not establish a cause for a managed runtime crash.

The 17:40:24 Celeste report on 2681 logged loading complete, 1,886 successful presentations and one captured successful worker commit with read-write permissions at both ends. The report ends during active rendering and compilation without a recorded fatal PC. The retained tail has no worker-start record to compare against the native stack bounds.

Run `python3 horizon-wine/tests/check_kaihen_shared_pe.py` for the section loop and `python3 horizon-wine/tests/check_fex_metadata_order.py` for the dispatcher. The former uses a host mapping stand-in and the latter records emitted fence requests. The local header replay uses the eight section descriptors with synthetic data. Device checks still need to confirm the first mapping succeeds and the game reaches presentation.

### Build 2683, WoW64 translation and native worker lifetime

The 18:15:24 Katana ZERO run on 2682 entered its main loop, initialized Steam and audio and reported 19 successful presentations. This confirms the previous PE mapping blocker was removed on the Switch. The swapchain was resized after present 6. The game log ends inside a buffered resolver line. The crash tail shows a worker exit with status 0xffffffff at 9,176 ms, then activity through 9,695 ms. No fatal PC or resolver result was retained. A missing save was followed by normal startup.

The 18:15:43 Celeste run logged dialogue and font loading. At 73,225 ms the device recorded 610 presentations and 1,893 submissions with no errors and matching entry and return counts. Three recorded 4 KiB reads after the minor collection completed in full. The last syscall returned at 73,227 ms. No faulting instruction was recorded. The shorter run is insufficient to identify a regression in the previous FEX change.

The [allocation race test](../../horizon-wine/tests/check_managed_compile.py) failed on 2682 when run with the managed flag off. A cold WoW64 compiler and a single-step compiler could start decoding before the allocation notification updated executable ranges. The [FEX patch](../../horizon-wine/fex/kaihen-2612.1.patch) uses the existing notification lock for both kinds of WoW64 program and rechecks the cache after waiting. Hot hits still avoid that lock. The test passes under address, undefined behavior and thread sanitizers. This race was already guarded in managed execution, so it does not explain the Celeste run.

The [native thread wrapper](../../horizon-wine/source/fex_exceptions.c) now provides separate exception stacks to Switch 2 workers that never enter Wine. It reuses the existing TLS lifetime logic independently of paging. The original SDK fallback saves registers on the interrupted stack and then uses a shared stack. [Large and uncached reads](../../horizon-wine/source/sd_cache.c) into low guest addresses now use bounded native buffers for service IPC. The [runtime log](../../horizon-wine/source/runtime.c) flushes once every five flusher ticks during the first minute of drawing to reduce truncated reports. Remote snapshot cadence is unchanged.

[GameNative Proton-Wine](https://github.com/GameNative/proton-wine/blob/d81f43c64726517f7e2b062f3b7cd646757310e8/dlls/ws2_32/unixlib.c#L696-L754) and [Hangover Wine](https://github.com/AndreRH/wine/blob/4ddf1ba125d126a583e064172e1c114a3f0e6de0/dlls/ws2_32/unixlib.c#L695-L753) normalize incompatible socket hints before calling the host resolver. The Switch adapter at 2683 followed their TCP and UDP behavior, rejected unsupported socket types and mapped service, flag and socket type errors to Winsock. The guest still receives its requested type and protocol. [Host tests](../../horizon-wine/tests/ws2_hostname.c) use a mock resolver. None of these tests establish the cause of the two device terminations.

### Device evidence from 2683

The last Katana ZERO report at 18:34:46 records a successful map of `ws2_32.dll` at 967 ms and the start of mapping the 0x7d4000-byte DXVK `d3d11.dll`. The report has no corresponding map result or exception address. The earlier resolver line on 2682 came from a different run that reached presentation. It cannot establish a DNS failure on 2683.

Celeste at 18:34:57 finished loading in 78,713 ms. Thread 60 exited successfully. Mono completed a major collection, a new WoW64 thread entered and a 64 KiB allocation succeeded. At 94,380 ms, 1,842 presents and 5,590 submissions had returned without a reported Vulkan failure. The last compile samples have no fault PC. Neither report establishes why the console closed the process. Both games need new runs on 2687.

### Wine paths restored in 2684–2687

| Build | Production path | Switch integration |
| --- | --- | --- |
| 2684 | The [PE reader](../../horizon-wine/tools/wine_server_image.py) uses the directory helpers through `get_image_params` from [server/mapping.c](../../server/mapping.c). It reads CLR flags, load configuration, exports and version information. | [Image backing](../../dlls/ntdll/unix/horizon_pe_image.h) uses Horizon descriptors and memory files. Positional reads preserve the file cursor. The rest of the mapping server remains local. |
| 2684–2685 | [Wine's protocol header](../../include/wine/server_protocol.h) supplies the request, reply and shared data types. The local registry wire header and manual copies were removed. | The fork retains the directory-query extension. [Regeneration](../../horizon-wine/tests/check_wine_protocol.py) checks the base version, the extension and the generated files. Window properties preserve the full atom field width. |
| 2685 | All functions in [server/atom.c](../../server/atom.c), including its six handlers, compile with Wine's hash and comparison helpers. Classes and properties use the same user atom table. | [Horizon bindings](../../dlls/ntdll/unix/horizon_atoms.c) supply allocation, NLS access, locking context and request transport. The class and property paths release references on replacement, removal, failure and destruction. |
| 2686 | Both call tables come from the full [ws2_32 Unix module](../../dlls/ws2_32/unixlib.c). Wine handles hint normalization, error conversion, ordering, duplicate filtering, packing and WoW64 conversion. Reverse address and name lookups now have implementations. | The [resolver adapter](../../horizon-wine/source/ws2_32_resolver.h) stages IPC buffers, retains the native resolver worker, filters incomplete replies and adapts the IPv4-only service. The Switch build aligns variable-size results. The WoW64 hostname wrapper returns the original error. [Certificate loading](../../horizon-wine/source/crypt32_unix.c) is separate. |
| 2687 | The native bootstrap target compiles Wine's [rtl](../../dlls/ntdll/rtl.c), [rtlbitmap](../../dlls/ntdll/rtlbitmap.c), [rtlstr](../../dlls/ntdll/rtlstr.c), [locale](../../dlls/ntdll/locale.c), [sync](../../dlls/ntdll/sync.c), [env](../../dlls/ntdll/env.c), [exception](../../dlls/ntdll/exception.c) and [path](../../dlls/ntdll/path.c) translation units. The linker retains the needed functions. | [CMake](../../horizon-wine/CMakeLists.txt) isolates names shared with the Unix side and applies the loader's 16-bit wide character ABI. The native loader hands raises to the mapped ARM64 ntdll once its dispatchers are ready. The installed PE DLLs have not changed. |

Previously, the native loader never removed tree nodes, hashed DLL names with a different algorithm, reported success without taking critical sections and classified UNC names as local devices. Wine's own tree functions were already present in the test fixture. A passing fixture alone could miss that production mismatch. [The build check](check_wine_reuse.py) now verifies the source locations of 15 functions in the linked ELF and verifies the four generated server includes against their source.

### Scope of the source audit

Use Python 3.11 or newer and the [Wine 11.18 tag archive](https://codeload.github.com/wine-mirror/wine/tar.gz/refs/tags/wine-11.18). The audit checks its SHA-256 digest before reading it. Run from the checkout root with the Switch cross tools on PATH and an existing configured Ninja directory.

```sh
ninja -C horizon-wine/build-switch2 wine-nx-runtime.nro hot50.bin
python3 docs/research/check_wine_reuse.py --build horizon-wine/build-switch2
python3 docs/research/audit_wine_paths.py /path/to/wine-11.18.tar.gz
```

The 2692 comparison found 9,906 identical and 101 modified files among 10,007 Wine paths, plus 526 local files in the selected formats. Ninja compiles 31 of the changed files directly. Debug information associates retained function names with 36 changed files and 145 local files. For example, the wrapper includes ws2_32/unixlib.c, so that Wine file has 14 function names and no direct compile command. Twelve functions still resolve to ntdll_pe_compat.c, including four heap calls, four activation-context calls, resource lookup and three exception helpers.

The [source comparison](wine-source-delta.tsv) lists files that differ from Wine, local additions and any absent upstream files. The suffix list covers C, C++, headers, assembly, IDL, include fragments, module specifications and templates. This excludes ignored external checkouts, scripts, packaging assets and binary dependencies. A direct compilation flag tracks the Ninja compile command. The ELF column counts distinct symbol names attributed to the file by debug information. Inlining, dead code elimination and missing debug information limit that count. A source comparison cannot prove behavioral equivalence.

The [request index](wine-request-paths.tsv) covers all 309 protocol entries. It gives the Wine handler owner and the first Horizon call in the primary dispatch case, including grouped and conditional cases. There are 200 explicit cases. Seven can also use direct synchronization dispatch. The tool checks the direct request lists on both sides. A missing case requires tracing the client and any alternate routes. An explicit case can still be incomplete. For example, `set_object_permanence` currently returns success without updating object lifetime.

### Remaining replacements and platform work

| Area | Remaining work |
| --- | --- |
| [In-process server](../../dlls/ntdll/unix/horizon.c) | Window, queue, thread and desktop requests share object lifetime, handles and shared memory. The Wine counterparts of 30 explicit requests live in window.c and 23 in queue.c. Port them together with the desktop and input object contracts. Replacing the dispatch switch by itself would leave different object layouts on each side. |
| [Registry](../../dlls/ntdll/unix/horizon_registry_server.h), file descriptors, security and completion ports | These paths use Wine wire types. Their data stores, asynchronous scheduling and handle behavior still have local implementations. Preserve prefix persistence, Switch mounts and IPC while moving ownership into the corresponding Wine objects. |
| [Native bootstrap](../../horizon-wine/source/ntdll_pe_compat.c) | The early heap, activation contexts, resource lookup and parts of exception handling still use stand-ins. A trial link of resource.c and actctx.c succeeded. Resource language selection needs initialized native locale tables. The current bootstrap initializes the mapped PE module separately. Newlib also uses 32-bit wide characters for wcstoul. Resolve those prerequisites before enabling the manifest reader. The bootstrap heap and mapped PE heap must keep separate allocation ownership until both use the same allocator. |
| [Static Unix libraries](../../dlls/ntdll/unix/virtual.c) | DNS API, certificate stores, adapter enumeration, controller input, audio and media still have local service implementations. Winsock resolver coverage does not extend to DNS record queries or the socket server. OpenGL and Vulkan use separate Wine targets with console drivers. |
| Memory, threads and code execution | Horizon virtual memory, the low address window, exception stacks, FEX callbacks, native service buffers and presentation depend on console APIs. Preserve those platform calls while reviewing the surrounding Windows policy against Wine. |

### Regression evidence

Run the [server tests](../../horizon-wine/tests/wine_server.md) and the resolver, loader and Unix-library checks below. The host fixtures do not launch the games or exercise live console DNS.

```sh
python3 horizon-wine/tests/check_loader_indexes.py
python3 horizon-wine/tests/check_loader_counted_name.py
python3 horizon-wine/tests/check_switch2_resolver.py
python3 horizon-wine/tests/check_static_unix_libs.py
python3 horizon-wine/tests/check_wow64_unix_tables.py
```

Build 2687 passed a 107-check host batch plus 15 additional host checks. The two loopback tests and the completion port and registry fixtures ran separately. The synchronization suite reported 10,220 assertions without failures in each sanitizer configuration. The Switch runtime and its 51,579-function index matched the local files after FTP readback. The two unchanged FEX DLLs also matched.

The image tests read both game executables, DXVK and Wine d3d11 and an ARM64X ntdll. The Celeste image reported CLR and IL-only flags. The loader test covers tree adoption and removal, hash behavior, recursive locking, TLS bitmap bounds, path types, unwind lookup and an ARM64 stack walk. The resolver test runs with sanitizers using synchronous and worker dispatch. It covers both call tables, reverse lookups, partial replies, mapped addresses, short buffers and worker errno propagation.

## Build 2688 · Worker startup and shared prefix setup

### What failed on 2687

Both 32-bit titles continued after their first setup errors. Neither log supplied a terminal PC or a Vulkan error at the end of the session.

- Katana ZERO logged a common-dialog activation error (14001). The SD card had the AMD64 Common Controls 6 manifest and lacked its x86 counterpart. DXVK proceeded through device setup and swapchain recreation. Thread 60 left with status 0xffffffff at 10,001 ms. Activity continued through 17 returned presents and 18 acquired images at 10,486 ms. The worker's exit status describes that thread alone.
- Celeste's CLR failed to read InstallRoot and loaded fusion.dll by name. The prefix lacked the Microsoft.NET tree. Loading completed in 79,546 ms. The loading worker exited with status zero and Mono completed a major collection. Worker 100 started at 94,618 ms. A failed fixed reservation was followed by a successful allocation at another address. The last 256 KiB commit at 0x23f90000 succeeded with read/write permissions at both ends. The recorder reached 1,943 returned presents and 5,893 returned submissions. Its last line is incomplete.

### Implementation

- [Wine ARM64 thread startup](../../dlls/ntdll/unix/signal_arm64_start.h) now serves the Unix signal frame and Switch WoW64 trampoline. The adapter translates aliased addresses. Wine initializes the native and guest registers, maps the PEB, converts the floating-point state and calls wait_suspend. A local aligned copy handles the guest byte array. A sanitizer reproduced a misaligned XSAVE_FORMAT access with a direct cast.
- The [Horizon server](../../dlls/ntdll/unix/horizon.c) returns the initial suspend flag for WoW64 and ARM64EC workers, following [Wine init_thread](../../server/thread.c). GetThreadContext and SetThreadContext can wait for the initial snapshot before ResumeThread. Threads without a guest context retain their host start gate.
- The [Switch exception adapter](../../horizon-wine/source/fex_exceptions.c) keeps wrapped threads' exception stacks through SDK TLS destructors and allocator cleanup. A successful threadClose releases storage. A failed close retains ownership. A recycled TLS address loses its old association before the new one is published. The [recorder](../../horizon-wine/source/diagnostics/crash_recorder.c) reserves a separate first-fault slot even when all worker event slots are occupied.
- The [build generator](../../horizon-wine/tools/wine_prefix.py) compiles the XML reader, identity construction and registration callback from [Wine SetupAPI](../../dlls/setupapi/fakedll.c) against ten WINE_MANIFEST resources. [Switch file operations](../../horizon-wine/source/wine_prefix_install.h) apply the resulting per-architecture copy queue before exposing each manifest. The [Framework file list](../../horizon-wine/assets/dotnetfakedlls.inf) comes from support/dotnetfakedlls.inf in the Wine Mono 11.3.0 x86 MSI (SHA-256 df2dfc1665c2511882e7cabd56eafd0c0a3d94e5a7e86f969277f6c189d418d3). Managed launches with Mono present install the corresponding Framework files before setting InstallRoot. A marker permits switching CorkDeck-owned roots in the shared registry view. Supplied files and external registry roots are preserved. No title-specific selection is involved.

### Verification

The 107-check host batch passed, including 10,220 Wine synchronization checks in each sanitizer configuration. Fifteen additional loader and platform checks, both loopback tests, the completion and registry fixtures and the new prefix and thread tests passed. The prefix fixture exercised the actual offline DLLs, ten assemblies and 30 destination files per architecture, interrupted publication, missing members, idempotency and external overrides. The Mono fixture verified 345 x86 files and 356 files with both architectures installed. A separate extraction reproduced the 51,589-function index.

FTP readback matched the NRO (39,003,962 bytes, SHA-256 6aaa352af0c6ef185ea188d09b27bcbbfd8e58900332631fb83a91419e8c09c8) and hot50.bin (2,278,107 bytes, SHA-256 2050dc896a6c5fa753fb42523d8c0499263275743544debbb96c0190db88aadf). Both existing FEX DLLs matched. Each Windows system directory contained all 23 required source filenames. On-device prefix creation and both game runs remain unverified.

## Build 2689 · Vulkan window ownership and WoW64 thread contexts

### What changed on the device with 2688

Both logs identify build 2688 and report all ten x86 assemblies ready. The common-dialog activation error disappeared from Katana ZERO. Celeste resolved the Framework root and loaded fusion.dll from v2.0.50727. Both games still stopped.

- Katana ZERO reached 20 returned presents and 21 acquired images after DXVK recreated its swapchain. At 11,040 ms one semaphore wait was outstanding. Presents continued after worker 60 exited.
- Celeste finished loading in 78,996 ms. After a major collection, worker 100 started and recovered from a fixed-address allocation conflict with a successful allocation elsewhere. At 95,092 ms the log showed 1,901 returned presents and 5,767 of 5,768 submissions returned.
- Both logs show framebufferCreate failing with 0x2559 after Vulkan created a window surface and before the first swapchain. Rendering continued. Neither log recorded a terminal exception or a GPU failure at the cutoff. The outstanding work and the last FEX compilation sample do not locate the crash.

### Shared code and Switch integration

- [Wine's ARM64 signal module](../../dlls/ntdll/unix/signal_arm64.c) now provides both WoW64 context functions on Switch. This removes the separate i386 register transfer implementation and restores Wine's exception reporting flags on self queries. Switch still checks access to tagged handles, CPU storage, unsupported guest state and selector widths. Another thread's state goes through the server.
- [The display driver](../../dlls/win32u/winnx_drv.c) consults [Wine's existing client surface list](../../dlls/win32u/window.c) before opening the console framebuffer for GDI. A Vulkan surface on the same window retains the display while the DIB stays available. A busy surface list defers the flush to avoid reversing the lock order. Other windows can still paint.
- [The PE32 Unix call gate](../../dlls/ntdll/unix/virtual.c) now traces first uses of Vulkan functions after validating the table and index. The [thunk generator](../../dlls/winevulkan/make_vulkan) records completion after conversion cleanup and cache synchronization. Compare entered, returned and completed across consecutive samples of a given operation. A single gap can be normal work in progress. [Service samples](../../horizon-wine/source/diagnostics/crash_recorder.c) carry the saved x86 EIP and ESP and Windows thread ID when available. They describe the saved transition state. Only a fault record can identify the faulting instruction.

### Verification

The 107-check host batch passed, including 10,220 Wine synchronization checks per sanitizer run. Additional loader, popup, thread, bridge, socket, Mono, completion and registry checks passed. The Switch 2 build links OunceVK. The separate Mesa Switch host import test needs an absent mesa-switch tree. The Wine WoW64 import, mapping, fragmentation and cleanup tests passed. The source audit matched all 45 server C files against Wine 11.18 and confirmed the selected generated includes. A fresh extraction reproduced the 51,590-function symbol index byte for byte.

FTP readback verified wine-nx-runtime.nro (39,003,962 bytes, SHA-256 2f46808dd255857501ecb8a50675b82ede98db6247b0d55ab0d9132f660d0a72) and hot50.bin (2,278,141 bytes, SHA-256 3aac9f7f7bf1646a846f90445b566f69305dcf30fe33464776e54f15effce9e4). Both FEX DLLs matched and stayed in place. No backups were created on the card. Both games still need a run on 2689.

## Build 2690 · Suspended thread state and native fault recording

### Device evidence from 2689

Both launches used build 2689. The framebuffer initialization failures seen on 2688 disappeared. Both logs still stop without a terminal exception.

- Katana ZERO at 20:43:15 entered the main loop, initialized four audio groups and received Steam stats. Worker 60 exited with status 0xffffffff at 6,430 ms. Presentation continued through 16 completed frames. At 6,475 ms one submit and one semaphore wait were in progress. The two sampled gaps between vkWaitSemaphores returning and cleanup completing closed within 27 ms.
- Celeste at 20:43:37 finished loading in 40,457 ms on its clock. On the recorder clock, worker 60 exited with status zero at 48,346 ms. Worker 100 started at 48,697 ms. A failed fixed reservation at 0x1bb30000 was followed by a successful 64 KiB allocation at 0x1b1e0000. At 49,025 ms the recorder had observed 969 completed presents and 2,971 completed submissions. All 48 sampled semaphore cleanup gaps closed within 44 ms.

These are intervals between observations. Neither trace shows a persistent cleanup stall or a reported Vulkan failure. The timing of worker activity motivated the context review. Neither trace identifies the faulting instruction.

### Changes

The [Horizon server](../../dlls/ntdll/unix/horizon.c) previously returned a single matching machine record and merged every matching input independently. It could omit native execution state from an x86 query, overwrite unrelated state on a paired update and accept half a mismatched pair. The [context generator](../../horizon-wine/tools/wine_server_context.py) builds Wine 11.18's copy_context and the register selection portions of both [server handlers](../../server/thread.c) directly from source. Thread lookup, cooperative suspension and reply transport remain local. The adapter preserves the ARM64 FP and LR split between control flags and integer storage. The [Unix converter](../../dlls/ntdll/unix/thread.c) identifies ordinary wait snapshots as system calls and consumes native execution state before restoring the x86 registers.

When the recorder is active, [native.log](../../horizon-wine/source/diagnostics/native_report.c) in the session directory records the build and image base. The first native exception and first wrapped termination call each have a separate slot. A dedicated thread uses a cloned filesystem session and flushes each record independently of crash-stacks.log. The first exception can be recoverable. A header alone means no event was persisted. An abrupt system stop can still prevent recording.

### Verification

The 107-check host batch passed with 10,220 Wine synchronization checks per sanitizer run. The [suspension fixture](../../horizon-wine/tests/check_horizon_suspend.py) exercised mixed ARM64/i386 replies through ntdll's converter, rejected mismatched pairs and short buffers, and checked register preservation. The [writer fixture](../../horizon-wine/tests/check_native_report.py) exercised isolated writes, duplicate suppression, shutdown and seven startup failures. Additional loader, Vulkan, Mono, worker, socket, completion and registry checks passed. The audit verified all five generated includes and all 45 Wine server C files. A separate extraction reproduced the 51,605-function index.

FTP readback verified wine-nx-runtime.nro (39,008,058 bytes, SHA-256 1f78b1fbf4ba05051362d21e2851ce95cf2828a29a02c029b3331b77505b5dac) and hot50.bin (2,278,551 bytes, SHA-256 3746211ee879250c143909fdb7db81d1bd1ca3a7cbce9b720ceeb01145709af0). The installed FEX libraries matched and were left in place. No backups were created on the card. Both games and the native report still need hardware verification.

## Build 2691 · Startup regression in the Switch 2 recorder

### Evidence from 2690

Katana ZERO at 21:05:17 and Celeste at 21:05:26 both stopped before the executable mapping checkpoint. Katana ZERO's session lasted zero recorded seconds. Both new native.log files were empty. The shared crash-stacks.log was byte-identical to the previous Celeste capture from 2689, so its worker and GPU events belong to that earlier run.

In the 2690 ELF the new [report writer](../../horizon-wine/source/diagnostics/native_report.c) called eventCreate immediately after opening the file and before the first header write. The linked implementation invoked svcCreateEvent (0x45). The installed libounce headers mark both eventCreate and eventFire as privileged. This explains the failure window, though the console supplied no faulting PC. The earlier host fixture modeled event creation as an ordinary call that could return an error. It missed the possibility of the process stopping inside that call.

### Change and checks

The recorder now uses the same address arbitration primitives as [Horizon Wine waits](../../dlls/ntdll/unix/horizon.c). An atomic wake flag survives a notification before the writer starts waiting. The writer checks both record slots on every wake and drains them once more at shutdown. The existing heartbeat starts before optional native recording. The Wine context changes from 2690 remain in place.

The [recorder test](../../horizon-wine/tests/check_native_report.py) covers delayed writer startup, coalesced notifications, first-event preservation, cleanup and seven setup failures. With the devkitA64 tools on PATH, run `python3 horizon-wine/tests/check_native_report.py horizon-wine/build-switch2/wine-nx-runtime.elf` to check the linked runtime too. This check rejected the 2690 recorder object and passed on 2691. The 107-check host batch passed, including 10,220 Wine synchronization checks per sanitizer run. A second extraction reproduced the 51,603-function index byte for byte.

FTP readback verified wine-nx-runtime.nro (39,008,058 bytes, SHA-256 1c852e677312475e8982946963ce4d72f1531116f23561264b2f9a4787fc5142) and hot50.bin (2,278,505 bytes, SHA-256 3d1b86fc3346c23993460d473875246eeea4253509758abc19463b8b6eacd530). Both FEX DLLs were unchanged. No backups were created on the card. Check for `[HEN] native report ready`, the executable mapping checkpoint and a fresh stack log on the next launch. Both original in-game failures remain open.

## Build 2692 · Thread exit, Wine hooks and native report coverage

### Evidence from 2691

The three reports reached the native recorder. Each native.log contains just the 56-byte build, image base and tick header. The startup thread wrote that header. None contains a fault PC or a wrapped termination call. The game logs reached the first presentation again after the 2690 startup regression.

| Run | Last observed progress |
| --- | --- |
| Celeste at 21:14:57 | Loading finished in 41,170 ms. Worker 100 successfully committed 64 KiB at 0x23fe0000. By 49,864 ms, 997 presents and 3,053 submits had completed and the next image had been acquired. |
| Noita at 21:44:51 | The OpenGL driver declined the pinned page with 0x502. The text service failed to register its thread focus hook. The graphics startup check then recorded a successful presentation. Two workers exited normally and a later allocation on thread 108 succeeded. The last wait record was at 5,830 ms. |
| Katana ZERO at 21:45:17 | 13 presents completed. Worker 60 reached pthread exit with status 0xffffffff at 6,513 ms. Other threads were still returning from calls just afterwards. The live crash-stacks.log covers this run. |

The two Vulkan tails each had a semaphore wait in flight, with no reported Vulkan failure. The waits were only 4 and 8 ms old at the final samples. A running wait, a worker exit or the last compilation address alone cannot identify the cause of the system close.

### Changes

- [Worker exit](../../dlls/ntdll/unix/thread.c) now removes the TEB from live TLS walks and native stack queries before publishing the worker to its successor. Previously, a dead worker could remain visible until the next thread exited. Native stack ownership stays with the SDK. Guest storage still requires a successful join before retirement.
- [Wine's win32u hook client](../../dlls/win32u/hook.c) matches 11.18 again. Its keyboard and mouse callbacks now use the same path as focus hooks. The [build](../../horizon-wine/tools/wine_server_hook.py) compiles the full body of [server/hook.c](../../server/hook.c) with a [queue adapter](../../dlls/ntdll/unix/horizon_hooks.c). Horizon owns queue lifetime, user handles and shared counters. The adapter admits same-thread, in-context hooks. Global, cross-thread and WinEvent hooks remain unsupported.
- The [native writer](../../horizon-wine/source/diagnostics/native_report.c) now flushes its own writer-ready line and up to 256 worker checkpoints, including WoW64 initialization status, join progress and entry to pthread exit. Worker producers copy their messages into bounded storage and do no file I/O for this report. Fault and termination slots remain independent. A system close can still interrupt a pending write.

### Verification

The 107-check host batch passed with 10,220 Wine synchronization checks per sanitizer run. The [hook server test](../../horizon-wine/tests/check_horizon_hooks.py) exercised nested focus chains, handle lifetime, queue isolation and teardown. The [client test](../../horizon-wine/tests/check_input_hooks.py) exercised the Wine input client against the adapter, including removal and replacement during callbacks and 32 registrations. The native recorder test covered a delayed writer and exhaustion of the worker slots. Additional WoW64, Mono, Vulkan mapping, loopback socket, completion and registry checks passed.

The source and build audit verified six generated includes and 18 linked entry points. A second extraction reproduced all 51,615 symbol entries byte for byte. FTP readback verified both updated files under `/switch/wine`. The two FEX DLLs matched and stayed in place. The upload created no backups. The crash outcome for all three games still needs a device run.

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| wine-nx-runtime.nro | 39,012,154 | `a31b28717d4f374ad3756360d427fc302eb787ccc1d4d170788b4c33deebfb49` |
| hot50.bin | 2,278,894 | `53666f460f9e2b57120c5eb5a8cc7d1e03fd04c5895864bb1d443134101eaaf0` |

## Baseline at build 2656

CorkDeck is an [Autorun fork](../../FORK.md). I compared the working tree at build 2656 with [Wine 11.18](https://github.com/wine-mirror/wine/tree/wine-11.18) using Git blob IDs and inspected the Ninja commands for `wine-nx-runtime.nro`.

| Observation | Consequence |
| --- | --- |
| All 45 C files immediately under `server/` match upstream. Zero appear as direct C inputs in the Switch 2 build. | Updating those files alone won't change the Switch wait path. The [CMake target](../../horizon-wine/CMakeLists.txt) called `wine-server-real` builds Wine's [client transport](../../dlls/ntdll/unix/server.c). [horizon.c](../../dlls/ntdll/unix/horizon.c) handles requests in process. |
| 50 of 59 files in the [comparison](wine-11.18-reuse.tsv) match, including selected RPC, managed loader and test sources. | This is a targeted sample including those 45 files. It cannot estimate the fraction of all Wine code that differs. Identical RPC sources can still run differently on a different wait implementation. |
| All 186 decimal Horizon request aliases match their generated names and ordinals. | Remove that duplicate bookkeeping. Matching numbers alone say nothing about payload layout, implementation coverage or return values. |
| Wine [protocol 962](https://github.com/wine-mirror/wine/blob/wine-11.18/include/wine/server_protocol.h) has 308 requests. Local [protocol 963](../../server/protocol.def) adds `directory_file_entry` and appends `query_directory_file` at 308. | The local definition also matches [Autorun's](https://github.com/autorunhq/autorun/blob/main/server/protocol.def) at review time. Preserve this extension when regenerating headers. |

Reproduce from the repository root with `python3 docs/research/check_wine_reuse.py --build horizon-wine/build-switch2`. Omit `--build` for the offline source-only comparison. The [checker](check_wine_reuse.py) reports source drift and checks enum order, numeric aliases, direct inputs and production dependencies on all six generated includes. It cannot prove which paths ran on hardware.

## Which projects to borrow from

| Source | What to take | What remains platform work |
| --- | --- | --- |
| [Autorun](https://github.com/autorunhq/autorun) | Closest source of compatible Horizon changes. Compare specific changes in [service startup](https://github.com/autorunhq/autorun/blob/main/dlls/sechost/service.c) and [queued launches](https://github.com/autorunhq/autorun/blob/main/horizon-wine/source/runtime.c) against regressions before importing. | Preserve tested Switch 2 changes around FEX, RPC workers and exit. Recover the actual fork baseline before attempting a broad merge. |
| [Valve Proton components](https://github.com/ValveSoftware/Proton/blob/proton_11.0/.gitmodules) and [launcher](https://github.com/ValveSoftware/Proton/blob/proton_11.0/proton) | Pin a tested set of Wine, CPU modules and graphics DLLs. Adopt versioned prefix migrations, tracked runtime files and application profiles. | Translate the launch policy into CorkDeck's native planner. Use a shared read-only base with small per-game deltas to conserve SD space. |
| [Hangover](https://github.com/AndreRH/hangover) and [FEX](https://github.com/FEX-Emu/FEX) | Use their ARM64EC and WoW64 boundaries to keep native Wine work out of translated game code. Follow the existing [pinned FEX build](../../horizon-wine/build-kaihen-fex.sh) and [contract tests](../../horizon-wine/tests/check_fex_contract.py). | Retain kaiHEN JIT mappings, cache maintenance, exception delivery, low memory windows and thread integration. Test matching NRO, WoW64 and FEX modules together per [guest image requirements](../../horizon-wine/tests/guest_image.md). |
| [DXVK](https://github.com/doitsujin/dxvk) and [vkd3d-proton](https://github.com/HansKristian-Work/vkd3d-proton) | Keep D3D translation upstream. Pin and test compatible versions independently of the shell. | Own Vulkan surface creation, presentation and capability reporting. Require a presented frame as well as a successful device creation. |
| [GameNative](https://github.com/utkarshdalal/GameNative) and [Winlator](https://github.com/brunodev85/winlator) | Closest mobile launcher patterns. GameNative separates [download dependencies](https://github.com/utkarshdalal/GameNative/blob/master/app/build.gradle.kts), [Steam lifecycle](https://github.com/utkarshdalal/GameNative/blob/master/app/src/main/java/app/gamenative/SteamBootstrap.kt) and [asset staging](https://github.com/utkarshdalal/GameNative/blob/master/app/src/main/java/app/gamenative/utils/launchdependencies/BionicSteamAssetsDependency.kt). | Android services and Bionic binaries require a different host. Its [notices](https://github.com/utkarshdalal/GameNative/blob/master/THIRD_PARTY_NOTICES) identify proprietary bootstrap pieces. Reuse the lifecycle design. |

### Two separate jobs for Steam

**Library and installation.** Use [SteamKit2](https://github.com/SteamRE/SteamKit) and [DepotDownloader's selection logic](https://github.com/SteamRE/DepotDownloader/blob/master/DepotDownloader/ContentDownloader.cs) on a development host to produce expected results for public, sanitized app metadata. Compare depot IDs, source AppIDs, languages, architectures and manifests with [steam_app.c](../../horizon-wine/source/steam/steam_app.c). Include shared depots, x86-only games, mixed x86/x64 depots, language changes and optional DLC. Check the current x64 preference against those results before changing it. Keep the SD install journal and resume path.

A native candidate worth a small build experiment is [libsteamdepot](https://github.com/doctashay/libsteamdepot). It offers C++17 behind a C ABI, but describes partial SteamKit coverage and its [build](https://github.com/doctashay/libsteamdepot/blob/master/CMakeLists.txt) adds OpenSSL, curl and several compression libraries. First compare feature coverage, incremental NRO size, memory, cancellation and interrupted installs. Keep SteamKit as the reference until a native candidate wins those checks.

**In-game Steamworks.** A completed download or successful login cannot establish that the game's Steam API works. Proton's [Windows-facing code](https://github.com/ValveSoftware/Proton/blob/proton_11.0/lsteamclient/steamclient_main.c) delegates into a [Unix backend](https://github.com/ValveSoftware/Proton/blob/proton_11.0/lsteamclient/unixlib.cpp) that loads Linux Steam client libraries. Horizon lacks that backend. Give CorkDeck's [engine startup](../../horizon-wine/assets/steamworks/source/corkdeck-engine-start.c) explicit states for assets present, client initialized, signed in, game services ready, failed and closed. Replace fixed settling delays where a real readiness signal exists. Record the last completed state and enforce a bounded timeout. Report an unavailable provider honestly. Games without a client requirement should remain launchable offline.

## Stop discovering dependencies one crash at a time

Valve documents [Common Redistributables](https://partner.steamgames.com/doc/features/common_redist) as developer-selected prerequisites and [install scripts](https://partner.steamgames.com/doc/sdk/installscripts) as first-run operations with completion checks. A game download can succeed while the prefix still lacks components.

1. Combine selected Steam prerequisites, recognized install-script operations, PE imports, adjacent DLLs and managed metadata into one plan for both Install and Play. Extend the existing [bounded script reader](../../horizon-wine/source/steam/steam_install_script.h) and [prerequisite inspector](../../horizon-wine/source/steam/steam_prerequisites.h). Preserve unknown results and distinguish optional dependencies from missing required ones.
2. Use [Winetricks](https://github.com/Winetricks/winetricks/blob/master/src/winetricks) for recipe research. Build a small catalog offline containing component, version, architecture, provenance, detection criteria, expected files and verification steps. Map recognized installer requests to typed operations. Keep arbitrary VDF commands, Python and shell scripts out of the console runtime.
3. Cache verified payloads once. Record successful application per AppID, architecture, prefix generation and package version only after checking the relevant DLL or registry state. Recheck on repair. Preserve bundled DLL precedence, saves and settings. Test interrupted installation, a second offline launch with zero downloads, a missing cached file, insufficient space and a runtime upgrade.
4. Start with the existing Mono and VC14 paths. Add legacy VC, DirectX helpers or XNA only with a reproducible test and a supported source. Require a redistribution review per component, including binaries separate from launcher code. Follow [Proton's component notices](https://github.com/ValveSoftware/Proton/blob/proton_11.0/LICENSE) and CorkDeck's [fork licensing notes](../../FORK.md) when tracking imports.

Celeste already reached D3D11 creation in the 2655 trace. That trace gives no reason to force another package. The [DiRT 2 rule for AppID 12840](https://github.com/Open-Wine-Components/umu-protonfixes/blob/master/gamefixes-steam/12840.py) concerns Games for Windows Live. It does not explain the observed Launch Analysis shutdown timeout or establish why activation failed.

## Original implementation sequence at build 2656

1. **Remove duplicate protocol definitions.** Isolate the directory extension as a small patch and regenerate with [make_requests](../../tools/make_requests). Use generated request constants and structures in small batches following [horizon_query_server.h](../../dlls/ntdll/unix/horizon_query_server.h). Add compile-time size and offset checks for the narrow standalone test fixtures. Require a clean regeneration, matching request order, passing host tests and a directory enumeration smoke test.
2. **Use Wine as the behavioral reference.** Build small PE32 and PE64 test programs from the relevant cases in [ntdll sync](../../dlls/ntdll/tests/sync.c), [kernel32 sync](../../dlls/kernel32/tests/sync.c) and [process tests](../../dlls/kernel32/tests/process.c). Run identical binaries under reference Wine 11.18 on Linux and on Switch. Compare return status, event state, wake counts, worker termination and bounded completion. Normalize IDs and timings. Separate tests that require concurrent child processes from single-process cases.
3. **Prove one upstream server path behind a build flag.** Start with unnamed manual-reset and auto-reset events. [Wine event handling](https://github.com/wine-mirror/wine/blob/wine-11.18/server/event.c) depends on object, handle and [thread wait code](https://github.com/wine-mirror/wine/blob/wine-11.18/server/thread.c). Keep a single owner of handle lifetime and waiter transitions. Test signal-before-wait, multiple waiters, timeout, cancellation, exit during wait and repeated launches. Expand only if equivalence holds and the local patch and resource costs shrink. If the experiment pulls in most of Unix process management, retain the Horizon implementation and keep the differential tests.
4. **Gate the next update on real games.** Launch Celeste twice through the first presented frame, then close and reopen it. Check DiRT 2's queued analysis runs once and returns without the eight-second forced exit. Repeat in reverse order to check isolation. Record resident memory, thread counts, launch time and SD bytes written. Report activation separately from clean process exit.

The comparison and build inspection are complete. The Linux reference runs, library port, server experiment and console acceptance tests above are proposed work. No third-party sources were imported into build 2656 as part of this review.

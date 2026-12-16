# Wine server compatibility checks

Build 2662 uses [Wine 11.18 server code](../tools/wine_server_core.py) for reference counting, handle allocation, enumeration and recycling, close protection, queue registration, wait satisfaction and wakeup, events, mutexes and semaphores. The generator extracts definitions from the checked-out server sources and gives functions internal linkage. The Switch runtime and standalone probe compile the same includes. Dispatch uses the generated request enum. The directory, synchronization and handle handlers use Wine wire layouts.

The [host adapter](../../dlls/ntdll/unix/horizon_wine_server.h) runs under the in-process server lock. A guest thread has one Wine identity across pipe and direct calls. Its list of owned mutexes survives handle reuse. Closing the final handle cannot suppress abandonment on thread exit. [Handle metadata](../../dlls/ntdll/unix/horizon_wine_handles.h) preserves enumeration, access reporting and reserved low handles. The [wait adapter](../../dlls/ntdll/unix/horizon_wine_wait.h) connects Wine to native condition variables, timers and completion ports. Horizon still manages names, the single guest process, APCs, suspension, deadlines, immediate checks and polling for unsupported sources.

## Run on a development host

The [source comparison and request map](../../docs/research/CORKDECK_UPSTREAM_REUSE_20261221.md#scope-of-the-source-audit) describe the production paths through 2687. After a Switch 2 build, run `python3 docs/research/check_wine_reuse.py --build horizon-wine/build-switch2` to verify the generated server code and the linked loader and Winsock entry points.

Run these checks individually when changing mappings, atoms or shared layouts.

- `python3 horizon-wine/tests/check_horizon_image_info.py` compiles the generated Wine PE reader. Set `WINE_NX_PE32_SAMPLES` to a colon-separated list of local PE32 images and `WINE_NX_IMAGE_INFO_EXE` to a local ARM64X ntdll to exercise real files alongside synthetic fixtures.
- `python3 horizon-wine/tests/check_horizon_links_atoms.py` runs the Wine atom module against Horizon's class and property paths. It covers the reserved atom, standard names, case folding, duplicate classes, references, property replacement and full-width lookups.
- `python3 horizon-wine/tests/check_wine_protocol.py` checks the generated protocol and rejects duplicate local definitions of Wine request and reply structures.

From the repository root, run `sh horizon-wine/check-horizon-threads.sh`. This includes the following checks.

- [Protocol regeneration](check_wine_protocol.py) works in a temporary directory. Removing the [directory extension](../patches/wine-11.18-directory.patch) must recover the Wine 11.18 protocol blob. Reapplying it and running Wine's generator must reproduce all three checked-in headers. When updating Wine, review the new baseline, extension and request table together.
- [Directory cursor](check_directory_cursor.py) exercises the handler with 512 files, restart, short buffers and cleanup.
- [Direct synchronization](check_horizon_fast_sync.py) compiles the production event, signal, wait, dispatch and queue functions. Its [host adapter](wine_sync_host.h) runs the selected Wine cases through production handle allocation and lookup. Separate stress tests use fixed slots for synthetic payloads and exercise real table entries through reuse, wakeup, abandonment and final destruction.
- [Thread handles](check_horizon_thread_handles.py) exercises selected Wine kernel32 DuplicateHandle assertions. [Close and deletion](check_delete_on_close.py) stresses Wine table growth, shrinkage, protected handles and final-close side effects. Run `python3 horizon-wine/tests/check_horizon_async_sockets.py` separately with loopback sockets available.
- [Selected Wine cases](wine_sync_cases.py) come directly from the checked-out sources. The unnamed part of ntdll's `test_event` covers previous state, query, reset and pulse. The event part of kernel32's `test_signalandwait` exercises 10,000 repeated self-signals. The first part of `test_WaitForMultipleObjects` covers the maximum wait set and index ordering. CorkDeck adds closed trailing handles for both wait modes and checks that a failed wait preserves an earlier signal. The host fixture also checks that a pending APC survives a failed wait.

Wine's test_WaitForSingleObject checks all four low-bit combinations on invalid, signaled and unsignaled handles. The tests also cover semaphore counts and ntdll's mutant queries, recursive releases, abandoned state and acquisition. The host builds the real Unix NtQueryMutant and NtReleaseMutant client conversions with a local transport. The Windows probes use the guest ntdll and a real worker thread.

The original regression returned a ready index for wait-any, or a timeout for wait-all, before resolving a bad trailing handle. The server now checks every target while identifying polling sources, before APC delivery and signal consumption. This same preparation runs on both direct and pipe requests.

After building the NRO, run `python3 docs/research/check_wine_reuse.py --build horizon-wine/build-switch2`. It regenerates both includes in memory, compares the results byte for byte and checks Ninja's production Horizon dependencies.

On Switch 2 with FEX enabled, the `wine-nx-runtime.nro` Ninja target also builds `hot50.bin` from the linked ELF. Deploy both files together to `/switch/wine/` so the profiler sees matching native addresses. To collect thread samples, select Extended diagnostics and enable Sampling profiler. Observation keeps the sampler off even with symbols installed. Run `sh horizon-wine/tests/check-app-host.sh` to check the settings, sampler startup and JIT index.

## Run through the guest ABI

Build the two Windows console probes with `python3 horizon-wine/tests/wine_sync_cases.py /tmp/corkdeck-wine-tests`. Use `--bin` for a different llvm-mingw bin directory. The generated executables stay outside the production package.

Run each identical executable on the reference Wine 11.18 host and in CorkDeck as a Windows program. Compare the process exit code and the `wine-sync` line in standard output. The Windows builds also test a worker thread's running state, bounded termination and exit code. Expect zero failures and exit code zero. Compare like architectures and builds. Child process creation and exit remain separate work because the Switch launcher queues successive processes.

For game acceptance, record Celeste's first presented frame and clean relaunch, then verify DiRT 2's queued analysis runs once and exits without the shutdown watchdog. These require console runs. The host suite cannot establish a game's launch result.

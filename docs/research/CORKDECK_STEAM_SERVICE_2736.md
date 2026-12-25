# Running Steam Client Service alongside a Wine game on Switch 2

## What the device established

The Sekiro report from 2026-12-24 23:19:20 on build 2735 ends with Steam
application load error `S:0000065432`, exit code `0x53` and zero frames.
Both TokenGroups reads succeeded after the buffer sizing calls. Steam signed
in and its content log lists the game as fully installed and running.
The embedded Wine service manager loaded an empty database. Four opens of
Steam Client Service returned 1060. Ten attempts to open or create
`service_log.txt` reported a missing parent directory. Only the final
`logs` component was identified. These events establish a missing service.
They do not establish which requirement caused Steam to reject the launch.

## Package and process boundaries

The pinned Windows client ZIP contains both x86 service binaries and their
two version manifests. Build 2736 stages these original files in the
[Steam client bin directory](https://help.steampowered.com/en/faqs/view/22C0-03D0-AE4B-04E8)
when the client package is fetched. It preserves conflicting files and
avoids an extra download for existing clients. The runtime verifies the
package separately from the service's running state. No service is registered
by staging these files.

* `wine_nx_start_scm` in `programs/services/services.c` hosts Wine's RPC
  service manager inside the game. With `WINE_NX_EMBED_SCM`,
  `svcctl_StartServiceW` in `programs/services/rpc.c` returns
  `ERROR_NOT_SUPPORTED` even for a registered, enabled service.
* Upstream Wine's `service_start` path needs a real child process, control
  pipe and process lifetime monitoring. The Switch backend in
  `dlls/ntdll/unix/horizon.c` lacks the Wine server new-process request.
  `NtCreateUserProcess` can offer a launch to the foreground handoff queue.
  It runs the next program after exit. Build 2736 rejects that route for
  the packaged service because the parent needs live process handles.
* The embedded client and game currently share a process. Even a working
  service would leave that separate compatibility question open.
  [Steamworks describes the normal client launch](https://partner.steamgames.com/doc/sdk/api#SteamAPI_RestartAppIfNecessary).
  [DroidDeck's ARM64 client](https://github.com/Droid-Deck/DroidDeck/blob/31e606c5cee309c6af4b4dcb619921e711a7c181/docs/development/arm64-steam-client.md)
  runs on Linux. Its launch script uses a separate wineserver and child
  processes. Copying its scripts would still require those host facilities.

## Implementation and validation order

1. Establish whether the Switch application environment can host a second
   isolated Wine process with IPC to the first. A thread in the game's
   address space shares its PEB, loader state and virtual mappings. If
   independent host processes are unavailable, guest address-space isolation
   and per-process Wine state are prerequisites.
2. Connect both processes to a shared Wine server. Test a benign x86 child
   of an x64 parent with independent process IDs, a named pipe round trip,
   handle waits, child exit and parent cancellation. Keep launcher handoff
   separate from concurrent creation.
3. Use Wine's existing service startup and control path once those tests
   pass. Run a small test service through registration, start, status,
   stop, failure and cleanup, including repeated launches and a child crash.
4. Run Valve's own service installation and verify the SCM entry, dispatcher
   connection, service status and clean shutdown. Compare the same game
   with and without the service, holding the client and depot versions
   constant. Record the Steam result and first frame separately.

The offline package test accepts the path of a locally obtained pinned
archive as its optional argument. It checks all four extracted SHA-256
digests without executing Valve code.

```sh
python3 horizon-wine/tests/check_steam_service_files.py /path/to/valve.zip
```

## Build 2737 progress

The 2736 report from 2026-12-25 00:19:30 confirms that the package verified.
Both TokenGroups reads succeeded. The same four service opens returned
1060 and the game exited with the same Steam alert after 31 seconds.

The embedded server can now keep multiple handle tables under the same
object lock. The generator takes the handle table allocation, destruction,
copy, inheritance and process close routines directly from Wine's
`server/handle.c`. The Horizon adapter translates reserved handle values,
keeps per-process access metadata and publishes a child only after the
copy succeeds. The parent and child can use identical handle numbers for
different objects. System handle enumeration walks each owner's table.

Run `python3 horizon-wine/tests/check_horizon_fast_sync.py` for the
cross-process test. A native child started with `posix_spawn` sends Wine
event and wait frames over a socket pair. The parent binds that endpoint
to the child's server identity and runs the normal synchronization
dispatcher. The test rejects a private handle, exchanges 128 pairs of
signals, checks independent handle reuse, and closes the tables. The
transport and the native child are host test code only.

The Switch runtime logs `[WINE PROCESS]` during Steam engine setup. Its
isolation check uses temporary tables under the object lock and tears
them down before guest requests can observe them. The three loader hints
come from libnx's `envIsSyscallHinted`. They cannot establish that the
application can allocate, populate or execute an isolated child image.

The Switch still runs one guest. Before exposing child creation to Wine,
establish an isolated execution backend, bind its IPC endpoints to server
contexts, and implement live process handles and termination. Audit
per-process state outside the handle tables, particularly file descriptor
caches, pending I/O, registry notifications, desktop state and virtual
memory. Exercise a separate x86 guest and named pipe before enabling SCM
service startup. A successful table check alone cannot justify enabling it.

## Build 2738 progress

The 2737 report from 2026-12-25 00:54:47 showed a successful handle
isolation check. The loader advertised none of create, start or terminate
process. Treat a second native process as unavailable in this launch
environment. The service files verified, all four service opens returned
1060, and Steam displayed the same alert before the first frame.

Build 2738 gives each process one shared, waitable identity. The running
process retains it while clients open, duplicate and close handles. On
exit, the server closes the child table, records the exit code and time,
then wakes Wine waiters. An observer can still query the exit code until
the final handle closes. PID reuse cannot redirect the retained identity.

The server now handles `get_process_info`. The generator takes the fixed
reply assignments from Wine's `server/process.c`. Switch 2 uses the Wine
client request for basic process information. The local pseudo handle
retains a PEB fallback during early loader startup. The root process has no
Windows parent. A child reports its own parent ID. The server rejects
foreign handles on operations that use the local address space.

The native host test waits for a separate client to exit, propagates its
status to the server, and checks both queued and repeated waits. The
Switch probe checks retained exit status with temporary server objects.
It does not execute a second Windows program.

The next backend milestone is isolated guest addressing for an x86 helper
under the same native application. Validate identical guest addresses
backed by separate memory, independent loader state, and a named-pipe
round trip before connecting this to Wine process creation. Keep service
startup disabled until an actual guest can remain alive alongside its
parent.

## Build 2739

On the latest FTP read the launcher had run build 2738. The newest saved
Sekiro report was still the 2737 session at 00:54:47 on December 25.
The report and game log matched the earlier copies byte for byte. There
was no new 2738 game result to compare.

### Wine IPC

Wine creates its service control channel in `programs/services/services.c`
with `PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED`, byte mode, one instance
and 256-byte buffers. The old server rejected this combination before
it could listen. Both duplex byte and message pipes now support overlapped
listen, read, cancellation and peer closure. A stream read returns the data
currently available. RPC message reads retain the remaining message length.
The connection attribute handler is generated from `server/named_pipe.c`.
The ring buffer adapter for peek follows Wine's state, length and overflow
rules without consuming data.

An operation belongs to the initiating process. The socket poller switches
to the owner's handle table. A connecting client wakes listeners using
the endpoint that queued the operation. Matching a numeric handle in the
client table was incorrect. Stale callbacks stay within their originating
process, including when a guest pointer or handle is reused in another
process. On teardown any remaining async results are released before
the PID can be reused. A live peer can be opened by PID for query and
wait. Local-only address space operations remain restricted.

Steam's working directory can be a mounted game's executable directory.
The launcher prepares a relative logs directory there after validating the
install and launch path. It removes only an empty directory it created.
The 2737 report did not identify which parent preceded the logs component.

### PE32 staging and remaining execution boundary

The source-derived Wine image reader now accepts an explicit private x86
destination without changing the foreground guest machine. The bootstrap
loader copies headers and sections to separate zero-filled backing storage
at guest RVAs and tracks guest page permissions. It allocates a private
stack, PEB32 and TEB32. This path accepts ordinary page-aligned programs
at their preferred base, limits image size to 64 MiB and stack size to
16 MiB, and rejects unsupported writable shared sections. No memory
allocated by this path becomes executable on the host.

Set `WINE_NX_PE32_HELPER` to a verified 32-bit Windows program when running
`horizon-wine/tests/check_horizon_image_info.py`. The two-space host
test passed with the original SteamService.exe from the pinned package.
It also checks that a failed replacement leaves the prior image intact.
The Switch launch probe logs the image and thread layout status and
releases the temporary process before gameplay. Status zero means the
image was staged. The probe never starts the service.

Running a service still requires a CPU backend that translates all x86
memory accesses through the guest address space, including code fetch,
native calls, callbacks and nested pointers. FEX's single-main-image alias
does not cover this. Each live guest also needs Wine loader initialization,
imports, TLS, a thread dispatcher, and server connections bound throughout
their lifetime. The embedded SCM still returns ERROR_NOT_SUPPORTED for
start. Keep the existing service installation and start gates until a
real child executes and passes the control-pipe and exit tests. Whether
the Steam alert depends on that service still requires a device test.

### Reproduction checks

* `check_horizon_duplex.py` extracts Wine's process_send_command and
  process_send_control functions plus the svcctl wire layout. It exchanges
  128 start and stop messages with a test thread over Horizon's real byte
  rings. Its Win32 read and write wrappers complete synchronously.
* `check_horizon_async_sockets.py` exercises the deferred reads separately.
  It creates two server tables with identical handles and user addresses,
  queues both listeners and checks selective cancellation, poller table
  switching, callback ownership and process cleanup.
* The deployment matched all 20 inventory entries. Only hot50.bin and
  wine-nx-runtime.nro changed. The NRO read back with SHA-256
  `3e761fe6c1458a392a38225811dd5b01b102041c5320f7e3885caa4cd0d91fe4`.
  No build 2739 game session had been recorded at verification time.

## Build 2740 and the December 25 crash at 11:41:22

The unfinished build 2739 session passed both the server probe and private
PE32 staging on the Switch. The client reported six missing service lookups
and warned that its own process ID was the game ID. No Windows service had
started. No Steam error dialog or first present was saved.

At 20,264 ms the game worker entered NtWaitForSingleObject after NtContinue.
The initial thread subsequently opened and read a file, completed a wait
and published another FEX translation. Other threads were still active at
20,287 ms. The native report has no fault or terminal event. The matching
worker sequence in an earlier crash makes this interval useful for testing.
Neither an unfinished wait nor a code publication identifies a fault PC.

Build 2740 moves queued waits from the direct caller's stack to native
storage owned by the Wine thread. The condition variable, queue links,
request and identity used for wakeups stay valid until unqueue. The
storage is reused, then released when the thread object is destroyed.
Immediate waits still avoid allocation. Wine's wait_on, check_wait and
end_wait continue to handle registration, satisfaction and removal.

For the first direct single-object waits by a translated program worker,
the native log records the object kind and ID. The first such queued wait
opens a 500 ms window for up to 32 additional syscall pairs and 24 code
publication samples from the launch thread. Sampling stops at the first
present. Compare the next session's queue records, wait returns, launch
thread results and any native fault separately. This mitigation has host
test coverage and still needs an on-console game run.

## Build 2741 and the December 25 crash at 12:00:31

On build 2740 the translated worker (tid 140) queued on auto-reset event
0x338c at 20,587 ms in native.log. Its return was not recorded. The launch
thread continued through NtCreateFile, NtQueryInformationFile (80000005)
and NtQueryVolumeInformationFile (success). This pair fits Wine's
GetFileInformationByHandle, which accepts STATUS_BUFFER_OVERFLOW when
querying FileAllInformation. No fault PC, terminal event or frame was
saved. The service lookup still failed six times and the client still
reported the game sharing its PID.

The Switch 2 direct SD read path used the numeric address to decide if
a buffer could be handed to the filesystem. High Windows allocations can
also span distinct backing mappings. Use the existing native staging reader
for direct transfers at every address and reuse the small cache buffer on
bypass. The mock card caught the old reader passing a guest address above
4 GiB directly. The new reader passed the same test, including a partial
final chunk, cursor and guard checks. This establishes a host-side change
in buffer handling. The interrupted run did not record the destination
of a failing read.

During the launch window, native.log now retains bounded translation and
syscall samples independently of crash-stacks.log. For the file and volume
queries, the high 32 bits hold the class and the low 32 bits hold the
requested size. Read requests distinguish high and low buffers. Regular
file completions pack the actual status above the byte count, separately
from the dispatcher's syscall ID and return status for overlapped I/O.
No file names or data are copied to these records.

# Worker exit and WoW64 OpenGL in build 2694

## What the 2693 runs establish

All three sessions identified nx-amd64-fex-2693 and passed the FEX ABI 4 preflight. Preflight readback before the next deployment matched all eight hashes in the [2693 update](DROIDDECK_MIGRATION_2693.md). All 61 recorded WoW64 entries initialized successfully. None of the native reports contains a fatal register dump or a wrapped process exit. The reports do not identify the faulting instruction or prove that any specific emulator notification ran.

| Session on 21 December | Last observations |
|---|---|
| Noita at 22:35:32 | 25 initializations. The GL pinning probe reported 0x502. The game created additional FMOD workers afterward. Thread 108 initialized at 5,661 ms and calls continued to 5,707 ms. One archived snapshot belonged to 2692 and was excluded. |
| Katana ZERO at 22:35:54 | 13 initializations. Worker 60 reached pthread exit at 6,513 ms. At 6,540 ms the recorder had 14 completed presents and 45 completed submissions, both with zero failures. |
| Celeste at 22:36:15 | 23 initializations. Worker 60 returned STATUS_INVALID_PARAMETER from NtProtectVirtualMemory near exit at 49.73 s. Worker 100 initialized at 50,092 ms. Its 64 KiB allocation at 0x1bb30000 succeeded. The recorder reached 1,003 successful presents by 50,432 ms. |

The Celeste worker's protection failure matches a call in FEX ContextImpl::DestroyThread. That call operates on an interrupt page inside the thread state, which the Horizon runtime allocates from native malloc. Wine can only apply this protection to a known virtual view. The earlier capture lacks the requested address, so that association is provisional. The failed request was followed by successful work.

## Changes and verification

- The [FEX patch](../../horizon-wine/fex/kaihen-2612.1.patch) omits the redundant native heap protection change on Horizon. The self-exit path uses the current CPU state directly. A request to terminate a peer leaves its translator alive, since Horizon refuses remote termination. The old callback could suspend and delete the peer before the Wine server had accepted the request.
- A [retirement query](../../horizon-wine/source/fex_unix.c) unlinks the suspend pointer under the [server's object lock](../../dlls/ntdll/unix/horizon.c) before FEX frees the thread state. The server previously could dereference freed memory during a concurrent suspend or resume. The EC area remains owned by Wine. The WoW64 frontend owns its own area. Both CPU DLLs clear their thread references before destruction.
- [OpenGL](../../dlls/opengl32/unix_wgl.c) distinguishes buffer generation, binding and storage failures during the pin probe. A failed bind stops before the storage operation. If a larger pin fails after a successful probe, the temporary allocation is released and Wine uses the ordinary driver path. WoW64 copies preserve the mapped pointer's page offset. Explicit read/write flushes publish just the requested range and avoid overwriting it on unmap.
- No per-title settings or changes to the FEX instruction limit were applied. This build changes the two FEX DLLs, the NRO and hot50.bin. The existing Wine PE modules are compatible.

Host checks included 108 passing cases in the main batch, 512 instrumented concurrent CPU detachments, mock GL error injection, explicit mapped-buffer flushes and overflow handling, FEX imports and ABI, loopback sockets, Mono extraction, native recording and a regenerated 51,615-function symbol index. Focused checks run with Python 3 from horizon-wine/tests using check_fex_retirement.py, check_horizon_protect.py, check_wow64_gl_pin.py and check_wow64_buffer_flush.py.

FTP readback verified both FEX DLLs, hot50.bin and the 39,016,250-byte runtime against the local build. The runtime SHA-256 was `1f452253d19e0aec5fc42e5387e7f759373f66a42bada3f6fa33cd42472ffe1e`. The update created no backups on the SD card.

On hardware look for WoW64 CPU detach with value zero in native.log before worker exit, any remaining protect invalid base records, and the NXGL probe stage. Compare against gameplay progression with identical settings. A successful transfer and host tests do not establish that the games run.

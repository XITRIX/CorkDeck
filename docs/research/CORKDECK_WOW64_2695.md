# WoW64 memory access and call tracing in build 2695

## What ran on Switch 2

The three native logs from 21 December identify build 2694. All 61 recorded WoW64 initializations succeeded. Each of the 11 recorded CPU detachments returned zero. No session captured an exception PC or a wrapped termination call.

| Session | Last observations |
|---|---|
| Noita at 22:56:16 | OpenGL accepted the buffer name and binding. Storage for the 4 KiB test page failed with 0x502. The game continued through more FMOD worker activity. The last syscall sample was at 5,731 ms. The archived 2693 snapshot was excluded. |
| Celeste at 22:56:43 | Loading completed. Thread 60 detached successfully at 49,291 ms and thread 100 initialized at 49,653 ms. The previous protection failure was absent. Vulkan finished 1,001 presents with zero failures. The worker allocation at 0x1bb40000 succeeded. FEX continued compiling from that page. |
| Katana ZERO at 22:58:03 | The resize at present 6 triggered swapchain recreation. Thread 60 exited at 6,487 ms. The live crash log reached 14 completed presents and 45 completed submissions with zero failures by 6,534 ms. The live logs supplemented the still-open report. |

## Shared changes

- The [FEX handler](../../horizon-wine/fex/kaihen-2612.1.patch) retries an unconditional misaligned store after a competing writer changes its target. The [test](../../horizon-wine/tests/check_fex_unaligned.py) injects a competing write between the initial load and the 32-bit store's first compare and exchange. The old code advanced the PC with the wrong memory contents. The same test passes after the change. It also checks signed displacements, split accesses and unchanged translated instructions. This does not guarantee atomicity across two memory regions.
- The [WoW64 decoder test](../../horizon-wine/tests/check_managed_smc.py) verifies partial operands and code changes between decoding and validation. WoW64 now preserves the readable prefix on a fault and uses the original decoded bytes when generating validation checks. All Switch 2 PE32 processes use [guest return lookup](../../horizon-wine/fex/guest_image.h). A shared direct link can otherwise skip the local cache entry used to invalidate a saved native return address. The ARM64EC return policy is unchanged. The performance impact on unmanaged x86 games is unmeasured.
- The [OpenGL fallback](../../dlls/opengl32/unix_wgl.c) hides a rejected pinned memory extension from WoW64 clients, resolves buffer queries and unmap helpers on demand and handles missing helpers without calling a null pointer. The driver may still reject the initial probe. The game logs cannot confirm which subsequent mappings took the copy path.
- The [recorder](../../horizon-wine/source/diagnostics/crash_recorder.c) samples the latest non-polling system call and WoW64 Unix library entry separately for each thread. It retains up to 128 threads and emits up to 4,096 LAST-CALL lines, at most once per 50 ms per thread and category. The [receiver](../../horizon-wine/tools/crash_receiver.py) resolves each handler using the matching ELF. These are entry samples. They do not prove a call failed or was still running when the session stopped.

## Verification

The main host suite passed 108 checks. Both synchronization runs passed 10,220 checks each. Additional checks included the FEX unaligned handler, OpenGL probe errors, loopback sockets, Mono installation and repair, the linked native reporter and all eight deployment files. The symbol index contains 51,617 functions.

FTP preflight matched all eight build 2694 hashes. Readback verified the new ARM64EC and WoW64 FEX DLLs, hot50.bin and wine-nx-runtime.nro. The 39,020,346-byte NRO has SHA-256 `6807f4070214dfdcc66cbc32908d3c82336d885d6c93ba4964aa4d70a4fcc43f`. No backups were written to the SD card.

Use the same settings for the next launch of each game. Compare progress and the last calls in crash-stacks.log or the archived crash-tail.log. The host tests do not establish which defect caused the three system closures.

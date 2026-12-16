# Large private memory releases and gameplay diagnostics in 2706

## What the device recorded

The December 22 Megabonk session starting at 19:02:19 used 2705. The Switch pad connected and the runtime logged an XInput read. The user reached gameplay. Two long gaps occurred earlier in the session, consistent with time spent asleep or on HOME. More than 4,000 frames completed after the second gap.

The last saved Vulkan counters show 21,368 completed presentations, 21,369 acquisitions and 124,209 submissions. All three operations reported zero failures. The last periodic sample reported 5,202 MiB of free heap. The Switch closed CorkDeck with a system error. The report still had a running marker, no normal exit summary and no native fault record. Unity's log ended after asset cleanup. The final FEX entries describe compiled blocks and cannot identify the faulting instruction.

## Reproducible failure

Around frame 1,937 the runtime failed a fixed PROT_NONE replacement at 0xc50001000 spanning 0x1631000 bytes. The first 4 KiB of a 2 MiB image lay outside the request. The same size and offset failed in the clean 2704 session at a different address. The 16 MiB partial-decommit limit excluded this request, and the fallback cannot remove a partial image. The error preceded thousands of successful frames. Its relationship to the system error remains unknown.

The [Wine decommit path](../../dlls/ntdll/unix/virtual.c) and [Horizon backend](../../dlls/ntdll/unix/horizon.c) now use the same 64 MiB limit for temporary rollback storage. The existing 4,096-entry table counts logical mappings independently. The backend validates every mapping and allocates rollback storage before splitting metadata. Whole images remain eligible for reclamation. This applies to private writable ranges across games.

## Verification and next run

The [backend regression](../../horizon-wine/tests/check_kaihen_subpage.py) failed before the change with the logged size and offset. It now verifies zeroing, adjacent bytes and rollback after a simulated permission failure. The [Wine test](../../horizon-wine/tests/check_switch2_decommit.py) exercises trimmed edges, repeated decommits and unchanged Wine metadata on failure.

On the next run check for a repeat of the fixed replacement failure and inspect `[VM-ERROR]` in crash-stacks.log. These records retain the latest status and cumulative count per operation group, including after the startup trace fills. The thread field contains the low 20 bits of the Wine thread ID. The timestamp is the recorder's drain time. The runtime also logs health counters every five seconds during gameplay, including FEX publication failures, mapping pressure and native faults. A hardware retest is still needed.

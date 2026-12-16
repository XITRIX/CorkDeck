# Managed WoW64 code storage in 2700

## Device evidence from 2699

Celeste started at 14:42:16 and logged DONE LOADING in 83,835 ms on the game clock. Thread 60 exited normally. A major collection completed and thread 100 initialized at 99,011 ms on the recorder clock. Its fixed request for 64 KiB of executable memory at `0x14ce0000` conflicted. The immediate retry at `0x1b8a0000` succeeded. The final complete GPU snapshot at 99,744 ms showed 2,108 successful presentations and no Vulkan errors.

All 635 complete compilation samples fell inside the logged executable mappings. The last complete sample at 99,716 ms translated guest address `0x1b8a4de8` to a block at `0x2d4a2f1b20`, 35.61 MiB into the 64 MiB segment based at `0x2d47f56000`. Build 2697 sampled that guest address too. The next record was truncated. No faulting instruction was captured. Approximately 83.6 MiB of buffer space had been traversed, with room in the third segment. There is no evidence that the code cache ran out.

The latest Noita report is still from 2698. Its game log and the save directory metadata match the prior download byte for byte. The 2699 application exit path still needs an on-device Save and Quit followed by a reload.

## Changes and checks

The [FEX storage allocator](../../horizon-wine/fex/code_storage.h) now grows managed PE32 translations in 16 MiB increments. The [Switch allocator](../../horizon-wine/source/fex_jit.c) requests the actual size for full chunks so a 16 MiB request does not reserve a progressively larger arena. At the observed translation volume the host replay needs six 16 MiB objects plus the dispatcher, down from 112 MiB plus the dispatcher. This is a reservation calculation. Physical memory use and stability need a device run.

The [WoW64 publisher](../../horizon-wine/fex/kaihen-2612.1.patch) sends newly compiled blocks through the native staged mapping check even if the alias lookup misses. On managed cache misses the previously unused FLUSH input carries the spilled guest ESP. Compare the sampled `rsp` and `tid` with `worker_start` and its guest stack bounds. The recorder reads no guest stack bytes. The sample identifies the compilation context and cannot establish which instruction executed last.

The regular and managed [code storage tests](../../horizon-wine/tests/fex_code_storage.cpp) passed with address and undefined behavior sanitizers, including 512 MiB capacity, guard pages, reset, large blocks and concurrent writers. The [staged allocator replay](../../horizon-wine/tests/check_switch2_fex_arenas.py) exercised both ends of all six objects. All 108 host checks passed, including two runs of 10,220 Wine synchronization checks. Both CPU modules passed the import and export checks.

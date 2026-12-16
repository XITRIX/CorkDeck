# WoW64 heap growth and managed translation in 2698

## Build 2697 on Switch 2

Noita pooled 512 live views in 46 host images. At 42 seconds the host still had 2,600 images of exactly 64 KiB. Thread 64 failed to commit a 64 KiB read-write range at 0x33040000 with 3,581 active mappings. The service returned 0x416. Wine returned STATUS_NO_MEMORY repeatedly before a first-chance C++ exception. The earlier pool covered new allocations up to 1 MiB. Commits inside a larger reservation have a separate Wine path.

Celeste logged DONE LOADING, a major collection and the exit of thread 60. The next worker, thread 100, requested executable memory at 0x14ce0000. Wine returned STATUS_CONFLICTING_ADDRESSES and the retry with automatic placement succeeded at 0x1b8a0000. FEX published translations within that allocation. Vulkan recorded 2,218 completed presentations with zero failures. The record ends without a faulting instruction or image refusal. The last translation does not identify the crash.

## Build 2698

- [Wine virtual memory](../../dlls/ntdll/unix/virtual.c) recognizes aligned 64 KiB read-write commits following a committed page inside a large private WoW64 reservation. [The Horizon backend](../../dlls/ntdll/unix/horizon.c) backs up to eight untouched units below 2 GiB at a time after the existing image pressure threshold. It preserves independent first and last units, respects the current mapping and view boundaries, and keeps subsequent units inaccessible until requested. A failed speculative allocation leaves the normal commit path available. The new wow64_groups counter counts successful groups over the run.
- For managed PE32 programs, [the launcher](../../horizon-wine/source/fex_options.h) selects the six defaults in [DroidDeck STABILITY_FEX](https://github.com/Droid-Deck/DroidDeck/blob/31e606c5cee309c6af4b4dcb619921e711a7c181/tools/linuxfs/overlay/usr/local/bin/droiddeck-game-env). Selecting it for this whole class of programs is a CorkDeck experiment. Explicit settings still win. The change disables multiblock translation and can reduce speed. This also disables FEX's multiblock-dependent Mono backpatch detector. Horizon already disables physical write traps and checks writable instructions in software with mtrack. The effect on the managed crash remains unknown.

## Verification

The 108 host checks passed, as did both runs of 10,220 Wine synchronization checks. The [commit fixture](../../horizon-wine/tests/check_commit_chunks.py) used the reported 41,472 KiB reservation size with synthetic sequential commits. Wine's selection logic and the host mapping helper used 83 images for 648 units. Tests covered untouched pages, excluded request types, allocation failure and preexisting neighbors. All six managed defaults matched the pinned DroidDeck script.

FTP preflight matched the ten installed build 2697 files. Only hot50.bin and wine-nx-runtime.nro changed. Both matched their SHA-256 hashes after readback. The runtime hash is `91fda5db37b0c16b8b2d43156bce313a37abc11f4f706263f32a5d5a9b65387f`. No backups were written to the card.

Retest with unchanged settings. Look for increasing wow64_groups and compare img_64k and img_full during new-game loading. Check multiblock=0 and smc=mtrack for managed launches. Hardware testing of this build is pending.

# CorkDeck 2696 on Switch 2

## Retest of build 2695

- Katana ZERO ran for 277 seconds and completed 15,252 presents. Exit froze before the normal Wine self-termination message. Wine tried to get the context of thread 28 with a suspend count of two and no snapshot, returning STATUS_NOT_SUPPORTED. The player then forced the app closed. The manual shutdown joined eight threads.
- Noita continued past the rejected pinned OpenGL memory probe and reached 15.4 seconds, up from 5.7. Its last recorded first-chance exception was RPC_S_SERVER_UNAVAILABLE (1722) on thread 64 after secur32 resolved NdrClientCall2. This fits an attempt to enumerate packages through the local SamSs service. The trace cannot establish whether the exception handler ran. The earlier Schannel warning is a separate limitation.
- Celeste printed DONE LOADING after 42.2 seconds. It completed 1,027 presents. The final recording at 50.9 seconds shows a new Mono worker compiling code and a Vulkan submission in flight. There is no fatal program counter or recorded Vulkan error. Neither observation identifies the fault.

## Reuse and platform boundaries

[The DroidDeck launcher](https://github.com/Droid-Deck/DroidDeck/blob/31e606c5cee309c6af4b4dcb619921e711a7c181/tools/linuxfs/overlay/usr/local/bin/droiddeck-game-env) defines DOTNET_FEX. [CorkDeck](../../horizon-wine/source/fex_options.h) selects the same five defaults for managed PE32 images using the CLR directory. Scalar, vector, copy and half-barrier TSO remain enabled. The change is full x87 precision. Explicit program settings take precedence. Multiblock remains enabled by default so the Windows FEX Mono backpatch detector can run. Full precision may cost performance. Its effect on the crash is unverified.

The [DroidDeck-Proton patches](https://github.com/Droid-Deck/DroidDeck-Proton/tree/d26c9c218e828ee2e84556d0a76056b8ae270769/patches) assume a Linux process host. Two adaptations cover differences in Horizon's process model.

- The [FEX patch](../../horizon-wine/fex/kaihen-2612.1.patch) omits Linux pre-termination suspension on Horizon for WoW64 and ARM64EC. The Linux loop requests repeated suspends and waits for thread contexts before SIGQUIT. Horizon uses Wine's existing cooperative shutdown and launcher handoff. Ordinary suspend and resume are unchanged.
- [Wine secur32](../../dlls/secur32/lsa.c) follows the existing standalone service flag. It skips discovery of packages hosted by the absent local SamSs service. Requests requiring that service return the existing failure status. Other providers keep their initialization paths. This does not add Schannel support or supply authentication results.

## Verification

The 108 host checks passed, as did both runs of 10,220 Wine synchronization checks. Additional checks exercised both CPU termination callbacks, SamSs availability, the installed kernel32 exports, Mono overrides, context suspension, OpenGL teardown, FEX unaligned accesses, partial decode and the linked native reporter. A direct comparison with the pinned DroidDeck script matched all five .NET defaults.

Build the Wine clients with `horizon-wine/build-switch2-compat.sh` before rebuilding the two FEX modules. The ten-file inventory now includes secur32.dll for both architectures. When comparing against an older installation, include each installed kernel32.dll in the local comparison tree for the new GetEnvironmentVariableW import.

Offline Mono installation and repair matched 345 files for x86 and 356 for both architectures against the staged MSI tree. The test expects the selected runtime files from stage-wine-mono.py. The full unpacked distribution has extra files.

FTP verification matched all ten files on the Switch. Six were replaced in place, including the two CPU modules, both secur32 clients, hot50.bin and wine-nx-runtime.nro. No backups were written to the SD card. The 39,020,346-byte NRO has SHA-256 `4c3d5e8be58fe9543d52ff038dfc995290a3f46efec54f0739bcc1739afc717a`.

Retest with unchanged settings. Look for the normal NtTerminateProcess self-exit and launcher return after in-game Exit, completion of secur32 loading, and the managed launch line with reduced_x87=0. Hardware results remain pending.

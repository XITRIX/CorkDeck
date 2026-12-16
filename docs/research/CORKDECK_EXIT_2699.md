# Switch 2 application exit and FEX reservations in 2699

## Noita on 2698

Save and Quit ended the Windows program with code zero after 644 seconds and 15,840 frames. The save directory had fresh player.xml and world_state.xml files and 136 entries under world. Only directory metadata was checked. Loading the save is still a device test.

All 37 guest threads parked, 39 terminated threads joined and all 2,560 code mappings were returned. Three GPU regions remained after driver shutdown. Of the 51 remaining lent regions, 49 belonged to the runtime. Returning this heap to the loader would risk reusing live memory. The user saw a Switch system error after this run.

The retained-memory path in [runtime.c](../../horizon-wine/source/runtime.c) installed a process-exit fallback but left the applet exit mode at zero. The linked libounce applet cleanup checks for mode one on the NRO path. Build 2699 shares the manual quit helper for this final step so that libounce can notify the system before leaving. Expect HOME when the loader cannot safely resume. A clean session can still reopen the launcher. This change does not forcibly reclaim driver memory.

## Managed x86 on 2698

Celeste stopped at 88 seconds after MTN DATA LOAD. All 695 recorded Vulkan presentations returned successfully. The previous run reached DONE LOADING and 2,218 presentations. Neither trace identifies a faulting instruction. The Stability trial disabled multiblock translation and showed less loading progress. Build 2699 restores [DroidDeck's DOTNET_FEX defaults](https://github.com/Droid-Deck/DroidDeck/blob/31e606c5cee309c6af4b4dcb619921e711a7c181/tools/linuxfs/overlay/usr/local/bin/droiddeck-game-env) for managed x86 with explicit user settings taking priority.

The Switch 2 [JIT allocator](../../horizon-wine/source/fex_jit.c) created a 16 MiB arena for the 16 KiB dispatcher. Each subsequent code chunk just missed fitting in the previous arena. A 64 KiB starting arena keeps the native allocation sequence aligned with FEX growth. The logical code cache and its guard pages are unchanged. The runtime logs executable bases alongside code bitmap sizes so the next trace can place sampled translations within their actual ranges.

| FEX request | 2698 reservation | 2699 reservation |
|---|---:|---:|
| 16 KiB | 16 MiB | 64 KiB |
| 16 MiB | 32 MiB | 16 MiB |
| 32 MiB | 64 MiB | 32 MiB |
| 64 MiB | 128 MiB | 64 MiB |

These are sizes requested from jitCreate in a host replay. Physical consumption on Switch 2 and the cause of the managed crash remain unconfirmed.

## Verification

All 108 host checks passed, including two runs of 10,220 Wine synchronization checks. The [exit fixture](../../horizon-wine/tests/check_switch2_manual_quit.py) exercises the retained-memory path and clean and manual exits. The [staged JIT fixture](../../horizon-wine/tests/check_switch2_fex_arenas.py) uses a mock SDK and the actual allocator to check growth, publication bounds, reuse, release and fallback. It and the concurrent FEX code storage test passed with address and undefined behavior sanitizers. The native report test and ten-file deployment inventory passed.

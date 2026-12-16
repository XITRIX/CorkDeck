# WoW64 mapping pressure in CorkDeck 2697

## Reports from build 2696

Noita reached the new-game loading screen. Wine attached secur32.dll and resolved AcquireCredentialsHandleW. The previous RPC exception did not recur. Schannel support remains unavailable. The 15-second sample showed 1,638 active 64 KiB images. The 55-second sample reported 2,886 frames and 7,390 MiB of free heap. A 64 KiB commit at 0x24dd0000 then failed with kaiHEN result 0x416 and 3,581 tracked mappings. This is the image table allocation error in the host's ro service. The per-client limit is 3,584 and the service also has a shared limit. The ENOSPC in this call refers to mapping slots. Freeing SD space will not fix this failure.

Celeste started with the DroidDeck managed defaults, including reduced_x87=0. At 35 seconds the report listed 3,234 mapping ranges, of which 2,256 were small ranges below 4 GiB. Logical ranges can share physical images. The recorder reached 621 successful presentations and stopped around 44 seconds after two minor collections. This is earlier than the previous run. No image refusal, fatal exception or failed Vulkan submission was captured. The cause is unresolved. Katana ZERO's exit was not retested.

## Address placement

WoW64 sets an upper address limit for automatic virtual allocations. The [Wine allocation path](../../dlls/ntdll/unix/virtual.c) previously required an unrestricted address range for [CorkDeck's shared host mappings](../../dlls/ntdll/unix/kaihen_small_views.h). After the existing host pressure threshold, eligible automatic PE32 read-write allocations of up to 1 MiB can now share backing images. The pool uses Wine's reserved-area search with the effective guest and host limits. It keeps separate Windows views, preserves fixed-address and special allocation paths, and falls back to normal placement if a slab does not fit.

Each slab uses up to 2 MiB. A reservation without a commit uses an untouched inaccessible slot. Committed allocations clear reused memory. A slot remains occupied until all of its fragments are released. Slabs with different upper limits and native stack slabs are kept separate. This adapts the Switch backend. DroidDeck's Linux memory manager does not use this host image table.

The existing health sample continues after the first 15 seconds whenever the active image count enters a new 256-image band. Compare the image size counts, img_full, pooled views and any HMAP refusals on the next launch. The sampling interval can miss short spikes.

## Host verification

The 108-check host suite and both 10,220-check Wine synchronization runs passed. The [pool fixture](../../horizon-wine/tests/check_kaihen_small_views.py) compiled the actual allocation condition and exercised 2 GiB and 4 GiB limits, fallback, reservations, clearing, release, isolation and rejected request types with address and permission stubs. A synthetic batch of 538 allocations of 192 KiB used 54 backing images. Actual game size distributions and savings remain unmeasured.

Only wine-nx-runtime.nro and hot50.bin changed in the ten-file inventory. The runtime has SHA-256 `cac64e1d12c19ac543977bfcfe4f97874d9f99bb5c86ca603b5545ebe17cb2b9`.

FTP preflight matched all ten build 2696 files. Both updates passed SHA-256 readback. No backups were created on the card. Device testing of 2697 is pending.

# Shared Direct3D 11 textures on Switch 2

## What changed after 2701

The December 22 run at 16:49:17 reached Unity worker startup and Direct3D 11 in about four seconds. The repeated thread context failures from [2700](CORKDECK_ALERT_SUSPEND_2701.md) disappeared. Unity selected feature level 11.1. DXVK created a second device at level 11.0. The game log ends mid-message at `Failed to create shared resource: VK`. The user saw a Switch system error. There was no recorded first present or native fault address. The last logged operation identifies a real compatibility problem, but the log cannot establish which instruction terminated the process.

The previous unconfirmed launch left the ARM64EC fallback marker in place. The active D3D11 module and manifest matched the bundled AMD64 DXVK 3.1.1 files by SHA-256. The Switch 2 build links OunceVK. The [display driver](../../dlls/win32u/winnx_vulkan.c) exposes Win32 external memory only with the separate mesa-switch backend.

## Change in 2702

In the pinned source, `DxvkImage::canShareImage` returns false when Win32 external memory is absent. The image can still be allocated privately. The D3D11 texture constructor checks the requested export mode and attempts to export metadata even though the image cannot yield a valid shared handle.

The [DXVK patch](../../horizon-wine/dxvk-shared-texture.patch) makes both D3D11 2D texture creation APIs return `DXGI_ERROR_UNSUPPORTED` for sharing requests without that capability. The check runs after descriptor validation and before allocation or validation-only success. Applications can fall back if they support private textures. Ordinary textures and capable drivers retain their original paths.

The [AMD64 builder](../../horizon-wine/tools/build_switch2_dxvk.py) uses the DLL repository's pinned checkout, builds the patched module, then restores the source. Its `overlay/drive_c/dxvk64` directory contains the replacement DLL and the matching manifest for the bundled set. The ARM64EC build uses the same patch. The update for this run preserves the installed architecture selection and changes only the active AMD64 D3D11 module, its manifest, the runtime and hot50.bin.

## Verification

The [host fixture](../../horizon-wine/tests/check_dxvk_sharing.py) ran 64 validation cases against each DXVK revision. The AMD64 DLL's named imports and exports matched the original. The ARM64EC build passed the static import check. All 108 host regression checks passed, including two runs of 10,220 Wine synchronization checks.

On hardware, look for `Shared texture unavailable without Win32 external memory` and check whether Unity proceeds to presentation. The native report now records device creation, the beginning and end of destruction and entry into swapchain creation, keyed by the client device handle. These events should help distinguish a failure while retiring a secondary device from a failure while starting presentation.

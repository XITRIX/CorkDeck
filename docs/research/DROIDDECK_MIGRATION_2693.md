# DroidDeck integration in CorkDeck 2693

The [2692 review](DROIDDECK_RUNTIME_REVIEW_2692.md) describes the device baseline. The update covers the shared Windows execution paths and Steam dependency detection. It contains no title or AppID overrides.

## Source and adaptations

- [DroidDeck-Proton FEX patches](https://github.com/Droid-Deck/DroidDeck-Proton/tree/d26c9c218e828ee2e84556d0a76056b8ae270769/patches/fex) target the same FEX revision as CorkDeck, 89de358992ff7d14a789010f320d067866d9697d. The [Switch patch](../../horizon-wine/fex/kaihen-2612.1.patch) integrates 0050 by K11MCH1, 0051 by Ryan Houdek and 0052–0056 by virtudude. Both CPUs use the first unreadable instruction byte for split decode faults. WoW64 now preserves the simulation state across nested notifications and precompile, and can service the suspend doorbell while contending for the thread mutex. The existing recursive lock still synchronizes managed cold compilation.
- [Wine hotfixes](https://github.com/Droid-Deck/DroidDeck-Proton/tree/d26c9c218e828ee2e84556d0a76056b8ae270769/patches/wine-hotfixes/pending) supply the paired self-write notifications by virtudude, callback scoping from GameNative proton-wine PR 133, the OpenGL thread release by Ulrieg and the kernel32 thread tests by Jason Eggleston. The OpenGL and killed-thread patches credit Claude Opus 5.5 as co-author. CorkDeck uses the Wine interfaces for this revision and keeps process teardown separate from driver unbinding.
- The Switch CPU callbacks release locks before the write, invalidate on success or partial copy and ignore empty reads. The Linux write-protection backend from 0057 depends on a different fault restart path. Horizon retains software verification for writable code and its existing removal of stale RWX ranges. Physical traps remain disabled. The instruction limit remains at its previous setting so that tuning can be measured separately.
- The Wine thread cleanup design now hands aborted workers to a single joiner on normal exit or shutdown. The abort path takes no VM lock. Thread data enters CorkDeck's bounded retention queue after a successful join. This does not implement native remote thread termination or guarantee immediate stack release.
- [SteamRedists](https://github.com/Droid-Deck/DroidDeck/blob/31e606c5cee309c6af4b4dcb619921e711a7c181/app/src/main/java/com/droiddeck/launcher/frontend/SteamRedists.kt) supplied the shared depot mapping. CorkDeck reads the installed depot manifests, checks VC14 DLL headers and bitness, and uses the existing verified Microsoft package repair path. Legacy VC, DirectX and OpenAL are detection hints only. Existing files are preserved. An incompatible DLL beside an executable may still require manual removal. The install-script marker now identifies the prefix layout and rechecks missing registry values and default files while preserving existing values for a marked script.
- The [DroidDeck component tools](https://github.com/Droid-Deck/DroidDeck/tree/31e606c5cee309c6af4b4dcb619921e711a7c181/tools/components) informed a local update inventory. It covers the eight files below and the server protocol. It does not represent every package on the card. The Linux Steam client, Android display services and Linux process host remain outside this port.

## Reproducing the update

Use the configured Switch 2, Wine PE and LLVM-MinGW builds. The previous Windows directory used for comparison must contain the installed system32 and syswow64 copies of the four Wine DLLs. Run from horizon-wine with the cross tools on PATH.

```sh
sh build-switch2-compat.sh
pe=build-wine-amd64-pe/switch2/system32
sh build-kaihen-fex.sh "$pe/ntdll.dll" "$pe/wow64.dll"
ninja -C build-switch2 wine-nx-runtime.nro hot50.bin
python3 tools/switch2_inventory.py build-switch2/compat.json --previous "$PREVIOUS_WINDOWS"
python3 tests/check_fex_partial_decode.py
python3 tests/check_wow64_notification.py
python3 tests/check_guest_permissions.py
python3 tests/check_managed_compile.py
python3 tests/check_switch2_worker_exit.py
python3 tests/check_opengl_detach.py
```

The launcher is part of the NRO. The inventory validates FEX imports, paired callbacks, Wine module types and hybrid metadata, and compares a newly generated symbol index with the linked build. Keep the inventory on the host. An update from the separate Windows component repository can replace these DLLs, so recheck the set before comparing results across versions.

## Verification

Build nx-amd64-fex-2693 used protocol 963. The main 107 host checks passed, including 10,220 Wine synchronization checks per run. Separate tests covered the forced suspension interleaving, 0–14 readable instruction bytes, OpenGL release with a mock driver, abort retirement, Steam dependencies and installation, launcher smoke, Mono unpacking and socket operations. The macOS launcher test used an allocator adapter and the embedded Steam assets from the Switch configuration. The kernel32 thread test compiled for i386. The Windows test itself and the x86-only native decoder probe did not run on the ARM host.

FTP readback matched SHA-256 for both CPU DLLs, system32 ntdll, wow64 and opengl32, syswow64 opengl32, hot50.bin and wine-nx-runtime.nro. The runtime is 39,016,250 bytes with SHA-256 `811ebe3dd63fb4f052ea418d0423fe96117b92fa6e9d66ce1e7efe2f34acf76c`. The index has 51,614 native functions. No backup files were written to the card.

Game behavior remains unverified. Compare Celeste, Katana ZERO and Noita against the same settings and content on 2692. Check for repeatable gameplay, the last successful presentation, and native fault reports. Include a working control such as Animal Well.

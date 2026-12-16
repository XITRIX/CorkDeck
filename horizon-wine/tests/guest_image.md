# Fixed-address PE32 test on Switch 2

CorkDeck uses the direct mapping when the image lands at its preferred base or supports relocation. With FEX and kaiHEN, a fixed i386 main image entirely below the host mapping floor can use a separate backing address. The native PEB keeps the host address. PEB32 and the initial i386 entry point use the linked address. The loader requires a matching image descriptor export in wow64.dll, wow64win.dll and libwow64fex.dll before enabling the alias.

The Switch 2 runtime can disable this feature with an empty file at `sdmc:/switch/wine/disable-guest-image.txt`. A fixed executable still requires its linked address when the feature is disabled. The original low-window path remains available on systems that provide it.

## Build and exercise

Use the configured Wine PE build directory and LLVM MinGW from the Switch 2 build. The host command below builds the range checks and the Windows test.

```sh
sh tests/check_guest_image.sh /tmp/corkdeck-guest-image
```

Use the main NRO with its matching WoW64 modules. Build the FEX DLL with `build-kaihen-fex.sh` and the ARM64 Wine modules from `dlls/wow64` and `dlls/wow64win`. The current development package uses `-O2` for wow64 and `-Oz` for wow64win, followed by `llvm-strip --strip-debug`. The runtime pins the hash of the larger local wow64win build when the installed package manifest lists the original DLL. Update the package manifest or the development pin when that DLL changes.

Launch `guest-image-test.exe` as a local Windows program with FEX. Inspect `logs/guest-image-test.log`. Confirm that the guest address is 00400000, the host address differs, and the guest entry is 00401000. The test should print `GUEST-IMAGE PASS` and return zero.

| Exit code | Failed check |
| --- | --- |
| 0x61 | Main module address |
| 0x62 | Linked data pointer or initial value |
| 0x63 | Indirect call, atomic update or stack value |
| 0x64 | VirtualQuery result for image memory |
| 0x65 | WriteFile using image buffers |

## Scope

This maps a single main image. Separate fixed DLLs, guest stacks inside the alias, vector gathers with individually translated lanes, transfers crossing the edge of the alias, and arbitrary nested pointers in native libraries need separate coverage. The test does not exercise these paths. A successful test does not establish that a launcher can create a second process.

# horizon-wine

The Switch side of Autorun: the Horizon program that Wine runs inside. Wine
itself stays in the repository root, with its Horizon changes in place
(`dlls/ntdll/unix/horizon*`, `dlls/win32u/winnx_*`, `dlls/winebox64*`). This
folder builds the NRO around it: startup, the launcher, the display compositor,
the x86 and AMD64 CPU engines, audio, input and USB storage, and everything
needed to build, test and package it.

The Windows DLLs are not built or shipped here. They live in the DLL
repository, [autorun-horizon-dlls](https://github.com/autorunhq/autorun-horizon-dlls),
the `horizon-dlls/` submodule. The launcher downloads them to the card, and a
program starts only once the ones it needs are there and match this runtime's
interfaces (`runtime-interfaces.json`).

For how it all works, how to build it and what to run to test it, see
[documentation/technical.md](../documentation/technical.md). For players, see
the [README](../README.md).

## Runtimes

One source tree builds each runtime. The CMake options pick which:

| Runtime | Runs | Options |
|---|---|---|
| x86 (`nx-wow64-dynarec-*`) | 32-bit games through WoW64 and Box64, with OpenGL and Vulkan from mesa-switch | `WINE_NX_BOX64_DYNAREC`, `WINE_NX_MESA_SWITCH_DIR` |
| AMD64 (`nx-amd64-fex-*`) | 32- and 64-bit games through FEX (WoW64 and ARM64EC) | `WINE_NX_AMD64`, `WINE_NX_FEX` |

The AMD64 runtime runs 32-bit programs too, so a card needs only it; the x86
one is optional. `tools/package-autorun.py` puts the runtime, Autorun's setup
programs and default settings into the release zip,
`build-autorun/autorun-NNN.zip`. The build number is `WINE_NX_RUNTIME_BUILD` in
`source/runtime.c`.

## Quick build

From the repository root, with the requirements in
[technical.md](../documentation/technical.md#building). The Switch build runs in
the [switch-dev](https://github.com/autorunhq/switch-dev) image named in
`switch-dev.txt`, which has libnx, mesa-switch, LSFG-VK and libusbhsfs built in.

```sh
sh horizon-wine/build-amd64-components.sh       # AMD64 runtime and the Wine tree (see technical.md for its environment)
python3 horizon-wine/tools/package-autorun.py   # autorun-NNN.zip

# Optional: the x86-only runtime, shipped instead with package-autorun.py --x86
sh horizon-wine/build-x86.sh
```

The build folders (`build-*`, `toolchains/`, `vendor/`) are not tracked.

## Automatic game dependencies

Play checks the selected Windows executable for both Steam and local games.
The launcher can add missing Visual C++ 2015–2022 libraries. For executables
with a CLR header, it also checks Wine Mono even if `mscoree.dll` is present.
The first managed game downloads a 38 MiB archive from WineHQ and shares
the installed framework and XNA libraries with other games. Allow about
150 MiB free during setup. Only the native libraries for the requested
architecture are added. After setup the archive is removed.

Press B to cancel. Press Play again to retry. Completed files are reused.
An installed runtime works offline. The launcher leaves conflicting files
alone and reports setup errors before starting the game. It does not execute
arbitrary Steam installer commands or provision every third-party runtime.

### Offline setup

Download the x86 MSI for the version in `dlls/appwiz.cpl/addons.c`
from [WineHQ](https://dl.winehq.org/wine/wine-mono/). With 7-Zip installed,
stage the runtime in a fresh directory from the repository root.

```sh
python3 horizon-wine/tools/stage-wine-mono.py wine-mono-11.3.0-x86.msi build-mono --arch x86
```

Merge the resulting `build-mono/switch` folder into the SD card. The helper
checks the MSI against Wine's pinned SHA-256 and keeps the framework assemblies,
XNA support and native libraries under `drive_c/windows/mono/mono-2.0`.
Use `--arch x86` for 32-bit games such as Celeste. Omit the option for both
x86 and x86-64. The runtime can be installed independently of the NRO.

### Updating the automatic installer

Use the matching WineHQ x86 tar.xz alongside the pinned MSI. The generator
compares each selected archive member with the MSI and writes its offset,
size, architecture mask and path to the launcher index. The launcher verifies
the archive size and SHA-256 before extraction.

```sh
cd horizon-wine
python3 tools/stage-wine-mono.py wine-mono-11.3.0-x86.msi build-mono-index \
    --index wine-mono-11.3.0-x86.tar.xz source/steam/wine_mono_index.h
python3 tests/check_mono_install.py wine-mono-11.3.0-x86.tar.xz \
    build-mono-index/switch/wine/drive_c/windows/mono/mono-2.0
```

## Layout

| Path | Content |
|---|---|
| `source/` | The runtime: `runtime.c` (startup), `launcher*.c` (the SDL launcher and its screens), `compositor*.c`, the Box64 and FEX engines, audio, XInput, USB storage, the forwarder installer, `horizon_dlls*.c` (the DLL manager) and `autorun_update.c` (self-update) |
| `tests/` | Host tests of the runtime, the launcher and the Horizon server pieces |
| `tools/` | The packagers and their check, Autorun's setup programs (`autorun_setup.c`, `war3_setup.c`, `sims2_setup.c`, `gh3_setup.c`), the Box64 bootstrap and `runtime_features.py`, which gives the features the DLL repository checks against |
| `cmake/` | The devkitA64 toolchain file, the Box64 core build and LSFG-VK |
| `fex/` | The Horizon patch for FEX and the ABI the runtime shares with it; FEX's DLLs are built in the DLL repository |
| `mesosphere/` | Patches for the Atmosphère/HOC boot payloads |
| `hbl/` | nx-hbloader, for game forwarders |
| `assets/` | Launcher art and icons |
| `box64-shims/`, `switch-shims/`, `syntax/` | Headers that let Box64 and Wine's code build against libnx |
| `build-*.sh`, `check-*.sh` | Build and test entry points |

## Launcher updates

Settings > System > Check for update reads the latest stable release of
`danfromtico/autorun`. A check at boot only shows a notification; installing
always asks first, and a development build newer than the release is not
downgraded.

The launcher checks the release zip's SHA-256, then extracts `switch/wine` over
the card. Configuration, games, saves, artwork and downloaded graphics versions
are kept; the runtime, fonts, NLS data and the NRO are replaced. An interrupted
install is rolled back before Wine loads, and backups stay in
`switch/wine/updates` until the new launcher opens. If the NRO no longer starts,
open `switch/wine/updates/previous.nro` from the Homebrew Menu.

The Windows DLLs update separately: Settings > System > Windows DLLs compares the card
with the DLL repository's manifest and downloads only what changed.

## Switch 2 Box64 returns and core diagnostics

With kaiHEN and direct linking enabled, Box64 can return to a translated
continuation inside the calling block. The ARM64 stub checks the guest
return address and the caller's live jump-table entry. A failed check
uses ordinary linked dispatch or the engine epilog. No return site needs
to be rewritten after publication.

Set `BOX64_DYNAREC_CALLRET=0` in the program's `.box64.txt` to use the
previous return path. On Switch 2 both nonzero settings select the guarded
stub. To disable it globally, create `sdmc:/switch/wine/disable-box64-callret.txt`
and relaunch. Remove that file to restore the per-game setting. Direct
block linking has its own independent switch.

The WiFi heartbeat counts guarded native returns in `db_returns` as a
subset of `db_links`. With `core_rc=0`, `core_mask` and `cores` describe
the logical cores Horizon allows the process to use. `app_mask` is the
scheduler mask selected by CorkDeck. The SD log's `[CORES]` line also
reports main-thread affinity and whether priority 63 is available.

## History

This folder was `wine-nx-probe`, from when it was a probe that loaded Wine's
unix side on Horizon. Some CMake targets (`wine-nx-probe`, `wine-nx-pe-smoke`,
the ntdll smoke tests) and the `wine-nx-*` file names are from that time. The
per-build notes that used to be here are in the Git history.

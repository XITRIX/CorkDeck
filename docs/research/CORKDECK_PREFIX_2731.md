# Wine setup and worker startup on Switch 2

## What to reuse

[DroidDeck](https://github.com/Droid-Deck/DroidDeck/blob/31e606c5cee309c6af4b4dcb619921e711a7c181/tools/bionic-runtime/tool/launch.sh#L412-L432)
copies a default prefix when creating the Wine environment.
[GameNative](https://github.com/utkarshdalal/GameNative/blob/master/app/src/main/java/com/winlator/container/ContainerManager.java)
extracts a prefix pack when creating a container.
[Proton](https://github.com/ValveSoftware/Proton/blob/proton_11.0/proton#L566-L604)
uses Wine to prepare its template. CorkDeck can use the same setup model by
generating portable defaults from the Wine sources and the PE modules that
ship on the console. Importing another build's registry wholesale would also
bring its device paths, installed services and assumptions about host processes.

## Coverage

* `make-prefix.py` reads Wine's install sections in `loader/wine.inf.in` and
  shell32's user and common registration lists in `dlls/shell32/shellpath.c`.
  The tree and registry use the same folder definitions. The current snapshot
  has 39 entries, with expanded and expandable values. Setup also covers MCI,
  font substitutions, DirectX install metadata and selected environment and
  installer paths. DirectX metadata does not establish GPU capabilities.
* `make-ole-registry.py` uses WIDL resources in both architectures and checks
  each proxy factory against `horizon-dlls/classes.reg`. The current snapshot
  has 473 interface registrations from 16 providers. Automation overrides come
  from oleaut32. Type library registration is a separate task.
* The runtime creates missing directories. Registry defaults load before
  persisted hives, so users keep their settings. No game name is involved.
* A registered service requires a working host for its process. The embedded
  service manager cannot launch separate service processes yet. The Steam
  Client Service lookups returning 1060 remain a separate compatibility gap.

## Verification

From the repository root with the Switch build tools on PATH, run

```sh
windows=horizon-wine/build-switch2/offline-dlls/switch/wine/drive_c/windows
python3 horizon-wine/tools/make-prefix.py --windows "$windows" --check
python3 horizon-wine/tools/make-ole-registry.py "$windows" dlls/ntdll/unix/horizon_ole_registry.h --check
sh horizon-wine/tests/arm64ec-startup/run.sh
python3 horizon-wine/tools/switch2_inventory.py /tmp/corkdeck-inventory.json --previous "$windows"
```

After updating Wine, omit `--check` on the two generators to refresh the
headers. Review the diff and rebuild the runtime before packaging.

The last build 2730 trace ends about 17 ms after an ARM64EC game worker
started. Translation occurred, but the log contains no fault address.
The host test found five failed assertions in the old startup path and zero
with Wine's shared initialization and saved X18 flag. This verifies the
thread context contract. On hardware, check the worker ID, entry translation
and first system calls in the next report before attributing a crash to
that worker.

# Switch gamepads in Windows Gaming Input, build 2705

## What changed after 2704

The December 22 Megabonk session at 18:51:39 reached the menu. It ran for 59 seconds, presented 2,587 frames and exited with code zero. The Switch reported a connected pad. Wine loaded the Rewired Windows Gaming Input plugin and windows.gaming.input.dll. XInput also loaded, but the runtime recorded no XInput state reads.

[Wine's device monitor](../../dlls/windows.gaming.input/main.c) discovers HID and Wine XInput device interfaces through SetupAPI. The Switch pad lives behind a [static Unix call table](../../dlls/ntdll/unix/virtual.c). Its DirectInput device has an IG_ path which Wine filters out to avoid duplicate gamepads. That left a gap between successful WinRT activation and controller discovery.

## Device integration

The [provider](../../dlls/windows.gaming.input/provider.c) publishes player one's pad before initial enumeration and checks for connection changes on the monitor thread. Wine's manager owns Gamepad and RawGameController objects and dispatches their events. The [native backend](../../horizon-wine/source/xinput_unix.c) shares the existing Switch pad, floating keyboard and rumble settings with XInput. A connection check leaves the pointer-emulation timer alone.

The [reading conversion](../../dlls/windows.gaming.input/nx_gamepad.h) follows Wine's XUSB axis order and exposes independent triggers. The face buttons use CorkDeck's existing positional mapping. Switch B corresponds to Xbox A and Switch A corresponds to Xbox B.

## Verification

The host pad test covers both native and WoW64 dispatch, neutral and extreme axes, ten buttons, eight D-pad directions, simultaneous triggers and rumble. A separate host check exercised registration retry, repeated probes, failed probes and reconnect. Both installed ntdll versions export the three additional functions the input DLLs import.

On hardware, check menu navigation, confirm, cancel and gameplay movement. The runtime logs `[WGI] Switch pad connected` on discovery. Wine takes a sample as it constructs the gamepad. A subsequent sample logs `[WGI] controller reads continued after initialization`. Reconnecting can also cause that second sample. The menu response is the end-to-end check.

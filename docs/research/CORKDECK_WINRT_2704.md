# WinRT activation in 2704

## What happened on 2703

The December 22 run at 18:43:02 presented 62 frames. The framebuffer warning (0x2559) remained, but Vulkan started its swapchain at 6,217 ms and displayed loading frames. The session ended at 15 seconds with an unhandled Windows C++ exception (0xe06d7363) on thread 4.

The Unity stack has five consecutive frames in Rewired_WindowsGamingInput.dll after the Windows exception functions. On that same thread, [Wine's activation lookup](../../dlls/combase/roapi.c) failed to locate Windows.Foundation.Metadata.ApiInformation immediately after plugin initialization. The next loader request was for dbghelp.dll. The failed fixed mapping replacements began during crash reporting. The C++ exception code alone does not identify a specific HRESULT.

The device had wintypes.dll and windows.gaming.input.dll in both architectures. Its classes.reg had COM registration data but no WinRT activation entries. The installed Wine DLL registration scripts explicitly associate ApiInformation with wintypes.dll and Gamepad and RawGameController with windows.gaming.input.dll.

## Registration

The [generator](../../horizon-wine/tools/make-winrt-registry.py) reads [Wine's WIDL scripts](../../tools/widl/register.c) from both staged DLL directories. It checks that both registry views agree and produces 78 classes from 39 provider DLLs. Run `python3 horizon-wine/tools/make-winrt-registry.py --check` after updating the DLLs and omit `--check` to regenerate the header.

The [registry server](../../dlls/ntdll/unix/horizon_registry_server.h) loads those defaults before classes.reg and system.reg so installed and user overrides keep precedence. Activation remains in Wine. The runtime does not intercept the plugin or fabricate interfaces. The separate earlier DispatcherQueue lookup may still fail because the installed coremessaging.dll registers DispatcherQueueController.

## Validation

The [registry wire test](../../horizon-wine/tests/registry_server.c) reproduced the missing key before the fix. It now resolves the metadata, controller and storage classes and checks the UTF-16 module paths. The generated list matches both architectures and the device manifest contains all 39 providers. The 108-test host suite and the COM, imaging and registry tests passed.

The on-device check is whether the metadata lookup loads wintypes.dll, input initialization finishes and the next scene appears.

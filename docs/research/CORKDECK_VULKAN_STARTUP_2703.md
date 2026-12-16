# Vulkan startup before the first frame in 2703

## What the 2702 device run established

The December 22 run at 18:30:28 used the bundled AMD64 DXVK 3.1.1 with the [shared texture patch](CORKDECK_D3D11_SHARING_2702.md). DXVK rejected the unsupported request. Device 810f08e0 was created at 4,075 ms and finished destruction at 4,138 ms. Unity then reported successful input and touch initialization. Wine entered surface creation at 4,177 ms and the driver reported success for window 0x10030.

The runtime recorded a failed framebuffer creation (0x2559, LibnxError_BadGfxInit) immediately before the Vulkan surface message. Later calls included buffer copies, an image transfer and a depth clear. At 4,811 ms all five recorded queue submissions had returned without a Vulkan error. This measures CPU submission, not GPU completion. The last stack samples were at 5,095 ms. There was no swapchain creation marker, presentation, native fault address or terminal event before the Switch system error. The last 64 MiB driver mapping was successful. The trace does not establish an allocation failure.

## Changes and limits

- [Wine window handling](../../dlls/win32u/window.c) now defers GDI presentation for the same window while [Vulkan creates its client surface](../../dlls/win32u/vulkan.c). Previously the check covered only published surfaces. Pending entries remain separate from Wine's reference-counted lists and are removed on success and failure. Other windows can still paint. A GDI paint before the Vulkan call can still use the framebuffer.
- [The runtime](../../horizon-wine/source/runtime.c) uses its existing native compiler worker for 64-bit DXVK graphics and compute pipelines before the first presentation. Two workers at most can occupy the extra 8 MiB stacks. VKD3D retains its existing two-frame window. The trace confirmed pipeline creation, but did not identify a faulting compiler instruction.
- [The recorder](../../horizon-wine/source/diagnostics/crash_recorder.c) now includes Vulkan operation counts and return values for up to ten seconds from the first observed Vulkan call, ending the extra window at the first successful present. Existing later sampling windows are preserved.

## Verification

All 108 host checks passed, including two runs of 10,220 Wine synchronization checks. The [popup test](../../horizon-wine/tests/check_popup_restore.py) exercised overlapping pending surfaces, failed creation and active Vulkan ownership. The [compiler test](../../horizon-wine/tests/check_native_pso.py) covered concurrent workers and fallback. The [recorder test](../../horizon-wine/tests/check_crash_recorder.py) covered timeout and first presentation.

On the next device run check whether the framebuffer failure disappears, compare allocation, pipeline and submission counts, and look for the first swapchain and present. The cause of the system termination remains unconfirmed.

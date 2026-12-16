# Working notes

- [Large private memory releases and gameplay diagnostics in 2706](CORKDECK_GAMEPLAY_2706.md) covers the 21,368-frame Megabonk session and the partial decommit regression.
- [Switch gamepads in Windows Gaming Input, build 2705](CORKDECK_WGI_2705.md) covers the working menu, missing controller discovery and the shared Switch pad provider.
- [WinRT activation in 2704](CORKDECK_WINRT_2704.md) covers the 62-frame Megabonk run, the input plugin exception and Wine's missing WinRT registrations.
- [Vulkan startup before the first frame in 2703](CORKDECK_VULKAN_STARTUP_2703.md) covers the 2702 retest, overlapping GDI paints and native pipeline compilation.
- [Shared Direct3D 11 textures on Switch 2](CORKDECK_D3D11_SHARING_2702.md) covers the Megabonk retest, DXVK capability checks and the remaining hardware check.
- [Suspending workers in alert waits on Switch 2](CORKDECK_ALERT_SUSPEND_2701.md) covers Megabonk's startup stall and the Wine thread context fix in 2701.
- [Managed WoW64 code storage in 2700](CORKDECK_MANAGED_JIT_2700.md) covers the 2699 device trace, staged mappings and worker stack samples.
- [Switch 2 application exit and FEX reservations in 2699](CORKDECK_EXIT_2699.md) covers Noita’s Save and Quit, the managed preset rollback and the JIT allocation replay.
- [WoW64 heap growth and managed translation in 2698](CORKDECK_WOW64_COMMIT_2698.md) covers the second Noita mapping failure and the DroidDeck Stability trial.
- [WoW64 mapping pressure in 2697](CORKDECK_WOW64_POOL_2697.md) covers Noita’s mapping failure, the Celeste retest and shared backing for 32-bit allocations.
- [Process exit, service discovery and DroidDeck .NET settings in 2696](CORKDECK_EXIT_2696.md) covers the 2695 retest and the platform differences.
- [WoW64 memory access and call tracing in 2695](CORKDECK_WOW64_2695.md) covers the 2694 retest, the FEX store regression and the OpenGL fallback.
- [Worker exit and WoW64 OpenGL in 2694](CORKDECK_WORKER_EXIT_2694.md) records the 2693 failures, CPU lifetime fixes and host regression coverage.
- [DroidDeck integration in build 2693](DROIDDECK_MIGRATION_2693.md) covers the paired Wine and FEX update, Steam dependencies, build steps and device verification.
- [DroidDeck runtime review for CorkDeck](DROIDDECK_RUNTIME_REVIEW_2692.md) compares Steam launch paths, Wine and FEX, the three build 2692 crash reports and reusable modules.
- [Reusing upstream Wine and Steam projects on Switch 2](CORKDECK_UPSTREAM_REUSE_20261221.md) tracks changes through 2692, the [source comparison](wine-source-delta.tsv), the [request index](wine-request-paths.tsv) and the remaining local implementations.

These files are investigation notes written during development: experiments, measurements and dead ends, kept for anyone who wants to see why something was done. They describe one console and one work environment at a given date, mention local paths and addresses of that environment, and are not user documentation. Later notes can contradict earlier ones.

For the current state of the project, read the [README](../../README.md), the [release notes](../RELEASE-0.2.md) and [what has been checked](../COMPATIBILITY.md).

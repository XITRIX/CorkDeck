# Suspending workers in alert waits on Switch 2

## Megabonk on 2700

The 16:30:23 report ended after 599 seconds with zero frames. Startup stayed at stage 4, during program and DLL initialization. Unity loaded GameAssembly.dll and baselib.dll. Player.log was empty. There were no Vulkan submissions or presentations. The report records external closure without a native fault.

Six worker handles last entered NtWaitForAlertByThreadId (0x105). The main thread repeatedly called NtGetContextThread (0x9d) followed by NtResumeThread (0x52) at two-second intervals. The server recorded thread 28 as started and suspended with zero context snapshots. It returned STATUS_NOT_SUPPORTED (0xc00000bb) after its two-second deadline. The final progress samples still showed NtSuspendThread (0xfb). The trace identifies the repeated context failure. It does not map every kernel handle to a Wine thread ID.

## Why the wait could stall

The [Switch server](../../dlls/ntdll/unix/horizon.c) signals an FEX suspend doorbell. A worker sleeping in [NtWaitForAlertByThreadId](../../dlls/ntdll/unix/sync.c) is outside the translated instruction loop and outside the server's ordinary wait queue. It could stay there indefinitely without publishing the registers the requester needed.

Build 2701 uses a separate suspension bit in the per-thread alert word. The first suspend wakes a sleeping worker or prevents it from entering the kernel wait. The worker runs a zero-time, non-alertable [server_select](../../dlls/ntdll/unix/server.c) to supply Wine's normal context snapshots and apply updates on resume. The final resume clears only the suspension bit. The alert wait keeps its existing deadline and still requires a genuine alert to return STATUS_ALERTED.

## Verification

The [suspension fixture](../../horizon-wine/tests/check_horizon_suspend.py) runs the server handlers with a sleeping worker and a simulated register snapshot. It checks context retrieval, two levels of suspension, return to the original wait and delivery of a subsequent alert. The [deadline fixture](../../horizon-wine/tests/check_alert_deadlines.py) covers alerts pending before suspension, arriving during suspension and racing timeout or resume. All 108 host checks passed, including two runs of 10,220 Wine synchronization checks.

The hardware retest should check whether the repeated context errors stop, startup advances past stage 4 and a first presentation completes.

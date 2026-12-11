# Dot-source this test helper to stop a process you started with the supplied
# private stop-event name. Returns after a zero-status exit or throws on a
# missing event, failed signal, nonzero exit, or timeout.
function Stop-IsolatedTestHost {
    param([Diagnostics.Process]$Process, [string]$EventName)
    if (!$Process.HasExited) {
        $event = [Threading.EventWaitHandle]::OpenExisting(
            $EventName, [Security.AccessControl.EventWaitHandleRights]::Modify)
        try {
            if (!$event.Set()) { throw "Could not signal $EventName." }
        } finally { $event.Dispose() }
        if (!$Process.WaitForExit(30000)) { throw "Timed out waiting for $EventName (PID $($Process.Id))." }
    }
    if ($Process.ExitCode -ne 0) { throw "Private Host PID $($Process.Id) exited $($Process.ExitCode)." }
}

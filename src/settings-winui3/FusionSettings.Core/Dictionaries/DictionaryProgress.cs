using System;
using System.Threading;

namespace Fusion.Settings.Dictionaries;

// A transfer belongs to the window. Rows can detach and reattach as pages change.
internal sealed class DictionaryProgress(string id) : IDisposable
{
    private readonly CancellationTokenSource cancel = new();
    private readonly CancellationTokenSource pause = new();
    public string Id { get; } = id;
    public bool Installing { get; set; }
    public long Bytes { get; private set; }
    public CancellationToken CancelToken => cancel.Token;
    public CancellationToken PauseToken => pause.Token;
    public event Action<long>? Changed;
    public void Pause() => pause.Cancel();
    public void Cancel() => cancel.Cancel();

    public void Report(long bytes)
    {
        Bytes = bytes;
        Changed?.Invoke(bytes);
    }

    public void Dispose()
    {
        cancel.Dispose();
        pause.Dispose();
    }
}

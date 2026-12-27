using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Ipc;
using Fusion.Settings.Model;
using P = Fusion.Settings.Presentation.PresentationMap;

namespace Fusion.Settings.Workspace;

public sealed partial class SettingsWorkspace
{
    public TraditionalOutput? Output { get; private set; }
    public string OutputNotice { get; private set; } = string.Empty;

    public async Task ReloadOutputAsync(bool discard = false, CancellationToken token = default)
    {
        if ((!discard && Output?.HasChanges == true) || !TryBeginOperation())
            return;
        try { await ReadOutputAsync(token); }
        finally { EndOperation(); }
    }

    private async Task ReadOutputAsync(CancellationToken token)
    {
        var reply = await _client.GetConfigAsync(TraditionalOutput.Uri, token);
        if (reply.IsOk && TraditionalOutput.Read(reply.Value!.Values) is { } output)
        {
            Output = output;
            OutputNotice = output.Problem;
        }
        else
        {
            NoteIfConnectionLost(reply);
            if (Output != null)
                Output.RequiresReload = true;
            OutputNotice = reply.IsOk ? P.OutputUnavailable : Describe(reply.Status, reply.Error);
        }
        Raise(nameof(HasChanges));
    }

    public void EditOutput(bool enabled, int index)
    {
        if (IsBusy || Output is not { RequiresReload: false } draft ||
            index < 0 || index >= draft.Profiles.Length)
            return;
        draft.Enabled = enabled;
        draft.Profile = index;
        draft.Repair = draft.Problem.Length > 0;
        Raise(nameof(HasChanges));
    }

    private async Task<SaveOutcome> SaveOutputAsync(TraditionalOutput draft, CancellationToken token)
    {
        if (draft.RequiresReload)
            return new(OutputNotice, false);
        var result = await _client.SetConfigAsync(TraditionalOutput.Uri, draft.Update(), token);
        if (result.IsOk && TraditionalOutput.Read(result.Value!.Values) is { } saved)
        {
            Output = saved;
            OutputNotice = saved.Problem;
            MarkConnected();
            Raise(nameof(HasChanges));
            return new(P.Traditional + "：" + (saved.Problem.Length == 0 ? "已保存。" : saved.Problem), false);
        }
        if (result.Status == SettingsStatus.Busy)
            return new(WaitingText(result.Error), !NoteBusyIncarnation(result.HostIncarnation));
        NoteIfConnectionLost(result);
        draft.RequiresReload = result.IsOk ||
            result.Status is SettingsStatus.Conflict or SettingsStatus.Indeterminate;
        OutputNotice = result.Status == SettingsStatus.Conflict ? P.OutputConflict :
            result.Status == SettingsStatus.Invalid ? P.OutputUnavailable :
            Describe(result.IsOk ? SettingsStatus.Indeterminate : result.Status, result.Error);
        return new(P.Traditional + "：" + OutputNotice, false);
    }
}

using System;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Ipc;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;

namespace Fusion.Settings.Workspace;

public sealed partial class SettingsWorkspace
{
    private const string ApplicationSavePage = PresentationMap.Applications;
    public ApplicationDraft? Applications { get; private set; }
    public string ApplicationNotice { get; private set; } = string.Empty;

    public bool EditApplicationOptions(bool enabled, bool firstOnly) =>
        EditApplications(draft =>
        {
            draft.Enabled = enabled;
            draft.FirstOnly = firstOnly;
        });

    public bool SetApplication(string name, ApplicationState? state) =>
        EditApplications(draft => draft.Set(name, state));

    private bool EditApplications(Action<ApplicationDraft> edit)
    {
        if (IsBusy || Applications is not { } draft)
            return false;
        edit(draft);
        draft.InvalidName = null;
        if (!draft.RequiresReload)
            ApplicationNotice = string.Empty;
        Raise(nameof(HasChanges));
        return true;
    }

    public async Task<bool> ReloadApplicationsAsync(bool discard = false,
        CancellationToken token = default)
    {
        if ((!discard && Applications?.HasChanges == true) || !TryBeginOperation())
            return false;
        try
        {
            return await ReadApplicationsAsync(token);
        }
        finally
        {
            EndOperation();
        }
    }

    private async Task<bool> ReadApplicationsAsync(CancellationToken token)
    {
        var policy = await _client.GetConfigAsync(ApplicationCodec.PolicyUri, token);
        if (!policy.IsOk)
        {
            NoteIfConnectionLost(policy);
            ApplicationNotice = Describe(policy.Status, policy.Error);
            return false;
        }
        var recent = await _client.GetConfigAsync(ApplicationCodec.RecentUri, token);
        if (!recent.IsOk || policy.HostIncarnation != recent.HostIncarnation ||
            !ApplicationCodec.TryRecent(recent.Value!.Values, out var names) ||
            ApplicationDraft.Read(policy.Value!, names) is not { } draft)
        {
            NoteIfConnectionLost(recent);
            ApplicationNotice = recent.IsOk ? PresentationMap.ApplicationUnavailable :
                Describe(recent.Status, recent.Error);
            return false;
        }
        Applications = draft;
        ApplicationNotice = string.Empty;
        Raise(nameof(HasChanges));
        return true;
    }

    private async Task<SaveOutcome> SaveApplicationsAsync(ApplicationDraft draft, CancellationToken token)
    {
        SaveOutcome Notice(string message, bool retry = false)
        {
            ApplicationNotice = message;
            return new(PresentationMap.Applications + "：" + message, retry);
        }

        if (draft.RequiresReload)
            return Notice(ApplicationNotice);
        var update = ApplicationCodec.Update(draft.Baseline, draft.Submitted);
        var result = await _client.SetConfigAsync(ApplicationCodec.PolicyUri, update, token);
        if (result.IsOk && ApplicationDraft.Read(result.Value!, draft.Recent.ToArray()) is { } saved)
        {
            Applications = saved;
            MarkConnected();
            Raise(nameof(HasChanges));
            return Notice(PresentationMap.ApplicationSaved);
        }
        if (result.Status == SettingsStatus.Invalid)
        {
            draft.Refused(result.Error);
            return Notice(PresentationMap.InvalidApplication);
        }
        if (result.Status == SettingsStatus.Busy)
            return Notice(WaitingText(result.Error), !NoteBusyIncarnation(result.HostIncarnation));
        NoteIfConnectionLost(result);
        draft.RequiresReload = result.IsOk ||
            result.Status is SettingsStatus.Conflict or SettingsStatus.Indeterminate;
        return Notice(result.Status == SettingsStatus.Conflict ? PresentationMap.ApplicationConflict :
            Describe(result.IsOk ? SettingsStatus.Indeterminate : result.Status, result.Error));
    }
}

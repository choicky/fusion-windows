using System;
using System.Threading.Tasks;
using Fusion.Settings.Backup;

namespace Fusion.Settings.Workspace;

public sealed partial class SettingsWorkspace
{
    internal bool InBackup { get; private set; }

    internal async Task<BackupResult> RunBackupAsync(Func<BackupResult> action)
    {
        if (HasChanges || !TryBeginOperation())
            throw new InvalidOperationException();
        try
        {
            InBackup = true;
            Report("正在处理个人数据，请稍候…");
            return await Task.Run(action).ConfigureAwait(true);
        }
        finally
        {
            InBackup = false;
            EndOperation();
        }
    }
}

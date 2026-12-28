using System;
using System.IO;
using System.Linq;
using System.Net.Http;
using System.Text.Json;
using System.Threading.Tasks;
using Fusion.Settings.Client;
using Fusion.Settings.Dictionaries;
using Fusion.Settings.Model;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Services;

/// <summary>Both dictionary pages share the same Host replies, verified catalog, and private cache.</summary>
internal sealed class DictionaryPageSession
{
    private static readonly HttpClient Http = new();
    private readonly string cacheRoot = Path.Combine(
        Environment.GetEnvironmentVariable("LOCALAPPDATA") ??
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "FusionSettings", "DictionaryCache");

    private readonly Action<string> reportStatus;

    public DictionaryPageSession(string endpoint, Action<string> reportStatus)
    {
        this.reportStatus = reportStatus;
        Client = new SettingsClient(endpoint, TimeSpan.FromSeconds(60));
        string catalogPath = Path.Combine(AppContext.BaseDirectory, "dictionary-catalog", "index.json");
        try
        {
            using var manifest = JsonDocument.Parse(File.ReadAllText(Path.Combine(PackageRoot, "package.json")));
            var release = manifest.RootElement.GetProperty("dictionaryRelease");
            string pin = release.GetProperty("indexSha256").GetString() ??
                throw new InvalidOperationException("The package does not specify the catalog SHA-256.");
            Catalog = DictionaryCatalog.Load(catalogPath, typeof(DictionaryPageSession).Assembly.GetName().Version!, pin);
            if (Catalog.Error != CatalogError.None)
                return;

            ReleaseTag = release.GetProperty("tag").GetString()!;
            Downloader = new DictionaryDownloader(Http, release.GetProperty("repository").GetString()!,
                ReleaseTag, cacheRoot);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException
            or InvalidOperationException or System.Collections.Generic.KeyNotFoundException or UriFormatException)
        {
            Catalog = new(Array.Empty<DictionaryCatalogEntry>(), CatalogError.Unreadable, ex.Message);
            Report("无法读取词库下载配置。", InfoBarSeverity.Error);
        }
    }

    public static string PackageRoot => Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", ".."));
    public ScelConversion NewScelConversion() => new(PackageRoot, cacheRoot);
    public SettingsClient Client { get; }
    internal string? ReleaseTag { get; }
    public CatalogResult Catalog { get; }
    public DictionaryDownloader? Downloader { get; }
    public DictionaryList? Installed { get; private set; }
    public bool ListAvailable { get; private set; }
    public bool Busy { get; private set; }
    public event Action? Changed;
    private InfoBar Result { get; set; } = new() { IsClosable = true };

    public InfoBar CreateResultBar()
    {
        Result = new InfoBar { IsClosable = true, Message = Result.Message,
            Severity = Result.Severity, IsOpen = Result.IsOpen };
        Result.Visibility = Result.IsOpen ? Microsoft.UI.Xaml.Visibility.Visible : Microsoft.UI.Xaml.Visibility.Collapsed;
        Result.RegisterPropertyChangedCallback(InfoBar.IsOpenProperty, (sender, _) =>
        {
            var bar = (InfoBar)sender;
            bar.Visibility = bar.IsOpen ? Microsoft.UI.Xaml.Visibility.Visible : Microsoft.UI.Xaml.Visibility.Collapsed;
        });
        return Result;
    }

    public async Task RunAsync(Func<Task> action)
    {
        if (Busy)
            return;
        Busy = true;
        try
        {
            try
            {
                Changed?.Invoke();
                await action();
            }
            finally
            {
                Busy = false;
                Changed?.Invoke();
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            Report(ex.Message, InfoBarSeverity.Error);
        }
        catch (Exception ex)
        {
            // The Host may already have applied part of the request.
            Trace.WriteFailure("dictionary operation", ex);
            Report("操作时出错了。请点“重新加载”查看词库的实际状态。", InfoBarSeverity.Error);
        }
    }

    public Task RefreshAsync(bool reload = false) => RunAsync(async () =>
    {
        var result = reload
            ? await Client.ReloadDictionariesAsync(default)
            : await Client.ListDictionariesAsync(default);
        if (!Apply(result, reload ? "已重新加载词库。" : null))
            ListAvailable = false;
    });

    public bool Apply(SettingsResult<DictionaryList> result, string? message = null)
    {
        if (result.Status == SettingsStatus.Ok && result.Value is { } list)
        {
            Installed = list;
            ListAvailable = true;
            if (message != null)
                Report(message, InfoBarSeverity.Success);
            return true;
        }

        Report(SettingsWorkspace.Describe(result.Status, result.Error), InfoBarSeverity.Error);
        return false;
    }

    public void ApplyImport(SettingsResult<DictionaryImport> result, DictionaryCatalogEntry? entry)
    {
        if (result.Status != SettingsStatus.Ok || result.Value is not { } import)
        {
            Report(SettingsWorkspace.Describe(result.Status, result.Error), InfoBarSeverity.Error);
            return;
        }

        Installed = import.List;
        ListAvailable = true;
        Report($"已导入 {import.Entry.Name}（{import.Entry.SizeLabel}）。", InfoBarSeverity.Success);
        var catalogEntry = entry ?? Catalog.Entries.FirstOrDefault(item =>
            string.Equals(item.Id, import.Entry.Name, StringComparison.OrdinalIgnoreCase));
        if (catalogEntry != null)
            WriteReceipt(catalogEntry.Id, "installed", entry?.ArtifactHash ?? "manual");
    }

    public bool IsCatalogEntry(string name) => Catalog.Entries.Any(entry =>
        string.Equals(name, entry.Id, StringComparison.OrdinalIgnoreCase));

    public DictionaryProgress? Active { get; private set; }

    public void SetActive(DictionaryProgress? progress)
    {
        Active = progress;
        Changed?.Invoke();
    }

    public DictionaryTransfer TransferFor(DictionaryCatalogEntry entry)
    {
        if (Active?.Id == entry.Id)
            return DictionaryTransfer.Active;
        if (Downloader?.HasPendingInstall(entry) == true)
            return DictionaryTransfer.PendingInstall;
        return Downloader?.GetPausedBytes(entry) > 0 ? DictionaryTransfer.Paused : DictionaryTransfer.Idle;
    }

    public DictionaryEntry? FindInstalled(DictionaryCatalogEntry entry) =>
        Installed?.Entries.FirstOrDefault(item => item.IsUser &&
            string.Equals(item.Name, entry.Id, StringComparison.OrdinalIgnoreCase));

    public bool LicenseAccepted(DictionaryCatalogEntry entry) => string.Equals(
        ReadReceipt(entry.Id, "license"), entry.LicenseHash, StringComparison.OrdinalIgnoreCase);

    public void AcceptLicense(DictionaryCatalogEntry entry) =>
        WriteReceipt(entry.Id, "license", entry.LicenseHash);

    public string? InstalledHash(DictionaryCatalogEntry entry) => ReadReceipt(entry.Id, "installed");

    public void Report(string message, InfoBarSeverity severity = InfoBarSeverity.Informational)
    {
        Result.Severity = severity;
        Result.Message = message;
        Result.IsOpen = true;
        reportStatus(message);
    }

    private string? ReadReceipt(string id, string kind)
    {
        try
        {
            return File.ReadAllText(Path.Combine(cacheRoot, $"{id}.{kind}"));
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return null;
        }
    }

    private void WriteReceipt(string id, string kind, string value)
    {
        try
        {
            Directory.CreateDirectory(cacheRoot);
            File.WriteAllText(Path.Combine(cacheRoot, $"{id}.{kind}"), value);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            Report("词库操作已完成，但无法保存本机记录。", InfoBarSeverity.Warning);
        }
    }
}

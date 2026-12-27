using System;
using System.IO;
using System.Text.Json;

namespace Fusion.Settings.Workspace;

/// <summary>Reads the packaged build identifier, with the assembly identifier for development builds.</summary>
public static class BuildVersion
{
    public static string Read(string appDirectory, string assemblyVersion)
    {
        try
        {
            using var manifest = JsonDocument.Parse(File.ReadAllText(
                Path.Combine(appDirectory, "..", "..", "package.json")));
            if (manifest.RootElement.ValueKind == JsonValueKind.Object &&
                manifest.RootElement.TryGetProperty("version", out var version) &&
                version.ValueKind == JsonValueKind.String && version.GetString() is { } buildVersion)
                return buildVersion;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException)
        {
            return assemblyVersion;
        }

        return assemblyVersion;
    }
}

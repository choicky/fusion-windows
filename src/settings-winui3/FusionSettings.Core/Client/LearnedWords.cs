using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Ipc;
using Fusion.Settings.Model;

namespace Fusion.Settings.Client;

internal enum WordAction : byte { Add, Change, Remove }
internal sealed record LearnedWord(string Reading, string Word);
internal sealed record WordPage(uint Total, ulong Revision, IReadOnlyList<LearnedWord> Rows);

public sealed partial class SettingsClient
{
    internal Task<SettingsResult<WordPage>> SearchWordsAsync(string query, uint offset, uint limit,
        ulong revision = 0)
    {
        var request = new ProtoWriter();
        if (!request.Text(query))
            return Task.FromResult(SettingsResult.Failure<WordPage>(SettingsStatus.Invalid, "length"));
        request.U32(offset);
        request.U32(limit);
        request.U64(revision);
        return RunAsync<WordPage>(MessageType.SettingsSearchWordsRequest, request.ToArray(),
            MessageType.SettingsSearchWordsResponse, Decode, false, CancellationToken.None,
            allowConflict: true);

        bool Decode(ProtoReader reader, out WordPage value)
        {
            value = null!;
            if (!reader.TryU32(out var total) || total < offset || !reader.TryU64(out var cursor) ||
                cursor == 0 || (revision != 0 && revision != cursor))
                return false;
            var rows = new List<LearnedWord>();
            while (!reader.AtEnd)
            {
                if (rows.Count >= limit || rows.Count >= total - offset ||
                    !reader.TryString(out var reading) || !reader.TryString(out var word))
                    return false;
                rows.Add(new(reading, word));
            }
            value = new(total, cursor, rows);
            return rows.Count != 0 || offset == total;
        }
    }

    internal Task<SettingsResult<bool>> EditWordAsync(WordAction action, LearnedWord entry,
        string replacement = "")
    {
        var request = new ProtoWriter();
        request.U8((byte)action);
        if (!request.Text(entry.Reading) || !request.Text(entry.Word) || !request.Text(replacement))
            return Task.FromResult(SettingsResult.Failure<bool>(SettingsStatus.Invalid, "length"));
        return RunAsync<bool>(MessageType.SettingsEditWordRequest, request.ToArray(),
            MessageType.SettingsEditWordResponse, static (ProtoReader reader, out bool ok) => ok = reader.AtEnd,
            true, CancellationToken.None, allowConflict: true);
    }

    // A change between pages must not publish a partial or mixed export.
    internal async Task<SettingsResult<uint>> ExportWordsAsync(string destination)
    {
        var temp = Path.Combine(Path.GetDirectoryName(destination)!, Path.GetRandomFileName());
        bool created = false;
        try
        {
            uint count = 0;
            ulong revision = 0;
            ulong incarnation;
            await using (var stream = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                created = true;
                await using var output = new StreamWriter(stream, new UTF8Encoding(false));
                WordPage page;
                do
                {
                    var result = await SearchWordsAsync("", count, uint.MaxValue, revision).ConfigureAwait(false);
                    if (!result.IsOk)
                        return SettingsResult.Failure<uint>(result.Status, result.Error);
                    page = result.Value!;
                    revision = page.Revision;
                    incarnation = result.HostIncarnation;
                    foreach (var row in page.Rows)
                        await output.WriteLineAsync($"{row.Word}\t{row.Reading}").ConfigureAwait(false);
                    count += (uint)page.Rows.Count;
                } while (count < page.Total);
            }
            File.Move(temp, destination, overwrite: true);
            created = false;
            return SettingsResult.Ok(count, incarnation);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException)
        {
            return SettingsResult.Failure<uint>(SettingsStatus.Error, "export");
        }
        finally
        {
            if (created)
            {
                try { File.Delete(temp); }
                catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { }
            }
        }
    }
}

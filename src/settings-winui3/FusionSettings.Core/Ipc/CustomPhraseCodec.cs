using System;
using System.Collections.Generic;
using System.Text;
using Fusion.Settings.Model;

namespace Fusion.Settings.Ipc;

internal static class CustomPhraseCodec
{
    private static readonly UTF8Encoding StrictUtf8 = new(false, true);
    internal static byte[] EncodeSave(string revision, IReadOnlyList<CustomPhraseRow> rows)
    {
        var writer = new ProtoWriter();
        if (revision.Length != WireLimits.CustomPhraseRevisionLength || !writer.Text(revision) ||
            rows.Count > WireLimits.MaxCustomPhraseRows)
        {
            throw new ArgumentException("The custom phrase request exceeds the wire bounds.");
        }

        writer.U32((uint)rows.Count);
        foreach (var row in rows)
        {
            if (StrictUtf8.GetByteCount(row.Key) > WireLimits.MaxStringLength ||
                StrictUtf8.GetByteCount(row.Value) > WireLimits.MaxStringLength ||
                !writer.Text(row.Key) || !writer.Text(row.Value) || row.Order <= 0)
                throw new ArgumentException("A custom phrase field exceeds the wire bounds.");
            writer.U32((uint)row.Order);
            writer.U8(row.Enabled ? (byte)1 : (byte)0);
            if (writer.Length > WireLimits.MaxSettingsPayload)
                throw new ArgumentException("The custom phrase request exceeds the payload bound.");
        }
        return writer.ToArray();
    }

    internal static bool TryDecodeSnapshot(ProtoReader reader, out CustomPhraseSnapshot snapshot)
    {
        snapshot = null!;
        if (!reader.TryString(out var revision) || revision.Length != WireLimits.CustomPhraseRevisionLength ||
            !reader.TryU8(out var noncanonical) || noncanonical > 1 ||
            !reader.TryU32(out var count) || count > WireLimits.MaxCustomPhraseRows)
        {
            return false;
        }

        var rows = new List<CustomPhraseRow>((int)count);
        for (uint index = 0; index < count; ++index)
        {
            if (!reader.TryString(out var key) || !reader.TryString(out var value) ||
                !reader.TryU32(out var order) || order is 0 or > int.MaxValue ||
                !reader.TryU8(out var enabled) || enabled > 1)
            {
                return false;
            }
            rows.Add(new CustomPhraseRow(key, (int)order, value, enabled == 1));
        }
        if (!reader.AtEnd)
            return false;

        snapshot = new CustomPhraseSnapshot(revision, rows.AsReadOnly(), noncanonical == 1);
        return true;
    }
}

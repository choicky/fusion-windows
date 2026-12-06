using System;
using System.Collections.Generic;
using System.Text;
using Fusion.Settings.Model;

namespace Fusion.Settings.Ipc;

/// <summary>
/// QuickPhrase set messages, mirroring the Host's encoders in settings_protocol.hpp.
/// Both ends bound entries and encoded bytes; neither truncates a set.
/// </summary>
internal static class QuickPhraseCodec
{
    private static readonly UTF8Encoding StrictUtf8 = new(false, true);

    private const byte FlagUserCopy = 0x01;
    private const byte FlagInstalled = 0x02;
    private const byte FlagEnabled = 0x04;
    private const byte FlagToggleable = 0x08;

    internal static byte[] EncodeName(string name)
    {
        var writer = new ProtoWriter();
        if (!writer.Text(name))
        {
            throw new ArgumentException("The quick phrase set name exceeds the wire bound.");
        }

        return writer.ToArray();
    }

    internal static byte[] EncodeSetEnabled(string name, bool enabled)
    {
        var writer = new ProtoWriter();
        if (!writer.Text(name))
        {
            throw new ArgumentException("The quick phrase set name exceeds the wire bound.");
        }

        writer.U8(enabled ? (byte)1 : (byte)0);
        return writer.ToArray();
    }

    internal static byte[] EncodeSave(string name, string revision,
                                      IReadOnlyList<QuickPhraseEntry> entries)
    {
        var writer = new ProtoWriter();
        if (revision.Length != WireLimits.QuickPhraseRevisionLength || !writer.Text(name) ||
            !writer.Text(revision) || entries.Count > WireLimits.MaxQuickPhraseEntries)
        {
            throw new ArgumentException("The quick phrase request exceeds the wire bounds.");
        }

        writer.U32((uint)entries.Count);
        foreach (var entry in entries)
        {
            if (StrictUtf8.GetByteCount(entry.Keyword) > WireLimits.MaxStringLength ||
                StrictUtf8.GetByteCount(entry.Phrase) > WireLimits.MaxStringLength ||
                !writer.Text(entry.Keyword) || !writer.Text(entry.Phrase))
            {
                throw new ArgumentException("A quick phrase field exceeds the wire bounds.");
            }

            if (writer.Length > WireLimits.MaxQuickPhrasePayload)
            {
                throw new ArgumentException("The quick phrase request exceeds the payload bound.");
            }
        }

        return writer.ToArray();
    }

    internal static bool TryDecodeSetList(ProtoReader reader, out QuickPhraseSetList list)
    {
        list = null!;
        if (!reader.TryU32(out var count) || count > WireLimits.MaxSettingsMapEntries)
        {
            return false;
        }

        var sets = new List<QuickPhraseSet>((int)count);
        for (uint index = 0; index < count; ++index)
        {
            if (!reader.TryString(out var name) || !reader.TryU8(out var flags) ||
                (flags & ~(FlagUserCopy | FlagInstalled | FlagEnabled | FlagToggleable)) != 0 ||
                !reader.TryU32(out var entries))
            {
                return false;
            }

            sets.Add(new QuickPhraseSet(name, (flags & FlagUserCopy) != 0,
                (flags & FlagInstalled) != 0, (flags & FlagEnabled) != 0,
                (flags & FlagToggleable) != 0, (int)entries));
        }

        if (!reader.AtEnd)
            return false;

        list = new QuickPhraseSetList(sets.AsReadOnly());
        return true;
    }

    internal static bool TryDecodeSnapshot(ProtoReader reader, out QuickPhraseSnapshot snapshot)
    {
        snapshot = null!;
        if (!reader.TryString(out var revision) || revision.Length != WireLimits.QuickPhraseRevisionLength ||
            !reader.TryU8(out var noncanonical) || noncanonical > 1 ||
            !reader.TryU8(out var userCopy) || userCopy > 1 ||
            !reader.TryU32(out var skipped) ||
            !reader.TryU32(out var count) || count > WireLimits.MaxQuickPhraseEntries)
        {
            return false;
        }

        var entries = new List<QuickPhraseEntry>((int)count);
        for (uint index = 0; index < count; ++index)
        {
            if (!reader.TryString(out var keyword) || !reader.TryString(out var phrase))
            {
                return false;
            }

            entries.Add(new QuickPhraseEntry(keyword, phrase));
        }

        if (!reader.AtEnd)
            return false;

        snapshot = new QuickPhraseSnapshot(revision, entries.AsReadOnly(), (int)skipped,
                                           noncanonical == 1, userCopy == 1);
        return true;
    }
}

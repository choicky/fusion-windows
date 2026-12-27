using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Client;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;

namespace Fusion.Settings.Tests;

internal static class OptionInventoryTests
{
    internal static async Task ExportAsync(string endpoint, string destination)
    {
        var client = new SettingsClient(endpoint);
        var views = new[]
        {
            (SettingsWorkspace.PinyinUri, OptionDomain.Pinyin),
            (SettingsWorkspace.ShuangpinUri, OptionDomain.Pinyin),
            (SettingsWorkspace.GlobalUri, OptionDomain.Global),
            (SettingsWorkspace.PresentationUri, OptionDomain.Presentation),
            (SettingsWorkspace.PunctuationOptionsUri, OptionDomain.Punctuation),
        };
        var inventory = new SortedSet<string>(StringComparer.Ordinal);
        foreach (var (uri, domain) in views)
        {
            var reply = await client.GetConfigAsync(uri, CancellationToken.None).ConfigureAwait(false);
            if (reply.Status != SettingsStatus.Ok || reply.Value is not { RootType: { } root } schema)
            {
                throw new InvalidOperationException($"Unable to export schema for {uri}: {reply.Status}.");
            }

            Visit(root, domain, string.Empty, schema, inventory);
        }

        await File.WriteAllLinesAsync(destination, inventory).ConfigureAwait(false);
    }

    private static void Visit(ConfigType type, OptionDomain domain, string prefix, SettingsSnapshot schema,
        SortedSet<string> inventory)
    {
        foreach (var option in type.Options)
        {
            if (option.IsNested)
            {
                var nested = schema.Types.Single(child => child.Name == option.Type);
                var fuzzy = domain == OptionDomain.Pinyin && option.Name == "Fuzzy";
                Visit(nested, fuzzy ? OptionDomain.Fuzzy : domain, fuzzy ? string.Empty : prefix + option.Name + "/",
                    schema, inventory);
                continue;
            }

            inventory.Add($"{domain}\t{prefix}{option.Name}\t{option.Type}");
        }
    }

    internal static void Run()
    {
        Harness.Section("settings placements: invalid registry declarations and packaged Host coverage");
        var key = new PresentedOptionKey(OptionDomain.Pinyin, "PageSize");
        var missing = new PresentedOptionKey(OptionDomain.Pinyin, "Missing");
        var primary = new PrimaryOptionPlacement(key, new("input", "Candidates", 10, "Count"));
        var secondary = new SecondaryOptionPlacement(key, new("appearance", "Window", 10));
        var entries = new[] { "input", "appearance" };

        static bool Rejects(Action create)
        {
            try
            {
                create();
                return false;
            }
            catch (ArgumentException)
            {
                return true;
            }
        }

        Harness.Check(Rejects(() => new PresentationRegistry(entries, new[] { primary, primary })),
            "an option cannot declare two primary placements");
        Harness.Check(Rejects(() => new PresentationRegistry(entries, Array.Empty<PrimaryOptionPlacement>(),
            new[] { secondary })), "a secondary cannot exist without a primary");
        Harness.Check(Rejects(() => new PresentationRegistry(entries, new[] { primary },
            new[] { secondary with { Key = missing } })), "a secondary must reference an option in the registry");
        Harness.Check(Rejects(() => new PresentationRegistry(entries, new[] { primary },
            new[] { secondary with { Placement = new("missing", "Window", 10) } })),
            "a secondary must reference an existing entry");

        var file = Path.Combine(AppContext.BaseDirectory, "TestData", "settings-option-inventory.tsv");
        var keys = File.ReadAllLines(file).Select(line => line.Split('\t'))
            .Select(fields => new PresentedOptionKey(Enum.Parse<OptionDomain>(fields[0]), fields[1])).ToArray();
        Harness.Check(keys.Length > 0 && keys.Length == keys.Distinct().Count(), "inventory has distinct option keys");
        var pageNames = new[]
        {
            PresentationMap.PageInput, PresentationMap.PageAppearance, PresentationMap.PageMixed,
            PresentationMap.PageAuxiliary, PresentationMap.PageDictionaries, PresentationMap.PagePhrases,
            PresentationMap.PageKeys, PresentationMap.PageBackup, PresentationMap.PageAbout,
        };
        var rendered = pageNames.SelectMany(page => PresentationMap.RowsFor(page, keys)).ToLookup(row => row.Key);
        foreach (var keyFromHost in keys)
        {
            var unsupportedOption = PresentationMap.Unsupported.Any(item => item.Key == keyFromHost);
            if (keyFromHost.Domain == OptionDomain.Fuzzy)
            {
                var label = PresentationMap.Find(keyFromHost)?.Primary.Label;
                Harness.Check(label?.Any(character => character is >= '\u4e00' and <= '\u9fff') == true,
                    $"packaged fuzzy option {keyFromHost.Name} has a Chinese label");
            }
            Harness.Check(PresentationMap.Covers(keyFromHost), $"packaged Host option is reachable: {keyFromHost}");
            Harness.CheckEqual(unsupportedOption ? 0 : 1, rendered[keyFromHost].Count(row => !row.IsSecondary),
                $"packaged Host option has one reachable primary or is unsupported: {keyFromHost}");
        }

        var future = new PresentedOptionKey(OptionDomain.Global, "Behavior/Future");
        var fallback = PresentationMap.RowsFor(PresentationMap.PageInput, new[] { future }).Single();
        Harness.CheckEqual(PresentationMap.Other, fallback.Placement.Section, "new input options appear under 高级 → 其他设置");
        var unsupported = new PresentedOptionKey(OptionDomain.Global, "Behavior/ShowInputMethodInformation");
        Harness.Check(!PresentationMap.RowsFor(PresentationMap.PageInput, new[] { unsupported }).Any(),
            "unsupported notification settings are never offered on Input");

        Harness.Check(!PresentationMap.Covers(new((OptionDomain)(-1), "Test")),
            "an option with no known entry does not count as covered");
    }
}

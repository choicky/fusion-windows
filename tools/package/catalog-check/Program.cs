using System.Text.Json;
using Fusion.Settings.Dictionaries;

if (args is ["--english-count", var lexicon, var manifest])
{
    try
    {
        using var expected = JsonDocument.Parse(File.ReadAllText(manifest));
        int entries = expected.RootElement.GetProperty("entries").GetInt32();
        int actual = EnglishLexicon.CountEntries(lexicon);
        if (entries != actual)
        {
            Console.Error.WriteLine($"English lexicon entry count mismatch. Packaged: {actual}; pinned: {entries}.");
            return 1;
        }
        Console.WriteLine($"English lexicon entry count verified: {actual}");
        return 0;
    }
    catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException
        or KeyNotFoundException or InvalidOperationException or FormatException)
    {
        Console.Error.WriteLine($"English lexicon entry count could not be checked: {ex.Message}");
        return 1;
    }
}

if (args.Length != 2 || !Version.TryParse(args[1], out var version))
{
    Console.Error.WriteLine("Usage: CatalogCheck INDEX PRODUCT_VERSION");
    return 2;
}

var result = DictionaryCatalog.Load(args[0], version);
if (result.Error == CatalogError.None)
    return 0;

Console.Error.WriteLine($"Dictionary catalog {result.Error}: {result.Detail}");
return 1;

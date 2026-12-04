using Fusion.Settings.Dictionaries;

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

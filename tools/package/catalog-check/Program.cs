using Fusion.Settings.Dictionaries;

if (args.Length != 2)
{
    Console.Error.WriteLine("Usage: CatalogCheck INDEX SHA256SUMS");
    return 2;
}

var result = DictionaryCatalog.Load(args[0], args[1]);
if (result.Error == CatalogError.None)
    return 0;

Console.Error.WriteLine($"Dictionary catalog {result.Error}: {result.Detail}");
return 1;

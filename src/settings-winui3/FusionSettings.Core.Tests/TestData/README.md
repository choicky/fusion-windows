# Packaged settings option inventory

`settings-option-inventory.tsv` records the configuration domain, option path and
type for the Pinyin, Shuangpin, global and candidate-presentation schemas of the
published Windows `v0.1.1` Host (`f6ffb92`). The two input-method schemas describe
one stored configuration, so shared keys appear once. The punctuation editor has
its own structured row model and tests. The inventory contains schema identities
only.

From the repository root, with the verified package extracted:

```powershell
& .\src\settings-winui3\FusionSettings.Core.Tests\TestData\Export-OptionInventory.ps1 `
    -PackageDir <extracted-v0.1.1-package> -ScratchDir <task-scratch-directory>
```

The exporter reads through the normal Core client on a unique named pipe, starts
the package Host with user-path access disabled and stops that same instance
after export.

# Called only from R68, after package identity and known-folder checks.
function Test-TraditionalMatrix {
    $exe = Resolve-Input (Join-Path $mirror 'bin\stage4a.exe') 'Leaf'
    $utf8 = New-Object Text.UTF8Encoding($false)
    function Invoke-OutputCase($mode, $index, $fixture) {
        $label = "traditional-$index-$mode"
        $pipe = New-PrivatePipe $label
        $fusionBySuite[$label] = @{}
        $fusionBySuite[$label][$contract.Fixtures.Stage4aPipe] = $pipe
        $result = Invoke-WithHost $label $fixture $pipe {
            Invoke-Child $label $exe @('traditional', $mode, "$index") $fixture
        }
        Assert-ChildPassed $result $label
    }
    if ($TraditionalBaseline) {
        $product = $packageRoot
        $baseCopy = Join-Path $runRoot 'baseline-copy'
        Copy-Item -LiteralPath (Resolve-Input $TraditionalBaseline 'Container') -Destination $baseCopy -Recurse
        $base = Get-Content -LiteralPath (Join-Path $baseCopy 'package.json') -Raw | ConvertFrom-Json
        Write-RunLog "Traditional timing baseline $($base.sourceCommit)"
        foreach ($round in 0..5) {
            $modes = @('base', 'off', 'on')
            foreach ($i in 0..2) {
                $name = $modes[($i + $round) % 3]
                $packageRoot = if ($name -eq 'base') { $baseCopy } else { $product }
                $label = "traditional-$round-bench-$name"
                $fixture = New-Profile $label
                Assert-ChildPassed (Invoke-Child "$label-probe" $winPS $probeArgs $fixture) "$label-probe"
                Invoke-OutputCase "bench-$name" $round $fixture
            }
        }
        $packageRoot = $product
    }
    foreach ($index in 0..3) {
        foreach ($mode in 'off', 'on', 'restart') {
            $label = "traditional-$index-$mode"
            $fixture = New-Profile $label
            Assert-ChildPassed (Invoke-Child "$label-probe" $winPS $probeArgs $fixture) "$label-probe"
            $data = Join-Path $runRoot "$label\AppData\Roaming\Fcitx5\pinyin"
            $null = New-Item -ItemType Directory -Path $data
            [IO.File]::WriteAllText((Join-Path $data 'customphrase'), "cs,1=软件内存`n", $utf8)
            if ($mode -eq 'restart') { Invoke-OutputCase 'prepare' $index $fixture }
            Invoke-OutputCase $mode $index $fixture
            $files = @{}
            foreach ($file in 'user.dict', 'user.history', 'customphrase', 'mixed_english_user.tsv') {
                $path = Join-Path $data $file
                if ($file -eq 'mixed_english_user.tsv') {
                    $lines = [IO.File]::ReadAllLines($path)
                    if ($lines.Length -lt 2) { throw 'No English learning' }
                    $files[$file] = ($lines -creplace '^(\S+\t\d+\t)\d+\t\d+\t', '$1') -join "`n"
                } else {
                    $files[$file] = (Get-FileHash -LiteralPath $path).Hash
                }
                if ($mode -ne 'off' -and $off[$file] -cne $files[$file]) {
                    throw "$label learning mismatch in $file"
                }
            }
            if ($mode -eq 'off') { $off = $files }
        }
        $summary.Add("traditional standard $index selections=18/18 learning=8/8")
    }
    # Use only a copied package for destructive fixtures. Dynamic scope keeps
    # Invoke-WithHost on this copy until this function returns.
    $copy = Join-Path $runRoot 'traditional-copy'
    Copy-Item -LiteralPath $packageRoot -Destination $copy -Recurse
    $packageRoot = $copy
    $file = (Select-String -LiteralPath (Join-Path $repo 'src\fcitx\traditional_profiles.inc') -Pattern '^\{"([^"]+)"')[0].Matches[0].Groups[1].Value
    foreach ($case in 'invalid', 'shadow', 'missing', 'broken') {
        $label = "traditional-$case"
        $fixture = New-Profile $label
        Assert-ChildPassed (Invoke-Child "$label-probe" $winPS $probeArgs $fixture) "$label-probe"
        $roaming = Join-Path $runRoot "$label\AppData\Roaming"
        $conf = Join-Path $roaming 'Fcitx5\config\fcitx5\conf'
        $null = New-Item -ItemType Directory -Path $conf
        $config = Join-Path $conf 'chttrans.conf'
        $selected = if ($case -eq 'invalid') { 'unknown.json' } else { $file }
        [IO.File]::WriteAllText($config, "Engine=OpenCC`nOpenCCS2TProfile=$selected`n[EnabledIM]`n0=pinyin`n", $utf8)
        $before = (Get-FileHash -LiteralPath $config).Hash
        $packaged = Join-Path $copy "data\opencc\$file"
        if ($case -eq 'shadow') {
            $shadow = New-Item -ItemType Directory -Path (Join-Path $roaming 'opencc')
            Copy-Item -LiteralPath $packaged -Destination $shadow.FullName
        }
        if ($case -eq 'missing') { [IO.File]::Move($packaged, "$packaged.absent") }
        if ($case -eq 'broken') { [IO.File]::WriteAllText($packaged, '{}', $utf8) }
        Invoke-OutputCase 'damaged' $case $fixture
        if ((Get-FileHash -LiteralPath $config).Hash -ne $before) {
            throw "$case shutdown changed the refused file"
        }
    }
    $summary.Add('traditional refusal and shutdown preservation=4/4')
}

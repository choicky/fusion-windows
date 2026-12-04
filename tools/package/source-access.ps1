# Fill the three exact built revision tokens in the staged source-access file.
# Template names the file to rewrite in place. The commit parameters must be
# lowercase 40-hex SHAs. Invalid revisions, missing files or tokens, and
# inconsistent source links throw before the staged text is written.
param(
  [Parameter(Mandatory = $true)][string]$Template,
  [Parameter(Mandatory = $true)][string]$CoreRevision,
  [Parameter(Mandatory = $true)][string]$AddonRevision,
  [Parameter(Mandatory = $true)][string]$LibimeRevision
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

if (-not (Test-Path -LiteralPath $Template -PathType Leaf)) {
  throw "The source-access text is missing: $Template"
}

$text = Get-Content -LiteralPath $Template -Raw
foreach ($row in @(
    @('FUSION_FCITX5_COMMIT', $CoreRevision, 'fcitx/fcitx5'),
    @('FUSION_CHINESE_ADDONS_COMMIT', $AddonRevision, 'choicky/fcitx5-chinese-addons'),
    @('FUSION_LIBIME_COMMIT', $LibimeRevision, 'fcitx/libime'))) {
  $token = '@' + $row[0] + '@'
  $revision = $row[1]
  if ($revision -cnotmatch '^[0-9a-f]{40}$') {
    throw "$($row[0]) must be an exact lowercase 40-hex commit"
  }
  if ([Regex]::Matches($text, [Regex]::Escape($token)).Count -ne 1) {
    throw "SOURCE-ACCESS.txt must carry $token exactly once"
  }
  $text = $text.Replace($token, $revision)
  if (-not $text.Contains("https://github.com/$($row[2])/tree/$revision")) {
    throw "SOURCE-ACCESS.txt does not link $($row[2]) at $revision"
  }
}
if ($text -match '@[A-Z0-9_]+@') {
  throw 'The source-access text still contains an unsubstituted token'
}

[IO.File]::WriteAllText($Template, $text, (New-Object System.Text.UTF8Encoding($false)))

# Compile just the notice decisions into an unelevated silent probe.
param([Parameter(Mandatory=$true)][string]$WorkRoot,
      [Parameter(Mandatory=$true)][string]$MakeNsis)
$ErrorActionPreference = 'Stop'
$source = [IO.File]::ReadAllText((Resolve-Path "$PSScriptRoot\..\..\installer\fusion-installer.nsi"))
$dir = New-Item -ItemType Directory -Path (Join-Path $WorkRoot ([guid]::NewGuid().ToString()))
$probe = @'
Unicode true
RequestExecutionLevel user
SilentInstall silent
OutFile "notice.exe"
!include LogicLib.nsh
Section
  StrCpy $INSTDIR "$EXEDIR\root"
  StrCpy $0 0
@ROOT@
  SetErrorLevel $0
  StrCpy $6 "fixture"
  StrCpy $R0 ""
@MESSAGE@
  StrCpy $1 $R0 4
  StrCmp $1 "以下应用" +2
    SetErrorLevel 2
  StrCpy $R0 "info"
@MESSAGE@
  StrCpy $1 $R0 10
  StrCmp $1 "info$\r$\n以下应用" +2
    SetErrorLevel 3
SectionEnd
'@
$start = $source.LastIndexOf('  RMDir "$INSTDIR"')
$block = $source.Substring($start, $source.IndexOf('SectionEnd', $start) - $start)
$box = 'MessageBox MB_OK|MB_ICONINFORMATION "部分程序文件仍被占用，留在 $INSTDIR，重启电脑后可以手动删除。" /SD IDOK'
if (!$block.Contains($box)) { throw 'Missing leftover notice or silent default' }
$probe = $probe.Replace('@ROOT@', $block.Replace($box, 'StrCpy $0 1'))
$start = $source.LastIndexOf('      ${If} $R0 != ""')
$end = $source.LastIndexOf('    ${EndIf}', $source.IndexOf('  stale_done:'))
$probe = $probe.Replace('@MESSAGE@', $source.Substring($start, $end - $start))
$file = Join-Path $dir.FullName 'notice.nsi'
Set-Content -LiteralPath $file -Value $probe -Encoding UTF8
& $MakeNsis /V2 $file
if ($LASTEXITCODE) { throw 'Notice compilation failed' }
$root = New-Item -ItemType Directory -Path (Join-Path $dir.FullName 'root')
foreach ($expected in 0,1) {
  if ($expected) {
    $null = New-Item -ItemType Directory -Path $root.FullName
    Set-Content -LiteralPath (Join-Path $root.FullName 'kept') -Value 'fixture'
  }
  $child = Start-Process -FilePath (Join-Path $dir.FullName 'notice.exe') -WindowStyle Hidden -PassThru -Wait
  if ($child.ExitCode -ne $expected -or (Test-Path -LiteralPath $root.FullName) -ne [bool]$expected) {
    throw "Wrong leftover decision $expected"
  }
  Write-Host "PASS remaining directory = $expected"
}
Write-Host 'PASS stale holder text with and without guidance'

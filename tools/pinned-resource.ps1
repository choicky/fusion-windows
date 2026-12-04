function Get-PinnedDownload([string]$WorkRoot,[string]$Name,[string]$Url,[string]$Sha256) {
  # One rule for every build-time resource: keep it in the task's resource cache and reuse
  # it only while its SHA-256 is the pinned one; a mismatch re-downloads rather than
  # silently building against bytes nobody pinned. Everything here is fetched at build
  # time, so a built and packaged product never needs the network for its own data.
  $taskCache=Join-Path $WorkRoot 'resources'
  New-Item -ItemType Directory -Force $taskCache | Out-Null
  $taskFile=Join-Path $taskCache $Name
  if((Test-Path -LiteralPath $taskFile) -and
     (Get-FileHash -LiteralPath $taskFile -Algorithm SHA256).Hash -eq $Sha256) {return $taskFile}
  # -UseBasicParsing: Windows PowerShell 5.1 otherwise routes the response through the IE
  # engine, which is unavailable in this non-interactive session ("Windows PowerShell 处于
  # 非交互模式"), so the pinned resource could not be fetched at all.
  Invoke-WebRequest -Uri $Url -OutFile $taskFile -UseBasicParsing
  if((Get-FileHash -LiteralPath $taskFile -Algorithm SHA256).Hash -ne $Sha256) {
    Remove-Item -LiteralPath $taskFile -Force
    throw "Resource hash mismatch: $Name"
  }
  return $taskFile
}

# Read one revision from the supplied cmake/pins.cmake text. Name is the CMake
# variable; the result is its lowercase 40-hex SHA. Missing, duplicate, and
# malformed declarations throw an error naming the pin.
function Get-FusionCommitPin {
  param([string]$Text, [string]$Name)
  Get-FusionSourcePin -Text $Text -Name $Name -ValuePattern '[0-9a-f]{40}'
}

function Get-FusionSourcePin {
  param(
    [Parameter(Mandatory = $true)][string]$Text,
    [Parameter(Mandatory = $true)][string]$Name,
    [Parameter(Mandatory = $true)][string]$ValuePattern
  )

  $pattern = '(?m)^set\(' + [Regex]::Escape($Name) + '\b[^\r\n]*'
  $rows = [Regex]::Matches($Text, $pattern)
  if ($rows.Count -ne 1 -or $rows[0].Value -cnotmatch ('^set\([A-Z0-9_]+ "(' + $ValuePattern + ')"\)[ \t]*$')) {
    throw "Expected exactly one valid declaration for $Name in cmake/pins.cmake"
  }
  $Matches[1]
}

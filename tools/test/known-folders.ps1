# Run in a new Windows PowerShell process with the child profile already set.
param([Parameter(Mandatory = $true)][string]$RunRoot)
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;

public static class R68KnownFolder
{
    [DllImport("shell32.dll")]
    private static extern int SHGetKnownFolderPath(ref Guid id, uint flags, IntPtr token, out IntPtr path);

    public static string Read(Guid id)
    {
        IntPtr path;
        int result = SHGetKnownFolderPath(ref id, 0x4000, IntPtr.Zero, out path);
        try
        {
            Marshal.ThrowExceptionForHR(result);
            return Marshal.PtrToStringUni(path);
        }
        finally { Marshal.FreeCoTaskMem(path); }
    }
}
"@
$prefix = [IO.Path]::GetFullPath($RunRoot).TrimEnd('\') + '\'
$folders = @(
    @{ Name = 'Roaming'; Id = '3EB685DB-65F9-4CF6-A03A-E3EF65729F3D'; Managed = 'ApplicationData' }
    @{ Name = 'Local'; Id = 'F1B32785-6FBA-4FCF-9D55-7B8E7F157091'; Managed = 'LocalApplicationData' }
    @{ Name = 'Profile'; Id = '5E6C858F-0E22-4760-9AFE-EA3317B67173'; Managed = 'UserProfile' }
)
$escaped = @()
foreach ($folder in $folders) {
    $native = [R68KnownFolder]::Read([Guid]$folder.Id)
    $managed = [Environment]::GetFolderPath(
        [Environment+SpecialFolder]$folder.Managed, [Environment+SpecialFolderOption]::DoNotVerify)
    Write-Output "SHGetKnownFolderPath $($folder.Name) (DONT_VERIFY) = $native"
    Write-Output "GetFolderPath $($folder.Name) (DoNotVerify) = $managed"
    if ($folder.Name -ne 'Profile') {
        foreach ($path in @($native, $managed)) {
            if (!$path -or ![IO.Path]::GetFullPath($path).StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
                $escaped += "$($folder.Name) '$path'"
            }
        }
    }
}
if ($escaped.Count) { throw "Known folder escaped the run root: $($escaped -join ', ')" }

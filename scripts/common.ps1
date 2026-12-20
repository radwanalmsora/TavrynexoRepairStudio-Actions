# Shared helpers for the packaging scripts
$ErrorActionPreference = 'Stop'

function Find-SdkTool([string]$Name) {
    $roots = @("${env:ProgramFiles(x86)}\Windows Kits\10\bin", "${env:ProgramFiles}\Windows Kits\10\bin") | Where-Object { Test-Path $_ }
    foreach ($r in $roots) {
        $hit = Get-ChildItem -Path $r -Recurse -Filter $Name -ErrorAction SilentlyContinue |
               Where-Object { $_.FullName -match '\\x64\\' } |
               Sort-Object { [version](($_.FullName -replace '.*\\bin\\(10\.[0-9.]+)\\.*', '$1')) } -Descending |
               Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    throw "$Name was not found. Install the Windows 10/11 SDK."
}

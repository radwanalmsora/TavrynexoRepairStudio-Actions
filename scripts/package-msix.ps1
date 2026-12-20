# Builds one architecture-specific .msix from the compiled binaries.
param(
    [Parameter(Mandatory)][ValidateSet('x64', 'arm64')][string]$Arch,
    [Parameter(Mandatory)][string]$BinDir,
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$OutDir
)
. "$PSScriptRoot\common.ps1"

$root  = (Resolve-Path "$PSScriptRoot\..").Path
$bin   = (Resolve-Path $BinDir).Path
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$out   = (Resolve-Path $OutDir).Path
$stage = Join-Path $out "stage-$Arch"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage, "$stage\Assets", "$stage\rules" | Out-Null

if (-not (Test-Path "$bin\TavrynexoRepairStudio.exe")) { throw "TavrynexoRepairStudio.exe not found in $bin" }
Copy-Item "$bin\TavrynexoRepairStudio.exe" $stage
Copy-Item "$root\rules\leftovers.json" "$stage\rules\"
Copy-Item "$root\packaging\Assets\*" "$stage\Assets\" -Recurse

$manifest = (Get-Content "$root\packaging\AppxManifest.xml" -Raw).Replace('@ARCH@', $Arch).Replace('@VERSION@', $Version)
[IO.File]::WriteAllText("$stage\AppxManifest.xml", $manifest, (New-Object Text.UTF8Encoding($false)))

$makeappx = Find-SdkTool 'makeappx.exe'
$makepri  = Find-SdkTool 'makepri.exe'
Write-Host "makeappx: $makeappx"

# resources.pri lets Windows pick the right icon scale / target size
$priCfg = Join-Path $out "priconfig-$Arch.xml"
& $makepri createconfig /cf $priCfg /dq en-US /pv 10.0.0 /o
if ($LASTEXITCODE -eq 0) {
    & $makepri new /pr $stage /cf $priCfg /mn "$stage\AppxManifest.xml" /of "$stage\resources.pri" /o
    if ($LASTEXITCODE -ne 0) { Write-Warning "makepri failed - packaging without resources.pri (unscaled icons)"; Remove-Item "$stage\resources.pri" -ErrorAction SilentlyContinue }
} else { Write-Warning "makepri createconfig failed - packaging without resources.pri" }

$msix = Join-Path $out "TavrynexoRepairStudio_${Version}_${Arch}.msix"
if (Test-Path $msix) { Remove-Item $msix -Force }
& $makeappx pack /d $stage /p $msix /o
if ($LASTEXITCODE -ne 0) { throw "makeappx pack failed" }
Write-Host "Created $msix"

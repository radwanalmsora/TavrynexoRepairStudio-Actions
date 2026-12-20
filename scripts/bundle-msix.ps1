# Combines the x64 and arm64 packages into one .msixbundle (+ .msixupload for Partner Center)
# and creates a TEST-signed copy for sideloading on your own PC.
param(
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$DistDir,
    [string]$Publisher = 'CN=DB86E487-92CC-4FB9-BDBC-F161416E3A4E'
)
. "$PSScriptRoot\common.ps1"

$dist = (Resolve-Path $DistDir).Path
$makeappx = Find-SdkTool 'makeappx.exe'

# ---- 1) bundle for the Store ----
$bundleSrc = Join-Path $dist 'bundle-src'
if (Test-Path $bundleSrc) { Remove-Item $bundleSrc -Recurse -Force }
New-Item -ItemType Directory -Force -Path $bundleSrc | Out-Null
Get-ChildItem $dist -Filter '*.msix' | ForEach-Object { Copy-Item $_.FullName $bundleSrc }
$count = (Get-ChildItem $bundleSrc -Filter '*.msix').Count
if ($count -lt 2) { throw "Expected the x64 and arm64 packages, found $count" }

$store = Join-Path $dist 'store-upload'
New-Item -ItemType Directory -Force -Path $store | Out-Null
$bundle = Join-Path $store "TavrynexoRepairStudio_${Version}.msixbundle"
& $makeappx bundle /d $bundleSrc /p $bundle /bv $Version /o
if ($LASTEXITCODE -ne 0) { throw "makeappx bundle failed" }

# .msixupload = zip that contains the bundle
$zipTmp = Join-Path $store 'upload.zip'
if (Test-Path $zipTmp) { Remove-Item $zipTmp -Force }
Compress-Archive -Path $bundle -DestinationPath $zipTmp
Move-Item $zipTmp (Join-Path $store "TavrynexoRepairStudio_${Version}.msixupload") -Force
Write-Host "Store files written to $store"

# ---- 2) test-signed copy (NOT for the Store) ----
try {
    $signtool = Find-SdkTool 'signtool.exe'
    $side = Join-Path $dist 'sideload-test'
    New-Item -ItemType Directory -Force -Path $side | Out-Null
    $cert = New-SelfSignedCertificate -Type Custom -Subject $Publisher -KeyUsage DigitalSignature `
            -FriendlyName 'Tavrynexo Repair Studio (test)' -CertStoreLocation 'Cert:\CurrentUser\My' `
            -TextExtension @('2.5.29.37={text}1.3.6.1.5.5.7.3.3', '2.5.29.19={text}')
    $pwd = ConvertTo-SecureString -String 'test' -Force -AsPlainText
    $pfx = Join-Path $side 'test-cert.pfx'
    Export-PfxCertificate -Cert $cert -FilePath $pfx -Password $pwd | Out-Null
    Export-Certificate -Cert $cert -FilePath (Join-Path $side 'TavrynexoRepairStudio-test.cer') | Out-Null
    foreach ($f in Get-ChildItem $dist -Filter '*.msix') {
        $copy = Join-Path $side $f.Name
        Copy-Item $f.FullName $copy
        & $signtool sign /fd SHA256 /f $pfx /p test $copy
        if ($LASTEXITCODE -ne 0) { throw "signtool failed for $($f.Name)" }
    }
    Remove-Item $pfx -Force
    @"
TEST PACKAGES - for installing on your own PC only (never upload these to the Store).
1. Right-click TavrynexoRepairStudio-test.cer > Install Certificate > Local Machine > "Trusted People".
2. Double-click the .msix that matches your PC (x64 for Intel/AMD, arm64 for Snapdragon/ARM).
"@ | Set-Content (Join-Path $side 'README.txt') -Encoding UTF8
} catch {
    Write-Warning "Test-signing step skipped: $_"
}

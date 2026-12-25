param(
    [ValidateSet("Classic", "Win11Dev")]
    [string]$Mode = "Classic",
    [switch]$Unregister,
    [string]$InstallDir = "E:\workplace\antigravity\quickarc\dist\QuickArc"
)

$ErrorActionPreference = "Stop"
$clsidClassic = "{E7B42A10-8C9E-4F12-9A3B-5C6D7E8F9001}"
$dllPath = Join-Path $InstallDir "QuickArcShellExt.dll"

if ($Unregister) {
    Remove-Item -Path "HKCU:\Software\Classes\CLSID\$clsidClassic" -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -Path "HKCU:\Software\Classes\*\shellex\ContextMenuHandlers\QuickArc" -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -Path "HKCU:\Software\Classes\Directory\shellex\ContextMenuHandlers\QuickArc" -Recurse -Force -ErrorAction SilentlyContinue
    Get-AppxPackage -Name "QuickArc.Local" -ErrorAction SilentlyContinue | Remove-AppxPackage -ErrorAction SilentlyContinue
    Write-Output "QuickArc shell extension unregistered."
    exit 0
}

if (-not (Test-Path $dllPath)) {
    throw "QuickArcShellExt.dll not found at: $dllPath"
}

if ($Mode -eq "Classic") {
    # Per-user HKCU registration (no UAC required)
    New-Item -Path "HKCU:\Software\Classes\CLSID\$clsidClassic\InprocServer32" -Force | Out-Null
    Set-ItemProperty -Path "HKCU:\Software\Classes\CLSID\$clsidClassic" -Name "(Default)" -Value "QuickArc Classic Context Menu"
    Set-ItemProperty -Path "HKCU:\Software\Classes\CLSID\$clsidClassic\InprocServer32" -Name "(Default)" -Value $dllPath
    Set-ItemProperty -Path "HKCU:\Software\Classes\CLSID\$clsidClassic\InprocServer32" -Name "ThreadingModel" -Value "Apartment"

    foreach ($target in @("HKCU:\Software\Classes\*\shellex\ContextMenuHandlers\QuickArc", "HKCU:\Software\Classes\Directory\shellex\ContextMenuHandlers\QuickArc")) {
        New-Item -Path $target -Force | Out-Null
        Set-ItemProperty -Path $target -Name "(Default)" -Value $clsidClassic
    }
    Write-Output "Classic IContextMenu registered for current user (HKCU, no UAC). Works on Win10 and Win11 'Show more options'."
    exit 0
}

if ($Mode -eq "Win11Dev") {
    # Create local self-signed cert for personal Win11 first-level menu (requires Developer Mode + trusting cert).
    $manifestDir = Join-Path (Split-Path $PSScriptRoot -Parent) "packaging\SparsePackage"
    $outMsix = Join-Path $InstallDir "QuickArcSparse.msix"
    $makeappx = "C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\makeappx.exe"
    $signtool = "C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\signtool.exe"
    if (-not (Test-Path $makeappx) -or -not (Test-Path $signtool)) {
        throw "Windows SDK 10.0.22621.0 makeappx/signtool not found."
    }

    & $makeappx pack /d $manifestDir /p $outMsix /nv /o | Out-Null
    $cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq "CN=QuickArcLocalDev" } | Select-Object -First 1
    if (-not $cert) {
        $cert = New-SelfSignedCertificate -Type Custom -Subject "CN=QuickArcLocalDev" -KeyUsage DigitalSignature -FriendlyName "QuickArc Local Dev" -CertStoreLocation "Cert:\CurrentUser\My" -TextExtension @("2.5.29.37={text}1.3.6.1.5.5.7.3.3", "2.5.29.19={text}")
    }
    & $signtool sign /fd SHA256 /sha1 $cert.Thumbprint $outMsix | Out-Null
    Write-Output "Signed sparse package created: $outMsix"
    Write-Output "Note: Trust the cert in Cert:\LocalMachine\Root (Admin), enable Developer Mode, then run:"
    Write-Output "  Add-AppxPackage -Path '$outMsix' -ExternalLocation '$InstallDir'"
}

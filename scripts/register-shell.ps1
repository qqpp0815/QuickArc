param(
    [ValidateSet("Classic", "Win11Dev")]
    [string]$Mode = "Classic",
    [switch]$Unregister,
    [string]$ExePath = "E:\workplace\antigravity\quickarc\dist\QuickArc.exe"
)

$ErrorActionPreference = "Stop"
$clsidClassic = "{E7B42A10-8C9E-4F12-9A3B-5C6D7E8F9001}"

if ($Unregister) {
    Remove-Item -Path "HKCU:\Software\Classes\CLSID\$clsidClassic" -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -Path "HKCU:\Software\Classes\*\shellex\ContextMenuHandlers\QuickArc" -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -Path "HKCU:\Software\Classes\Directory\shellex\ContextMenuHandlers\QuickArc" -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -Path "HKCU:\Software\QuickArc" -Recurse -Force -ErrorAction SilentlyContinue
    Get-AppxPackage -Name "QuickArc.Local" -ErrorAction SilentlyContinue | Remove-AppxPackage -ErrorAction SilentlyContinue
    Write-Output "QuickArc shell extension unregistered."
    exit 0
}

if (-not (Test-Path $ExePath)) {
    throw "QuickArc.exe not found at: $ExePath"
}

# Locate latest extracted runtime directory (or run QuickArc.exe once to extract).
$runtimeRoot = Join-Path $env:LOCALAPPDATA "QuickArc\runtime"
$dllPath = $null
if (Test-Path $runtimeRoot) {
    $dllPath = Get-ChildItem $runtimeRoot -Recurse -Filter "QuickArcShellExt.dll" | Sort-Object LastWriteTime -Descending | Select-Object -First 1 -ExpandProperty FullName
}
if (-not $dllPath) {
    $fallback = Join-Path (Split-Path $ExePath -Parent) "QuickArcShellExt.dll"
    if (Test-Path $fallback) { $dllPath = $fallback }
}
if (-not $dllPath) {
    throw "QuickArcShellExt.dll not yet extracted. Open QuickArc.exe once and click '📌 右键菜单' inside the window!"
}

$runtimeDir = Split-Path $dllPath -Parent

if ($Mode -eq "Classic") {
    New-Item -Path "HKCU:\Software\QuickArc" -Force | Out-Null
    Set-ItemProperty -Path "HKCU:\Software\QuickArc" -Name "ExePath" -Value $ExePath
    New-Item -Path "HKCU:\Software\Classes\CLSID\$clsidClassic\InprocServer32" -Force | Out-Null
    Set-ItemProperty -Path "HKCU:\Software\Classes\CLSID\$clsidClassic" -Name "(Default)" -Value "QuickArc Classic Context Menu"
    Set-ItemProperty -Path "HKCU:\Software\Classes\CLSID\$clsidClassic\InprocServer32" -Name "(Default)" -Value $dllPath
    Set-ItemProperty -Path "HKCU:\Software\Classes\CLSID\$clsidClassic\InprocServer32" -Name "ThreadingModel" -Value "Apartment"
    foreach ($target in @("HKCU:\Software\Classes\*\shellex\ContextMenuHandlers\QuickArc", "HKCU:\Software\Classes\Directory\shellex\ContextMenuHandlers\QuickArc")) {
        New-Item -Path $target -Force | Out-Null
        Set-ItemProperty -Path $target -Name "(Default)" -Value $clsidClassic
    }
    Write-Output "Classic IContextMenu registered for current user (HKCU, no UAC)."
    Write-Output "  Exe: $ExePath"
    Write-Output "  DLL: $dllPath"
    exit 0
}

if ($Mode -eq "Win11Dev") {
    $manifestDir = Join-Path (Split-Path $PSScriptRoot -Parent) "packaging\SparsePackage"
    $outMsix = Join-Path $runtimeDir "QuickArcSparse.msix"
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
    Write-Output "Note: Trust cert in Cert:\LocalMachine\Root (Admin), enable Developer Mode, then run:"
    Write-Output "  Add-AppxPackage -Path '$outMsix' -ExternalLocation '$runtimeDir'"
}

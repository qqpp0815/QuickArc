param(
    [ValidateSet("Classic", "Win11Dev")]
    [string]$Mode = "Classic",
    [switch]$Unregister,
    [string]$ExePath = ""
)

$ErrorActionPreference = "Stop"
if ([string]::IsNullOrWhiteSpace($ExePath)) {
    $ExePath = Join-Path (Split-Path $PSScriptRoot -Parent) "dist\QuickArc.exe"
}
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
    $outCer = Join-Path $runtimeDir "QuickArcLocalDev.cer"
    $makeappx = "C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\makeappx.exe"
    $signtool = "C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\signtool.exe"
    if (-not (Test-Path $makeappx) -or -not (Test-Path $signtool)) {
        throw "Windows SDK 10.0.22621.0 makeappx/signtool not found."
    }

    & $makeappx pack /d $manifestDir /p $outMsix /nv /o
    if ($LASTEXITCODE -ne 0) { throw "makeappx pack failed (exit $LASTEXITCODE)." }

    $cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq "CN=QuickArcLocalDev" } | Select-Object -First 1
    if (-not $cert) {
        $cert = New-SelfSignedCertificate -Type Custom -Subject "CN=QuickArcLocalDev" -KeyUsage DigitalSignature -FriendlyName "QuickArc Local Dev" -CertStoreLocation "Cert:\CurrentUser\My" -TextExtension @("2.5.29.37={text}1.3.6.1.5.5.7.3.3", "2.5.29.19={text}")
    }
    Export-Certificate -Cert $cert -FilePath $outCer -Force | Out-Null

    & $signtool sign /fd SHA256 /sha1 $cert.Thumbprint $outMsix
    if ($LASTEXITCODE -ne 0) { throw "signtool sign failed (exit $LASTEXITCODE)." }

    # Ensure HKCU\Software\QuickArc\ExePath points to QuickArc.exe
    New-Item -Path "HKCU:\Software\QuickArc" -Force | Out-Null
    Set-ItemProperty -Path "HKCU:\Software\QuickArc" -Name "ExePath" -Value $ExePath

    Write-Output "Signed sparse package created: $outMsix"
    Write-Output "Exported local dev certificate: $outCer (Thumbprint: $($cert.Thumbprint))"

    $isAdmin = ([Security.Principal.WindowsPrincipal] [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    if ($isAdmin) {
        New-Item -Path "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\AppModelUnlock" -Force | Out-Null
        Set-ItemProperty -Path "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\AppModelUnlock" -Name "AllowDevelopmentWithoutDevLicense" -Value 1 -Type DWord
        Import-Certificate -FilePath $outCer -CertStoreLocation "Cert:\LocalMachine\Root" | Out-Null
        Get-AppxPackage -Name "QuickArc.Local" -ErrorAction SilentlyContinue | Remove-AppxPackage -ErrorAction SilentlyContinue
        Add-AppxPackage -Path $outMsix -ExternalLocation $runtimeDir
        Write-Output "[PASS] Win11 first-level right-click menu registered! (QuickArc.Local)"
    } else {
        Write-Output "Not running as Administrator. To trust the cert and install the Win11 first-level menu, run:"
        Write-Output "  powershell -NoProfile -ExecutionPolicy Bypass -File `"$PSScriptRoot\install-win11-menu.ps1`""
    }
}

# 1-Click Elevated Installer for QuickArc Windows 11 First-Level Context Menu
$ErrorActionPreference = "Stop"
$script = Join-Path $PSScriptRoot "register-shell.ps1"
$isAdmin = ([Security.Principal.WindowsPrincipal] [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if ($isAdmin) {
    & $script -Mode Win11Dev
} else {
    Start-Process -FilePath "powershell.exe" -Verb RunAs -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$script`" -Mode Win11Dev"
}

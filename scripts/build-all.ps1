param(
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$nativeBuild = Join-Path $root "build\native"
$dist = Join-Path $root "dist\QuickArc"
$dotnet = "C:\Program Files\dotnet\dotnet.exe"
$vcvars = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"

if ($Clean -and (Test-Path $nativeBuild)) {
    Remove-Item $nativeBuild -Recurse -Force
}

Write-Output "=== [1/3] Building native C++ (ArchiveHelper + QuickArcShellExt) ==="
cmd.exe /c "call `"$vcvars`" >nul && cmake -S `"$root`" -B `"$nativeBuild`" -G `"NMake Makefiles`" -DCMAKE_BUILD_TYPE=Release && cmake --build `"$nativeBuild`""
if ($LASTEXITCODE -ne 0) { throw "Native C++ build failed." }

Write-Output "=== [2/3] Building .NET 8 (QuickArc.Core + QuickArc.UI) ==="
& $dotnet build (Join-Path $root "src\QuickArc.UI\QuickArc.UI.csproj") -c Release
if ($LASTEXITCODE -ne 0) { throw ".NET 8 build failed." }

Write-Output "=== [3/3] Staging dist\QuickArc ==="
New-Item -ItemType Directory -Force -Path $dist | Out-Null
Copy-Item (Join-Path $nativeBuild "src\ArchiveHelper\ArchiveHelper.exe") $dist -Force
Copy-Item (Join-Path $nativeBuild "src\ArchiveHelper\7z.dll") $dist -Force
Copy-Item (Join-Path $nativeBuild "src\ShellExt\QuickArcShellExt.dll") $dist -Force
Copy-Item (Join-Path $root "src\QuickArc.UI\bin\Release\net8.0-windows\*") $dist -Recurse -Force

Write-Output "BUILD OK -> $dist"
Get-ChildItem $dist | Where-Object { $_.Name -match "QuickArc|ArchiveHelper|7z.dll" } | Select-Object Name, Length

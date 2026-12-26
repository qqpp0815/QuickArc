$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$nativeBuild = Join-Path $root "build\native"
$dist = Join-Path $root "dist"
$singleExe = Join-Path $dist "QuickArc.exe"
$dotnet = "C:\Program Files\dotnet\dotnet.exe"
$vcvars = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"

Write-Output "=== [1/4] C++ Unit & Security Tests (CTest) ==="
ctest --test-dir $nativeBuild --output-on-failure
if ($LASTEXITCODE -ne 0) { throw "CTest failed." }

Write-Output "=== [2/4] ShellExt.dll & QuickArcSfx.exe Zero-CLR Audit (dumpbin /dependents) ==="
$shellDll = Join-Path $nativeBuild "src\ShellExt\QuickArcShellExt.dll"
$deps = cmd.exe /c "call `"$vcvars`" >nul && dumpbin /dependents `"$shellDll`""
$deps | Select-String -Pattern "\.dll" | ForEach-Object { $_.Line.Trim() }
if ($deps -match "mscoree\.dll|hostfxr\.dll|coreclr\.dll") {
    throw "FAIL: QuickArcShellExt.dll depends on .NET CLR!"
}
$sfxExe = Join-Path $nativeBuild "src\SfxStub\QuickArcSfx.exe"
$sfxDeps = cmd.exe /c "call `"$vcvars`" >nul && dumpbin /dependents `"$sfxExe`""
$sfxDeps | Select-String -Pattern "\.dll" | ForEach-Object { $_.Line.Trim() }
if ($sfxDeps -match "mscoree\.dll|hostfxr\.dll|coreclr\.dll|VCRUNTIME|MSVCP") {
    throw "FAIL: QuickArcSfx.exe depends on .NET CLR or dynamic VC++ runtime!"
}
Write-Output "[PASS] Zero CLR & static CRT dependencies verified."

Write-Output "=== [3/4] .NET 8 xUnit & Live IPC Integration Tests ==="
& $dotnet test (Join-Path $root "tests\QuickArc.UI.Tests\QuickArc.UI.Tests.csproj") -c Release
if ($LASTEXITCODE -ne 0) { throw "xUnit tests failed." }

Write-Output "=== [4/4] Single-File Distribution Check ==="
$distFiles = @(Get-ChildItem $dist -Force)
if ($distFiles.Count -ne 1 -or $distFiles[0].Name -ne "QuickArc.exe") {
    $names = ($distFiles | ForEach-Object { $_.Name }) -join ", "
    throw "Expected dist\ to contain ONLY QuickArc.exe, found: $names"
}
$sizeMb = [math]::Round((Get-Item $singleExe).Length / 1MB, 2)
if ($sizeMb -lt 1.0) { throw "QuickArc.exe looks too small ($sizeMb MB) - payloads may be missing." }
Write-Output "[PASS] Single executable only: $singleExe ($sizeMb MB)"

Write-Output "`nALL QUICKARC SINGLE-FILE MVP ACCEPTANCE CHECKS PASSED."

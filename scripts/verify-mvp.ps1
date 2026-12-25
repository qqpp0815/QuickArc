$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$nativeBuild = Join-Path $root "build\native"
$dist = Join-Path $root "dist\QuickArc"
$dotnet = "C:\Program Files\dotnet\dotnet.exe"
$vcvars = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"

Write-Output "=== [1/4] C++ Unit & Security Tests (CTest) ==="
ctest --test-dir $nativeBuild --output-on-failure
if ($LASTEXITCODE -ne 0) { throw "CTest failed." }

Write-Output "=== [2/4] ShellExt.dll Zero-CLR Audit (dumpbin /dependents) ==="
$shellDll = Join-Path $dist "QuickArcShellExt.dll"
$deps = cmd.exe /c "call `"$vcvars`" >nul && dumpbin /dependents `"$shellDll`""
$deps | Select-String -Pattern "\.dll" | ForEach-Object { $_.Line.Trim() }
if ($deps -match "mscoree\.dll|hostfxr\.dll|coreclr\.dll") {
    throw "FAIL: QuickArcShellExt.dll depends on .NET CLR!"
}
Write-Output "[PASS] Zero CLR dependencies verified."

Write-Output "=== [3/4] .NET 8 xUnit & Live IPC Integration Tests ==="
& $dotnet test (Join-Path $root "tests\QuickArc.UI.Tests\QuickArc.UI.Tests.csproj") -c Release
if ($LASTEXITCODE -ne 0) { throw "xUnit tests failed." }

Write-Output "=== [4/4] Dist Bundle Completeness Check ==="
$required = @("QuickArc.UI.exe", "ArchiveHelper.exe", "7z.dll", "QuickArcShellExt.dll")
foreach ($f in $required) {
    $p = Join-Path $dist $f
    if (-not (Test-Path $p)) { throw "Missing dist file: $p" }
    Write-Output "[PASS] $f ($((Get-Item $p).Length) bytes)"
}

Write-Output "`nALL QUICKARC MVP ACCEPTANCE CHECKS PASSED."

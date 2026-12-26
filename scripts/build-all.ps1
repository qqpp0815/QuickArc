param(
    [switch]$Clean,
    [switch]$SelfContained,
    [string]$OutputDir = "",
    [string]$OutputName = "QuickArc.exe"
)

$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$nativeBuild = Join-Path $root "build\native"
$payloadDir = Join-Path $root "src\QuickArc.UI\EmbeddedPayloads"
$publishTmp = Join-Path $root "build\publish"
$dist = if ([string]::IsNullOrWhiteSpace($OutputDir)) { Join-Path $root "dist" } else { $OutputDir }
$dotnet = "C:\Program Files\dotnet\dotnet.exe"
$vcvars = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"

if ($Clean) {
    if (Test-Path $nativeBuild) { Remove-Item $nativeBuild -Recurse -Force }
    if (Test-Path $publishTmp) { Remove-Item $publishTmp -Recurse -Force }
}

Write-Output "=== [1/4] Building native C++ (ArchiveHelper + QuickArcShellExt) ==="
cmd.exe /c "call `"$vcvars`" >nul && cmake -S `"$root`" -B `"$nativeBuild`" -G `"NMake Makefiles`" -DCMAKE_BUILD_TYPE=Release && cmake --build `"$nativeBuild`""
if ($LASTEXITCODE -ne 0) { throw "Native C++ build failed." }

Write-Output "=== [2/4] Compressing embedded native payloads (GZip) ==="
New-Item -ItemType Directory -Force -Path $payloadDir | Out-Null
$payloads = @(
    @{ Src = (Join-Path $nativeBuild "src\ArchiveHelper\ArchiveHelper.exe"); Dst = (Join-Path $payloadDir "ArchiveHelper.exe.gz") },
    @{ Src = (Join-Path $nativeBuild "src\ArchiveHelper\7z.dll");            Dst = (Join-Path $payloadDir "7z.dll.gz") },
    @{ Src = (Join-Path $nativeBuild "src\ShellExt\QuickArcShellExt.dll");   Dst = (Join-Path $payloadDir "QuickArcShellExt.dll.gz") },
    @{ Src = (Join-Path $nativeBuild "src\SfxStub\QuickArcSfx.exe");         Dst = (Join-Path $payloadDir "QuickArcSfx.exe.gz") }
)
foreach ($item in $payloads) {
    if (-not (Test-Path $item.Src)) { throw "Missing native payload: $($item.Src)" }
    $inStream = [System.IO.File]::OpenRead($item.Src)
    $outStream = [System.IO.File]::Create($item.Dst)
    $gzStream = New-Object System.IO.Compression.GZipStream($outStream, [System.IO.Compression.CompressionLevel]::Optimal)
    try {
        $inStream.CopyTo($gzStream)
    } finally {
        $gzStream.Dispose()
        $outStream.Dispose()
        $inStream.Dispose()
    }
    Write-Output "  Packed $(Split-Path $item.Src -Leaf) -> $([math]::Round((Get-Item $item.Dst).Length / 1KB, 1)) KB"
}

Write-Output "=== [3/4] Publishing single-file QuickArc.exe (SelfContained=$SelfContained) ==="
if (Test-Path $publishTmp) { Remove-Item $publishTmp -Recurse -Force }
$scFlag = if ($SelfContained) { "true" } else { "false" }
$pubArgs = @(
    "publish", (Join-Path $root "src\QuickArc.UI\QuickArc.UI.csproj"),
    "-c", "Release", "-r", "win-x64",
    "--self-contained:$scFlag",
    "-p:PublishSingleFile=true",
    "-p:DebugType=none", "-p:DebugSymbols=false",
    "-o", $publishTmp
)
if ($SelfContained) {
    $pubArgs += "-p:EnableCompressionInSingleFile=true"
    $pubArgs += "-p:IncludeNativeLibrariesForSelfExtract=true"
}
& $dotnet @pubArgs
if ($LASTEXITCODE -ne 0) { throw ".NET 8 single-file publish failed." }

Write-Output "=== [4/4] Staging single executable into $dist\$OutputName ==="
if (Test-Path $dist) { Remove-Item $dist -Recurse -Force }
New-Item -ItemType Directory -Force -Path $dist | Out-Null
$exeSrc = Join-Path $publishTmp "QuickArc.exe"
if (-not (Test-Path $exeSrc)) { throw "Expected single-file output missing: $exeSrc" }
$exeDst = Join-Path $dist $OutputName
Copy-Item $exeSrc $exeDst -Force

$final = Get-Item $exeDst
Write-Output "BUILD OK -> $($final.FullName) ($([math]::Round($final.Length / 1MB, 2)) MB)"

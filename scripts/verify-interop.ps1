$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.IO.Compression.FileSystem

$root = Split-Path $PSScriptRoot -Parent
$helperExe = Join-Path $root "build\native\src\ArchiveHelper\ArchiveHelper.exe"
if (-not (Test-Path $helperExe)) { throw "ArchiveHelper.exe missing. Run build-all.ps1 first." }

# Resolve mainstream tools
$sevenZipCli = $null
foreach ($c in @(
    "$env:LOCALAPPDATA\Microsoft\WindowsApps\NanaZipC.exe",
    "$env:LOCALAPPDATA\Microsoft\WindowsApps\7z.exe",
    "C:\Program Files\7-Zip\7z.exe",
    "C:\Program Files\7-Zip-Zstandard\7z.exe"
)) {
    if (Test-Path $c) { $sevenZipCli = $c; break }
}
$tarExe = "C:\Windows\System32\tar.exe"
$pythonExe = (Get-Command python -ErrorAction SilentlyContinue).Source
$winRarExe = @("C:\Program Files\WinRAR\WinRAR.exe", "D:\Program Files\WinRAR\WinRAR.exe", "C:\Program Files (x86)\WinRAR\WinRAR.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
$bandizipExe = @("C:\Program Files\Bandizip\bz.exe", "D:\Program Files\Bandizip\bz.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1

Write-Output "=== Detected Mainstream Tools ==="
Write-Output "  7-Zip / NanaZip CLI : $(if ($sevenZipCli) { $sevenZipCli } else { 'NOT INSTALLED' })"
Write-Output "  Windows bsdtar      : $(if (Test-Path $tarExe) { $tarExe } else { 'NOT INSTALLED' })"
Write-Output "  Python              : $(if ($pythonExe) { $pythonExe } else { 'NOT INSTALLED' })"
Write-Output "  WinRAR              : $(if ($winRarExe) { $winRarExe } else { 'NOT INSTALLED (optional)' })"
Write-Output "  Bandizip            : $(if ($bandizipExe) { $bandizipExe } else { 'NOT INSTALLED (optional)' })"

# Simple IPC client helper inside PowerShell
function Start-QaClient {
    param([string]$ExePath)
    $pipeName = "QuickArc.Interop.$([guid]::NewGuid().ToString('N'))"
    $fullPipe = "\\.\pipe\$pipeName"
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $ExePath
    $psi.Arguments = "--pipe `"$fullPipe`""
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.WorkingDirectory = Split-Path $ExePath -Parent
    $proc = [System.Diagnostics.Process]::Start($psi)
    $pipe = New-Object System.IO.Pipes.NamedPipeClientStream(".", $pipeName, [System.IO.Pipes.PipeDirection]::InOut, [System.IO.Pipes.PipeOptions]::Asynchronous)
    $pipe.Connect(5000)
    return @{ Proc = $proc; Pipe = $pipe }
}

function Invoke-QaRpc {
    param($Client, [string]$Method, [hashtable]$Params)
    $req = @{
        protocolVersion = 1
        requestId = [guid]::NewGuid().ToString("N")
        method = $Method
        params = $Params
    } | ConvertTo-Json -Depth 6 -Compress
    $bytes = [System.Text.Encoding]::UTF8.GetBytes($req)
    $lenBytes = [System.BitConverter]::GetBytes([uint32]$bytes.Length)
    $Client.Pipe.Write($lenBytes, 0, 4)
    $Client.Pipe.Write($bytes, 0, $bytes.Length)
    $Client.Pipe.Flush()

    while ($true) {
        $hdr = New-Object byte[] 4
        $read = 0
        while ($read -lt 4) {
            $n = $Client.Pipe.Read($hdr, $read, 4 - $read)
            if ($n -le 0) { throw "Pipe EOF reading header" }
            $read += $n
        }
        $len = [System.BitConverter]::ToUInt32($hdr, 0)
        $body = New-Object byte[] $len
        $read = 0
        while ($read -lt $len) {
            $n = $Client.Pipe.Read($body, $read, $len - $read)
            if ($n -le 0) { throw "Pipe EOF reading body" }
            $read += $n
        }
        $resp = [System.Text.Encoding]::UTF8.GetString($body) | ConvertFrom-Json
        if ($resp.PSObject.Properties.Name -contains "event") { continue }
        return $resp
    }
}

function Stop-QaClient {
    param($Client)
    try { $Client.Pipe.Dispose() } catch {}
    try { if (-not $Client.Proc.HasExited) { $Client.Proc.WaitForExit(1500) | Out-Null }; if (-not $Client.Proc.HasExited) { $Client.Proc.Kill() } } catch {}
}

function Get-TreeHashes {
    param([string]$Dir)
    $map = @{}
    $prefix = (Resolve-Path $Dir).Path.TrimEnd('\') + '\'
    Get-ChildItem -Path $Dir -Recurse -File | ForEach-Object {
        $rel = $_.FullName.Substring($prefix.Length).Replace('\', '/')
        $hash = (Get-FileHash -Path $_.FullName -Algorithm SHA256).Hash
        $map[$rel] = $hash
    }
    return $map
}

function Assert-TreeMatch {
    param([hashtable]$Expected, [string]$ActualDir, [string]$Label, [string]$SubPrefix = "")
    $actual = Get-TreeHashes $ActualDir
    $ok = $true
    $errs = @()
    if ($SubPrefix) {
        $normalized = @{}
        foreach ($k in $actual.Keys) {
            if ($k.StartsWith($SubPrefix)) {
                $normalized[$k.Substring($SubPrefix.Length)] = $actual[$k]
            } else {
                $normalized[$k] = $actual[$k]
            }
        }
        $actual = $normalized
    }
    if ($Expected.Count -ne $actual.Count) {
        $ok = $false
        $errs += "File count mismatch: expected=$($Expected.Count) actual=$($actual.Count)"
    }
    foreach ($k in $Expected.Keys) {
        if (-not $actual.ContainsKey($k)) {
            $ok = $false; $errs += "Missing: $k"
        } elseif ($actual[$k] -ne $Expected[$k]) {
            $ok = $false; $errs += "SHA256 mismatch: $k"
        }
    }
    if ($ok) {
        $script:passed++
        Write-Output "  [PASS] $Label ($($Expected.Count) files SHA-256 verified)"
    } else {
        $script:failed++
        Write-Output "  [FAIL] $Label -> $($errs -join '; ')"
    }
}

$script:passed = 0
$script:failed = 0
$script:skipped = 0

$work = Join-Path $env:TEMP ("qa_interop_" + [guid]::NewGuid().ToString("N"))
$srcDir = Join-Path $work "corpus"
New-Item -ItemType Directory -Force -Path (Join-Path $srcDir "中文目录\子目录\layer3") | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $srcDir "empty_dir") | Out-Null

[System.IO.File]::WriteAllText((Join-Path $srcDir "readme.txt"), "QuickArc Interop ASCII + UTF-8 测试文本 2026!", [System.Text.Encoding]::UTF8)
[System.IO.File]::WriteAllText((Join-Path $srcDir "data.json"), '{"engine":"QuickArc","ok":true,"items":[1,2,3]}', [System.Text.Encoding]::UTF8)
[System.IO.File]::WriteAllText((Join-Path $srcDir "中文目录\测试报告_2026.txt"), "中文路径与内容逐字节一致性校验", [System.Text.Encoding]::UTF8)
[System.IO.File]::WriteAllText((Join-Path $srcDir "中文目录\子目录\layer3\deep.log"), ("LOG_LINE_INTEROP_1234567890`n" * 200), [System.Text.Encoding]::UTF8)
[System.IO.File]::WriteAllBytes((Join-Path $srcDir "zero.bin"), [byte[]]@())
$rng = New-Object System.Random(42)
$bin = New-Object byte[] (2 * 1024 * 1024)
$rng.NextBytes($bin)
[System.IO.File]::WriteAllBytes((Join-Path $srcDir "binary_2mb.bin"), $bin)

$singleFile = Join-Path $srcDir "readme.txt"
$expectedCorpus = Get-TreeHashes $srcDir
$expectedSingle = @{ "readme.txt" = (Get-FileHash $singleFile -Algorithm SHA256).Hash }
$pwd = "InteropPwd#2026!"

$client = Start-QaClient $helperExe
try {
    Write-Output "`n=== Creating QuickArc Reference Archives ==="
    $qaZipNormal = Join-Path $work "qa_normal.zip"
    $qaZipStore  = Join-Path $work "qa_store.zip"
    $qaZipFast   = Join-Path $work "qa_fast.zip"
    $qaZipEnc    = Join-Path $work "qa_enc.zip"
    $qa7zNormal  = Join-Path $work "qa_normal.7z"
    $qa7zEnc     = Join-Path $work "qa_enc.7z"
    $qaZstSingle = Join-Path $work "qa_single.zst"
    $qaTarZst    = Join-Path $work "qa_bundle.tar.zst"
    $qaTarGz     = Join-Path $work "qa_bundle.tar.gz"

    foreach ($spec in @(
        @{ Fmt="zip";     Out=$qaZipNormal; In=@($srcDir);     Lvl="normal"; Pwd="";   He=$false },
        @{ Fmt="zip";     Out=$qaZipStore;  In=@($srcDir);     Lvl="store";  Pwd="";   He=$false },
        @{ Fmt="zip";     Out=$qaZipFast;   In=@($srcDir);     Lvl="fast";   Pwd="";   He=$false },
        @{ Fmt="zip";     Out=$qaZipEnc;    In=@($srcDir);     Lvl="normal"; Pwd=$pwd; He=$false },
        @{ Fmt="7z";      Out=$qa7zNormal;  In=@($srcDir);     Lvl="normal"; Pwd="";   He=$false },
        @{ Fmt="7z";      Out=$qa7zEnc;     In=@($srcDir);     Lvl="normal"; Pwd=$pwd; He=$true  },
        @{ Fmt="zst";     Out=$qaZstSingle; In=@($singleFile); Lvl="normal"; Pwd="";   He=$false },
        @{ Fmt="tar.zst"; Out=$qaTarZst;    In=@($srcDir);     Lvl="normal"; Pwd="";   He=$false },
        @{ Fmt="tar.gz";  Out=$qaTarGz;     In=@($srcDir);     Lvl="normal"; Pwd="";   He=$false }
    )) {
        $r = Invoke-QaRpc $client "create" @{
            format=$spec.Fmt; outputPath=$spec.Out; inputPaths=$spec.In;
            level=$spec.Lvl; password=$spec.Pwd; encryptHeaders=$spec.He
        }
        if (-not $r.ok) { throw "Failed creating $($spec.Out): $($r.code) $($r.errorMessage)" }
        Write-Output "  Created $(Split-Path $spec.Out -Leaf) ($([math]::Round((Get-Item $spec.Out).Length / 1KB, 1)) KB)"
    }

    # --- 1. NanaZip / 7-Zip CLI ---
    Write-Output "`n=== [1] NanaZip / 7-Zip CLI Bidirectional ==="
    if ($sevenZipCli) {
        foreach ($pair in @(
            @{ Arc=$qaZipNormal; Name="QuickArc zip(normal) -> NanaZip"; Pwd="" },
            @{ Arc=$qaZipStore;  Name="QuickArc zip(store)  -> NanaZip"; Pwd="" },
            @{ Arc=$qaZipFast;   Name="QuickArc zip(fast)   -> NanaZip"; Pwd="" },
            @{ Arc=$qaZipEnc;    Name="QuickArc zip(enc)    -> NanaZip"; Pwd=$pwd },
            @{ Arc=$qa7zNormal;  Name="QuickArc 7z(normal)  -> NanaZip"; Pwd="" },
            @{ Arc=$qa7zEnc;     Name="QuickArc 7z(mhe=on)  -> NanaZip"; Pwd=$pwd }
        )) {
            $dst = Join-Path $work ("out_nz_" + [guid]::NewGuid().ToString("N"))
            $args = @("x", "-y", "-o$dst")
            if ($pair.Pwd) { $args += "-p$($pair.Pwd)" }
            $args += $pair.Arc
            & $sevenZipCli @args | Out-Null
            Assert-TreeMatch $expectedCorpus $dst $pair.Name "corpus/"
        }

        # Single zst -> NanaZip
        $dstZ = Join-Path $work "out_nz_zst"
        & $sevenZipCli x -y "-o$dstZ" $qaZstSingle | Out-Null
        $zFile = Get-ChildItem $dstZ -File | Select-Object -First 1
        if ($zFile -and (Get-FileHash $zFile.FullName -Algorithm SHA256).Hash -eq $expectedSingle["readme.txt"]) {
            $script:passed++; Write-Output "  [PASS] QuickArc zst(single)  -> NanaZip (SHA-256 verified)"
        } else {
            $script:failed++; Write-Output "  [FAIL] QuickArc zst(single)  -> NanaZip"
        }

        # tar.zst & tar.gz -> NanaZip (2-step extract)
        foreach ($t in @(@{ Arc=$qaTarZst; Name="QuickArc tar.zst     -> NanaZip" }, @{ Arc=$qaTarGz; Name="QuickArc tar.gz      -> NanaZip" })) {
            $dst1 = Join-Path $work ("out_nz_t1_" + [guid]::NewGuid().ToString("N"))
            $dst2 = Join-Path $work ("out_nz_t2_" + [guid]::NewGuid().ToString("N"))
            & $sevenZipCli x -y "-o$dst1" $t.Arc | Out-Null
            $innerTar = Get-ChildItem $dst1 -File | Select-Object -First 1
            & $sevenZipCli x -y "-o$dst2" $innerTar.FullName | Out-Null
            Assert-TreeMatch $expectedCorpus $dst2 $t.Name "corpus/"
        }

        # Reverse: NanaZip -> QuickArc
        $nzZipAes = Join-Path $work "nz_aes.zip"
        $nzZipZc  = Join-Path $work "nz_zipcrypto.zip"
        $nz7zHe   = Join-Path $work "nz_mhe.7z"
        $nz7zVol  = Join-Path $work "nz_vol.7z"
        Push-Location $srcDir
        & $sevenZipCli a -tzip -mem=AES256 "-p$pwd" $nzZipAes "." | Out-Null
        & $sevenZipCli a -tzip -mem=ZipCrypto "-p$pwd" $nzZipZc "." | Out-Null
        & $sevenZipCli a -t7z -mhe=on "-p$pwd" $nz7zHe "." | Out-Null
        & $sevenZipCli a -t7z -v700k $nz7zVol "." | Out-Null
        Pop-Location

        foreach ($rp in @(
            @{ Arc=$nzZipAes; Name="NanaZip zip(AES256)  -> QuickArc"; Pwds=@($pwd) },
            @{ Arc=$nzZipZc;  Name="NanaZip zip(ZipCryp) -> QuickArc"; Pwds=@($pwd) },
            @{ Arc=$nz7zHe;   Name="NanaZip 7z(mhe=on)   -> QuickArc"; Pwds=@($pwd) }
        )) {
            $dst = Join-Path $work ("out_qa_nz_" + [guid]::NewGuid().ToString("N"))
            $r = Invoke-QaRpc $client "extract" @{ archivePath=$rp.Arc; destDir=$dst; mode="here"; passwordCandidates=$rp.Pwds }
            if (-not $r.ok) { $script:failed++; Write-Output "  [FAIL] $($rp.Name): $($r.code) $($r.errorMessage)" }
            else { Assert-TreeMatch $expectedCorpus $dst $rp.Name }
        }

        # Multi-volume .7z.001 check
        $vol001 = "$nz7zVol.001"
        if (Test-Path $vol001) {
            $pr = Invoke-QaRpc $client "probe" @{ archivePath=$vol001 }
            $dstV = Join-Path $work "out_qa_vol"
            $er = Invoke-QaRpc $client "extract" @{ archivePath=$vol001; destDir=$dstV; mode="here" }
            if ($pr.ok -and $pr.data.isMultiVolume -and $er.ok) {
                Assert-TreeMatch $expectedCorpus $dstV "NanaZip 7z.001 vol   -> QuickArc (ReadOnly=$($pr.data.readOnlyReason -ne ''))"
            } else {
                $script:failed++; Write-Output "  [FAIL] NanaZip 7z.001 vol -> QuickArc (isMultiVolume=$($pr.data.isMultiVolume), extractOk=$($er.ok))"
            }
        }
    } else {
        $script:skipped++; Write-Output "  [SKIP] NanaZip/7-Zip CLI not installed"
    }

    # --- 2. Windows bsdtar (libarchive) ---
    Write-Output "`n=== [2] Windows bsdtar (tar.exe) Bidirectional ==="
    foreach ($pair in @(
        @{ Arc=$qaZipNormal; Name="QuickArc zip(normal) -> bsdtar" },
        @{ Arc=$qaZipStore;  Name="QuickArc zip(store)  -> bsdtar" },
        @{ Arc=$qa7zNormal;  Name="QuickArc 7z(normal)  -> bsdtar" },
        @{ Arc=$qaTarZst;    Name="QuickArc tar.zst     -> bsdtar" },
        @{ Arc=$qaTarGz;     Name="QuickArc tar.gz      -> bsdtar" }
    )) {
        $dst = Join-Path $work ("out_tar_" + [guid]::NewGuid().ToString("N"))
        New-Item -ItemType Directory -Force -Path $dst | Out-Null
        & $tarExe -xf $pair.Arc -C $dst
        if ($LASTEXITCODE -ne 0) { $script:failed++; Write-Output "  [FAIL] $($pair.Name) (exit=$LASTEXITCODE)" }
        else { Assert-TreeMatch $expectedCorpus $dst $pair.Name "corpus/" }
    }

    # Reverse: bsdtar -> QuickArc
    $tarZip = Join-Path $work "bsdtar.zip"
    $tarGz  = Join-Path $work "bsdtar.tar.gz"
    $tarZst = Join-Path $work "bsdtar.tar.zst"
    $tarXz  = Join-Path $work "bsdtar.tar.xz"
    & $tarExe -cf $tarZip -C $srcDir .
    & $tarExe -czf $tarGz -C $srcDir .
    & $tarExe --zstd -cf $tarZst -C $srcDir .
    & $tarExe -cJf $tarXz -C $srcDir .
    foreach ($rp in @(
        @{ Arc=$tarZip; Name="bsdtar zip           -> QuickArc" },
        @{ Arc=$tarGz;  Name="bsdtar tar.gz        -> QuickArc" },
        @{ Arc=$tarZst; Name="bsdtar tar.zst       -> QuickArc" },
        @{ Arc=$tarXz;  Name="bsdtar tar.xz        -> QuickArc" }
    )) {
        $dst = Join-Path $work ("out_qa_tar_" + [guid]::NewGuid().ToString("N"))
        $r = Invoke-QaRpc $client "extract" @{ archivePath=$rp.Arc; destDir=$dst; mode="here" }
        if (-not $r.ok) { $script:failed++; Write-Output "  [FAIL] $($rp.Name): $($r.code) $($r.errorMessage)" }
        else { Assert-TreeMatch $expectedCorpus $dst $rp.Name }
    }

    # --- 3. .NET / PowerShell ZipFile ---
    Write-Output "`n=== [3] PowerShell / .NET ZipFile Bidirectional ==="
    $dstPs = Join-Path $work "out_ps_zip"
    [System.IO.Compression.ZipFile]::ExtractToDirectory($qaZipNormal, $dstPs)
    Assert-TreeMatch $expectedCorpus $dstPs "QuickArc zip(normal) -> .NET ZipFile" "corpus/"

    $psZip = Join-Path $work "dotnet_zipfile.zip"
    [System.IO.Compression.ZipFile]::CreateFromDirectory($srcDir, $psZip)
    $dstQaPs = Join-Path $work "out_qa_ps"
    $rPs = Invoke-QaRpc $client "extract" @{ archivePath=$psZip; destDir=$dstQaPs; mode="here" }
    if (-not $rPs.ok) { $script:failed++; Write-Output "  [FAIL] .NET ZipFile -> QuickArc: $($rPs.code)" }
    else { Assert-TreeMatch $expectedCorpus $dstQaPs ".NET ZipFile         -> QuickArc" }

    # --- 4. Python zipfile / tarfile ---
    Write-Output "`n=== [4] Python 3 zipfile / tarfile Bidirectional ==="
    if ($pythonExe) {
        $pyScript = @'
import sys, os, zipfile, tarfile, hashlib, json
work, src, qa_zip, qa_store, qa_enc, qa_tgz, pwd = sys.argv[1:8]

def check_extract(dst, name, expected, strip=""):
    actual = {}
    for root, _, files in os.walk(dst):
        for fn in files:
            fp = os.path.join(root, fn)
            rel = os.path.relpath(fp, dst).replace("\\", "/")
            if strip and rel.startswith(strip):
                rel = rel[len(strip):]
            with open(fp, "rb") as f:
                actual[rel] = hashlib.sha256(f.read()).hexdigest()
    ok = (actual == expected)
    print(f"PY_RESULT|{name}|{'PASS' if ok else 'FAIL'}|{len(actual)}")

expected = {}
for root, _, files in os.walk(src):
    for fn in files:
        fp = os.path.join(root, fn)
        rel = os.path.relpath(fp, src).replace("\\", "/")
        with open(fp, "rb") as f:
            expected[rel] = hashlib.sha256(f.read()).hexdigest()

for arc, name, pw in [(qa_zip, "QuickArc zip(normal) -> Python", None), (qa_store, "QuickArc zip(store)  -> Python", None), (qa_enc, "QuickArc zip(enc)    -> Python", pwd.encode())]:
    dst = os.path.join(work, "py_" + hashlib.md5(name.encode()).hexdigest())
    with zipfile.ZipFile(arc) as zf:
        zf.extractall(dst, pwd=pw)
    check_extract(dst, name, expected, "corpus/")

dst_tgz = os.path.join(work, "py_tgz")
with tarfile.open(qa_tgz, "r:gz") as tf:
    tf.extractall(dst_tgz)
check_extract(dst_tgz, "QuickArc tar.gz      -> Python", expected, "corpus/")

# Create Python archives for QuickArc reverse verify
for fn, comp in [("py_deflate.zip", zipfile.ZIP_DEFLATED), ("py_store.zip", zipfile.ZIP_STORED)]:
    outp = os.path.join(work, fn)
    with zipfile.ZipFile(outp, "w", compression=comp) as zf:
        for root, _, files in os.walk(src):
            for f in files:
                fp = os.path.join(root, f)
                rel = os.path.relpath(fp, src).replace("\\", "/")
                zf.write(fp, rel)

for fn, mode in [("py_gz.tar.gz", "w:gz"), ("py_bz2.tar.bz2", "w:bz2"), ("py_xz.tar.xz", "w:xz")]:
    outp = os.path.join(work, fn)
    with tarfile.open(outp, mode) as tf:
        tf.add(src, arcname=".")
'@
        $pyFile = Join-Path $work "py_interop.py"
        [System.IO.File]::WriteAllText($pyFile, $pyScript, [System.Text.Encoding]::UTF8)
        $pyOut = & $pythonExe $pyFile $work $srcDir $qaZipNormal $qaZipStore $qaZipEnc $qaTarGz $pwd
        foreach ($line in $pyOut) {
            if ($line -match "^PY_RESULT\|(.+)\|(PASS|FAIL)\|") {
                if ($Matches[2] -eq "PASS") { $script:passed++; Write-Output "  [PASS] $($Matches[1]) (SHA-256 verified)" }
                else { $script:failed++; Write-Output "  [FAIL] $($Matches[1])" }
            }
        }
        foreach ($rp in @(
            @{ Arc=(Join-Path $work "py_deflate.zip"); Name="Python zip(DEFLATED) -> QuickArc" },
            @{ Arc=(Join-Path $work "py_store.zip");   Name="Python zip(STORED)   -> QuickArc" },
            @{ Arc=(Join-Path $work "py_gz.tar.gz");   Name="Python tar.gz        -> QuickArc" },
            @{ Arc=(Join-Path $work "py_bz2.tar.bz2"); Name="Python tar.bz2       -> QuickArc" },
            @{ Arc=(Join-Path $work "py_xz.tar.xz");   Name="Python tar.xz        -> QuickArc" }
        )) {
            $dst = Join-Path $work ("out_qa_py_" + [guid]::NewGuid().ToString("N"))
            $r = Invoke-QaRpc $client "extract" @{ archivePath=$rp.Arc; destDir=$dst; mode="here" }
            if (-not $r.ok) { $script:failed++; Write-Output "  [FAIL] $($rp.Name): $($r.code) $($r.errorMessage)" }
            else { Assert-TreeMatch $expectedCorpus $dst $rp.Name }
        }
    } else {
        $script:skipped++; Write-Output "  [SKIP] Python not installed"
    }

    # --- 5. Optional WinRAR / Bandizip ---
    Write-Output "`n=== [5] WinRAR / Bandizip ==="
    if (-not $winRarExe) { $script:skipped++; Write-Output "  [SKIP] WinRAR not installed on this machine" }
    if (-not $bandizipExe) { $script:skipped++; Write-Output "  [SKIP] Bandizip not installed on this machine" }

    Write-Output "`n=== INTEROP SUMMARY ==="
    Write-Output "  PASSED : $script:passed"
    Write-Output "  FAILED : $script:failed"
    Write-Output "  SKIPPED: $script:skipped"
    if ($script:failed -gt 0) { throw "Interop verification had $script:failed failure(s)." }
} finally {
    Stop-QaClient $client
    if (Test-Path $work) { Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue }
}

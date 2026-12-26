$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$helperExe = Join-Path $root "build\native\src\ArchiveHelper\ArchiveHelper.exe"
if (-not (Test-Path $helperExe)) { throw "ArchiveHelper.exe missing. Run build-all.ps1 first." }

$sevenZipCli = @("$env:LOCALAPPDATA\Microsoft\WindowsApps\NanaZipC.exe", "$env:LOCALAPPDATA\Microsoft\WindowsApps\7z.exe", "C:\Program Files\7-Zip\7z.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
$tarExe = "C:\Windows\System32\tar.exe"

function Start-QaClient {
    param([string]$ExePath)
    $pipeName = "QuickArc.Bench.$([guid]::NewGuid().ToString('N'))"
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
    $req = @{ protocolVersion = 1; requestId = [guid]::NewGuid().ToString("N"); method = $Method; params = $Params } | ConvertTo-Json -Depth 6 -Compress
    $bytes = [System.Text.Encoding]::UTF8.GetBytes($req)
    $Client.Pipe.Write([System.BitConverter]::GetBytes([uint32]$bytes.Length), 0, 4)
    $Client.Pipe.Write($bytes, 0, $bytes.Length)
    $Client.Pipe.Flush()
    while ($true) {
        $hdr = New-Object byte[] 4; $read = 0
        while ($read -lt 4) { $n = $Client.Pipe.Read($hdr, $read, 4 - $read); if ($n -le 0) { throw "EOF" }; $read += $n }
        $len = [System.BitConverter]::ToUInt32($hdr, 0)
        $body = New-Object byte[] $len; $read = 0
        while ($read -lt $len) { $n = $Client.Pipe.Read($body, $read, $len - $read); if ($n -le 0) { throw "EOF" }; $read += $n }
        $resp = [System.Text.Encoding]::UTF8.GetString($body) | ConvertFrom-Json
        if ($resp.PSObject.Properties.Name -contains "event") { continue }
        return $resp
    }
}

$work = Join-Path $env:TEMP ("qa_bench_" + [guid]::NewGuid().ToString("N"))
$dataDir = Join-Path $work "data"
New-Item -ItemType Directory -Force -Path (Join-Path $dataDir "small") | Out-Null

Write-Output "=== Generating ~120 MB mixed realistic benchmark dataset ==="
# 80 MB compressible structured text/JSON
$chunkText = ("{`"ts`":`"2026-12-26T08:00:00Z`",`"service`":`"quickarc`",`"msg`":`"high throughput compression benchmark payload line`"}`n" * 1024)
$chunkBytes = [System.Text.Encoding]::UTF8.GetBytes($chunkText)
$fs1 = [System.IO.File]::Create((Join-Path $dataDir "logs_80mb.jsonl"))
while ($fs1.Position -lt 80MB) { $fs1.Write($chunkBytes, 0, $chunkBytes.Length) }
$fs1.Dispose()

# 36 MB incompressible random binary
$rng = New-Object System.Random(2026)
$bin = New-Object byte[] 4MB
$fs2 = [System.IO.File]::Create((Join-Path $dataDir "random_36mb.bin"))
for ($i = 0; $i -lt 9; $i++) { $rng.NextBytes($bin); $fs2.Write($bin, 0, $bin.Length) }
$fs2.Dispose()

# 300 small files
for ($i = 0; $i -lt 300; $i++) {
    [System.IO.File]::WriteAllText((Join-Path $dataDir "small\item_$i.txt"), ("sample small file $i " * 64))
}

$totalBytes = (Get-ChildItem $dataDir -Recurse -File | Measure-Object Length -Sum).Sum
$totalMb = [math]::Round($totalBytes / 1MB, 1)
Write-Output "Dataset ready: $totalMb MB across 302 files.`n"

$results = @()
$client = Start-QaClient $helperExe
try {
    foreach ($spec in @(
        @{ Tool="QuickArc"; Fmt="zip";     Lvl="store"  },
        @{ Tool="QuickArc"; Fmt="zip";     Lvl="fast"   },
        @{ Tool="QuickArc"; Fmt="zip";     Lvl="normal" },
        @{ Tool="QuickArc"; Fmt="7z";      Lvl="fast"   },
        @{ Tool="QuickArc"; Fmt="7z";      Lvl="normal" },
        @{ Tool="QuickArc"; Fmt="tar.zst"; Lvl="fast"   },
        @{ Tool="QuickArc"; Fmt="tar.zst"; Lvl="normal" }
    )) {
        $arc = Join-Path $work "qa_$($spec.Fmt)_$($spec.Lvl).$($spec.Fmt)"
        $dst = Join-Path $work "ext_qa_$($spec.Fmt)_$($spec.Lvl)"
        $swC = [System.Diagnostics.Stopwatch]::StartNew()
        $rC = Invoke-QaRpc $client "create" @{ format=$spec.Fmt; outputPath=$arc; inputPaths=@($dataDir); level=$spec.Lvl }
        $swC.Stop()
        if (-not $rC.ok) { throw "Create failed: $($rC.code) $($rC.errorMessage)" }
        $arcMb = [math]::Round((Get-Item $arc).Length / 1MB, 1)

        $swE = [System.Diagnostics.Stopwatch]::StartNew()
        $rE = Invoke-QaRpc $client "extract" @{ archivePath=$arc; destDir=$dst; mode="here" }
        $swE.Stop()
        if (-not $rE.ok) { throw "Extract failed: $($rE.code) $($rE.errorMessage)" }

        $cSpd = [math]::Round($totalMb / [math]::Max(0.01, $swC.Elapsed.TotalSeconds), 1)
        $eSpd = [math]::Round($totalMb / [math]::Max(0.01, $swE.Elapsed.TotalSeconds), 1)
        $results += [PSCustomObject]@{
            Engine=$spec.Tool; Format="$($spec.Fmt) ($($spec.Lvl))"; SizeMB=$arcMb;
            RatioPct=[math]::Round($arcMb * 100.0 / $totalMb, 1);
            CompressMs=$swC.ElapsedMilliseconds; CompMBs=$cSpd;
            ExtractMs=$swE.ElapsedMilliseconds; ExtMBs=$eSpd
        }
        Remove-Item $dst -Recurse -Force -ErrorAction SilentlyContinue
    }

    if ($sevenZipCli) {
        foreach ($spec in @(
            @{ Fmt="zip"; Lvl="-mx=1"; Name="zip (fast)" },
            @{ Fmt="zip"; Lvl="-mx=5"; Name="zip (normal)" },
            @{ Fmt="7z";  Lvl="-mx=1"; Name="7z (fast)" },
            @{ Fmt="7z";  Lvl="-mx=5"; Name="7z (normal)" }
        )) {
            $arc = Join-Path $work "nz_$($spec.Name -replace '[^a-zA-Z0-9]','_').$($spec.Fmt)"
            $dst = Join-Path $work "ext_nz_$($spec.Name -replace '[^a-zA-Z0-9]','_')"
            $swC = [System.Diagnostics.Stopwatch]::StartNew()
            & $sevenZipCli a "-t$($spec.Fmt)" $spec.Lvl -mmt=on $arc $dataDir | Out-Null
            $swC.Stop()
            $arcMb = [math]::Round((Get-Item $arc).Length / 1MB, 1)

            $swE = [System.Diagnostics.Stopwatch]::StartNew()
            & $sevenZipCli x -y "-o$dst" $arc | Out-Null
            $swE.Stop()

            $results += [PSCustomObject]@{
                Engine="NanaZipC"; Format=$spec.Name; SizeMB=$arcMb;
                RatioPct=[math]::Round($arcMb * 100.0 / $totalMb, 1);
                CompressMs=$swC.ElapsedMilliseconds; CompMBs=[math]::Round($totalMb / [math]::Max(0.01, $swC.Elapsed.TotalSeconds), 1);
                ExtractMs=$swE.ElapsedMilliseconds; ExtMBs=[math]::Round($totalMb / [math]::Max(0.01, $swE.Elapsed.TotalSeconds), 1)
            }
            Remove-Item $dst -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    # bsdtar tar.zst
    $tarZst = Join-Path $work "bsd.tar.zst"
    $dstT = Join-Path $work "ext_bsd"
    New-Item -ItemType Directory -Force -Path $dstT | Out-Null
    $swC = [System.Diagnostics.Stopwatch]::StartNew()
    & $tarExe --zstd -cf $tarZst -C $work "data"
    $swC.Stop()
    $arcMb = [math]::Round((Get-Item $tarZst).Length / 1MB, 1)
    $swE = [System.Diagnostics.Stopwatch]::StartNew()
    & $tarExe -xf $tarZst -C $dstT
    $swE.Stop()
    $results += [PSCustomObject]@{
        Engine="bsdtar"; Format="tar.zst (default)"; SizeMB=$arcMb;
        RatioPct=[math]::Round($arcMb * 100.0 / $totalMb, 1);
        CompressMs=$swC.ElapsedMilliseconds; CompMBs=[math]::Round($totalMb / [math]::Max(0.01, $swC.Elapsed.TotalSeconds), 1);
        ExtractMs=$swE.ElapsedMilliseconds; ExtMBs=[math]::Round($totalMb / [math]::Max(0.01, $swE.Elapsed.TotalSeconds), 1)
    }

    # PowerShell Compress-Archive / Expand-Archive (reference)
    $psZip = Join-Path $work "ps.zip"
    $dstPs = Join-Path $work "ext_ps"
    $swC = [System.Diagnostics.Stopwatch]::StartNew()
    Compress-Archive -Path $dataDir -DestinationPath $psZip -CompressionLevel Fastest -Force
    $swC.Stop()
    $arcMb = [math]::Round((Get-Item $psZip).Length / 1MB, 1)
    $swE = [System.Diagnostics.Stopwatch]::StartNew()
    Expand-Archive -Path $psZip -DestinationPath $dstPs -Force
    $swE.Stop()
    $results += [PSCustomObject]@{
        Engine="PowerShell"; Format="zip (Fastest)"; SizeMB=$arcMb;
        RatioPct=[math]::Round($arcMb * 100.0 / $totalMb, 1);
        CompressMs=$swC.ElapsedMilliseconds; CompMBs=[math]::Round($totalMb / [math]::Max(0.01, $swC.Elapsed.TotalSeconds), 1);
        ExtractMs=$swE.ElapsedMilliseconds; ExtMBs=[math]::Round($totalMb / [math]::Max(0.01, $swE.Elapsed.TotalSeconds), 1)
    }

    Write-Output "=== Benchmark Results ($totalMb MB mixed dataset, $([Environment]::ProcessorCount) CPU threads) ==="
    $results | Format-Table -AutoSize
} finally {
    try { $client.Pipe.Dispose() } catch {}
    try { if (-not $client.Proc.HasExited) { $client.Proc.Kill() } } catch {}
    if (Test-Path $work) { Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue }
}

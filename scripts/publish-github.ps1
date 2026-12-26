param(
    [string]$RepoName = "QuickArc",
    [switch]$Private,
    [string]$RemoteUrl = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
Push-Location $root
try {
    if (-not [string]::IsNullOrWhiteSpace($RemoteUrl)) {
        $existing = git remote get-url origin 2>$null
        if ($existing) {
            git remote set-url origin $RemoteUrl
        } else {
            git remote add origin $RemoteUrl
        }
        git push -u origin main --tags
        Write-Output "[PASS] Pushed main and tags to $RemoteUrl"
        exit 0
    }

    $gh = Get-Command gh -ErrorAction SilentlyContinue
    if (-not $gh) {
        throw "GitHub CLI (gh) not found. Pass -RemoteUrl 'https://github.com/<user>/<repo>.git' instead."
    }
    gh auth status 2>&1 | Out-Null
    if ($LASTEXITCODE -ne 0) {
        throw "GitHub CLI is not logged in yet. Run 'gh auth login' first, then re-run this script (or pass -RemoteUrl)."
    }

    $vis = if ($Private) { "--private" } else { "--public" }
    $existing = git remote get-url origin 2>$null
    if (-not $existing) {
        gh repo create $RepoName $vis --source=. --remote=origin --push
    } else {
        git push -u origin main
    }
    git push origin --tags
    Write-Output "[PASS] Published repository and tags to GitHub."
} finally {
    Pop-Location
}

<#
.SYNOPSIS
    Native Windows PowerShell entrypoint to build the Skyrim SE (GOG 1.6.1179.0) ARM64 Android APK.

.DESCRIPTION
    Runs the clean-room offline Docker build pipeline without requiring Git Bash or manual WSL2 commands.
    Requires Docker Desktop for Windows to be installed and running.

.EXAMPLE
    .\scripts\build-apk.ps1 -GogDir "C:\GOG Games\Skyrim Special Edition"

.EXAMPLE
    .\scripts\build-apk.ps1 -GogDir "D:\Games\SkyrimSE-GOG" -Jobs 4 -PullImage "ghcr.io/zwaetschge/skyrim-se64-builder:latest"
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true, HelpMessage = "Folder containing your legally owned GOG SkyrimSE.exe (1.6.1179.0)")]
    [string]$GogDir,

    [string]$OutDir = "",
    [string]$WorkDir = "",
    [int]$Jobs = [Environment]::ProcessorCount,
    [string]$Image = "skyrim-se64-builder:latest",
    [string]$PullImage = "ghcr.io/zwaetschge/skyrim-se64-builder:latest",
    [ValidateSet("all", "deps", "sidecar", "esp", "java", "lift", "driver", "apk")]
    [string]$Stage = "all",
    [switch]$NoBuildImage,
    [switch]$LocalBuildImage,
    [string]$Version = "0.1.0-se64",
    [int]$VersionCode = 11,
    [string]$Keystore = "",
    [string]$KeyAlias = "androiddebugkey",
    [string]$KsPass = "pass:android",
    [string]$KeyPass = "pass:android"
)

$ErrorActionPreference = "Stop"
$PinnedExeSha256 = "9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f"

$Repo = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if ([string]::IsNullOrWhiteSpace($OutDir))  { $OutDir  = Join-Path $Repo "out" }
if ([string]::IsNullOrWhiteSpace($WorkDir)) { $WorkDir = Join-Path $Repo "work" }

# 1. Verify Docker Desktop is installed and running
$dockerCmd = Get-Command docker -ErrorAction SilentlyContinue
if (-not $dockerCmd) {
    $fallbackBin = "C:\Program Files\Docker\Docker\resources\bin\docker.exe"
    if (Test-Path $fallbackBin) {
        $env:PATH = "$env:PATH;C:\Program Files\Docker\Docker\resources\bin"
        $dockerCmd = Get-Command docker -ErrorAction SilentlyContinue
    }
}
if (-not $dockerCmd) {
    Write-Error @"
Docker was not found on your system.
Please install Docker Desktop for Windows from https://www.docker.com/products/docker-desktop/,
start Docker Desktop, reopen PowerShell, and re-run this script.
"@
    exit 2
}

& docker info *> $null
if ($LASTEXITCODE -ne 0) {
    Write-Error "Docker is installed, but Docker Desktop is not running. Please start Docker Desktop, wait until it shows 'Running', and re-run this script."
    exit 2
}

# 2. Validate GOG SkyrimSE.exe (1.6.1179.0)
$GogDir = $GogDir.Trim().Trim('"')
if ((Test-Path $GogDir -PathType Leaf) -and ((Split-Path $GogDir -Leaf).ToLowerInvariant() -eq "skyrimse.exe")) {
    $GogDir = Split-Path $GogDir -Parent
}
if (-not (Test-Path $GogDir -PathType Container)) {
    Write-Error "GOG directory not found: $GogDir"
    exit 2
}
$GogDir = (Resolve-Path $GogDir).Path
$ExePath = Join-Path $GogDir "SkyrimSE.exe"
if (-not (Test-Path $ExePath -PathType Leaf)) {
    Write-Error "SkyrimSE.exe not found in: $GogDir (point -GogDir to the main game folder containing SkyrimSE.exe, not the Data\ subfolder)."
    exit 2
}
if (-not (Test-Path (Join-Path $GogDir "Skyrim_Default.ini") -PathType Leaf)) {
    Write-Error "Skyrim_Default.ini not found next to SkyrimSE.exe in: $GogDir"
    exit 2
}

Write-Host "==> [Host] Verifying GOG SkyrimSE.exe (1.6.1179.0) SHA-256..." -ForegroundColor Cyan
$GotSha = (Get-FileHash -Algorithm SHA256 -Path $ExePath).Hash.ToLowerInvariant()
if ($GotSha -ne $PinnedExeSha256) {
    Write-Error @"
SkyrimSE.exe SHA-256 mismatch!
  Expected (GOG 1.6.1179.0): $PinnedExeSha256
  Found:                     $GotSha
Only the unmodified GOG 1.6.1179.0 binary is supported (Steam 1.6.1170 will not match).
"@
    exit 2
}
Write-Host "    OK: $GotSha" -ForegroundColor Green

New-Item -ItemType Directory -Force -Path $OutDir, $WorkDir | Out-Null
$OutDir  = (Resolve-Path $OutDir).Path
$WorkDir = (Resolve-Path $WorkDir).Path

# 3. Pull prebuilt clean-room Docker builder image (or build locally if requested/unavailable)
$imgExists = $false
& docker image inspect $Image *> $null
if ($LASTEXITCODE -eq 0) { $imgExists = $true }

if (-not $LocalBuildImage -and -not $imgExists -and -not [string]::IsNullOrWhiteSpace($PullImage)) {
    Write-Host "==> [Host] Pulling prebuilt clean-room builder image ($PullImage)..." -ForegroundColor Cyan
    & docker pull $PullImage
    if ($LASTEXITCODE -eq 0) {
        & docker tag $PullImage $Image
        if ($LASTEXITCODE -eq 0) {
            $imgExists = $true
            $NoBuildImage = $true
        }
    } else {
        Write-Host "    Pull unavailable; falling back to local Docker image build..." -ForegroundColor Yellow
    }
}

if ($LocalBuildImage -or (-not $NoBuildImage -and -not $imgExists)) {
    Write-Host "==> [Host] Building clean-room Docker builder image ($Image)..." -ForegroundColor Cyan
    Write-Host "    (First build downloads Android NDK/SDK, Rust, FFmpeg, and DXVK sources ~10-20 min; cached afterwards.)"
    & docker build --progress=plain -f (Join-Path $Repo "docker\Dockerfile.builder") -t $Image $Repo
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

# 4. Run offline isolated 8-stage SE64 ARM64 build
Write-Host "==> [Host] Running offline isolated SE64 ARM64 build (stage=$Stage, jobs=$Jobs)..." -ForegroundColor Cyan
Write-Host "    (Full AOT compile of ~230,000 functions takes ~1-3 hours on first run; cached in work\.)"

$dockerArgs = @(
    "run", "--rm", "--network", "none",
    "-v", "${Repo}:/repo:ro",
    "-v", "${GogDir}:/gog:ro",
    "-v", "${WorkDir}:/work",
    "-v", "${OutDir}:/out"
)

if (-not [string]::IsNullOrWhiteSpace($Keystore)) {
    if (-not (Test-Path $Keystore -PathType Leaf)) {
        Write-Error "Keystore not found: $Keystore"
        exit 2
    }
    $KsAbs = (Resolve-Path $Keystore).Path
    $dockerArgs += @("-v", "${KsAbs}:/keystore.jks:ro")
}

$dockerArgs += @(
    "-e", "SE64_JOBS=$Jobs",
    "-e", "SE64_STAGE=$Stage",
    "-e", "SE64_VERSION_NAME=$Version",
    "-e", "SE64_VERSION_CODE=$VersionCode",
    "-e", "SE64_KEY_ALIAS=$KeyAlias",
    "-e", "SE64_KS_PASS=$KsPass",
    "-e", "SE64_KEY_PASS=$KeyPass",
    $Image,
    "-c", "tr -d '\r' < /repo/scripts/build-inside-docker.sh > /tmp/build-inside-docker.sh && exec /bin/bash /tmp/build-inside-docker.sh"
)

& docker @dockerArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "==> Build finished! Artifacts in: $OutDir" -ForegroundColor Green
Get-ChildItem $OutDir | Format-Table Name, Length, LastWriteTime -AutoSize

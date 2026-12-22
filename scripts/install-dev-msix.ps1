<#
.SYNOPSIS
    Installs or overwrites the local development MSIX package on Windows (loose-file registration).
    Requires Windows "Developer Mode" to be enabled; no code-signing certificate is needed.

.DESCRIPTION
    1) Optionally builds/repackages via scripts/package-windows.ps1 (-Build, or automatically if
       build/msix-stage/AppxManifest.xml does not exist yet).
    2) Removes any previously installed local Tonemap Appx/MSIX package (preventing same-version
       0x80073CFB errors and ExecutionAlias conflicts across dev/Store identities).
    3) Copies build/msix-stage into a dedicated build/msix-dev-installed directory so subsequent
       packaging runs do not collide with the live registered install folder.
    4) Registers build/msix-dev-installed/AppxManifest.xml via Add-AppxPackage -Register and
       verifies that `tonemap` and `tonemap-gui` are active in PATH.

.EXAMPLE
    # Install / overwrite using the already-staged build/msix-stage
    .\scripts\install-dev-msix.ps1

.EXAMPLE
    # Rebuild static GUI + CLI + MSIX stage, then install / overwrite
    .\scripts\install-dev-msix.ps1 -Build

.EXAMPLE
    # Rebuild C++ only (skip Vite) and install / overwrite
    .\scripts\install-dev-msix.ps1 -Build -SkipWebBuild

.EXAMPLE
    # Uninstall the local dev MSIX package
    .\scripts\install-dev-msix.ps1 -Uninstall
#>
[CmdletBinding()]
param(
    [switch]$Build,
    [switch]$SkipWebBuild,
    [switch]$SkipCppBuild,
    [switch]$Uninstall,
    [string]$Version = "",
    [string]$IdentityName = "",
    [string]$Publisher = "",
    [string]$PublisherDisplayName = ""
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$StageDir = Join-Path $RepoRoot "build\msix-stage"
$LiveDevDir = Join-Path $RepoRoot "build\msix-dev-installed"

function Get-InstalledTonemapPackages {
    @(Get-AppxPackage | Where-Object {
        $_.Name -eq "Tonemap.AudioSpectrogram" -or $_.Name -like "*.Tonemap"
    })
}

# 1. Handle -Uninstall
if ($Uninstall) {
    $existing = Get-InstalledTonemapPackages
    if ($existing.Count -eq 0) {
        Write-Host "No installed Tonemap MSIX package found." -ForegroundColor Yellow
        exit 0
    }
    foreach ($pkg in $existing) {
        Write-Host "==> Removing $($pkg.PackageFullName)..." -ForegroundColor Cyan
        Remove-AppxPackage -Package $pkg.PackageFullName
    }
    if (Test-Path $LiveDevDir) {
        Remove-Item -Recurse -Force $LiveDevDir -ErrorAction SilentlyContinue
    }
    Write-Host "Tonemap MSIX uninstalled." -ForegroundColor Green
    exit 0
}

# 2. Check Windows Developer Mode
$devRegPath = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\AppModelUnlock"
$devEnabled = $false
if (Test-Path $devRegPath) {
    $prop = Get-ItemProperty -Path $devRegPath -Name "AllowDevelopmentWithoutDevLicense" -ErrorAction SilentlyContinue
    if ($prop -and $prop.AllowDevelopmentWithoutDevLicense -eq 1) {
        $devEnabled = $true
    }
}
if (-not $devEnabled) {
    throw "Windows Developer Mode is not enabled. Enable it in Settings -> System -> For developers -> Developer Mode, then retry."
}

# 3. Build / stage if requested or missing
$StageManifest = Join-Path $StageDir "AppxManifest.xml"
if ($Build -or -not (Test-Path $StageManifest)) {
    Write-Host "==> Running package-windows.ps1 to produce latest MSIX stage..." -ForegroundColor Cyan
    $pkgArgs = @{}
    if ($SkipWebBuild)         { $pkgArgs.SkipWebBuild         = $true }
    if ($SkipCppBuild)         { $pkgArgs.SkipCppBuild         = $true }
    if ($Version)              { $pkgArgs.Version              = $Version }
    if ($IdentityName)         { $pkgArgs.IdentityName         = $IdentityName }
    if ($Publisher)            { $pkgArgs.Publisher            = $Publisher }
    if ($PublisherDisplayName) { $pkgArgs.PublisherDisplayName = $PublisherDisplayName }
    if (-not (Test-Path (Join-Path $RepoRoot "packaging\msix\msstore.local.json")) -and -not $IdentityName) {
        $pkgArgs.DevMsix = $true
    }
    & (Join-Path $PSScriptRoot "package-windows.ps1") @pkgArgs
    if ($LASTEXITCODE -ne 0) { throw "package-windows.ps1 failed." }
}

if (-not (Test-Path $StageManifest)) {
    throw "MSIX stage manifest not found at $StageManifest"
}

# 4. Ensure no running Tonemap GUI holds locks on the previous install dir
$runningGui = @(Get-Process -Name "tonemap-gui" -ErrorAction SilentlyContinue)
if ($runningGui.Count -gt 0) {
    throw "tonemap-gui.exe is currently running (PID: $($runningGui.Id -join ', ')). Close it first, then re-run install-dev-msix.ps1."
}

# 5. Uninstall any existing Tonemap MSIX package for clean overwrite (supports same-version & identity changes)
$existing = Get-InstalledTonemapPackages
foreach ($pkg in $existing) {
    Write-Host "==> Removing previous install: $($pkg.PackageFullName)..." -ForegroundColor Yellow
    Remove-AppxPackage -Package $pkg.PackageFullName
}

# 6. Mirror stage into dedicated live dev directory so future package-windows.ps1 runs do not clobber it
Write-Host "==> Copying MSIX payload to $LiveDevDir..." -ForegroundColor Cyan
if (Test-Path $LiveDevDir) {
    Remove-Item -Recurse -Force $LiveDevDir
}
Copy-Item -Recurse -Force $StageDir $LiveDevDir

$LiveManifest = Join-Path $LiveDevDir "AppxManifest.xml"
Write-Host "==> Registering development MSIX package..." -ForegroundColor Cyan
Add-AppxPackage -Register $LiveManifest

# 7. Verify installed package & ExecutionAliases
$installed = Get-InstalledTonemapPackages | Select-Object -First 1
if (-not $installed) {
    throw "Registration completed, but Tonemap package was not found via Get-AppxPackage."
}

Write-Host ""
Write-Host "Development MSIX installed successfully!" -ForegroundColor Green
$installed | Select-Object Name, Version, PackageFullName, InstallLocation | Format-List

$aliasDir = Join-Path $env:LOCALAPPDATA "Microsoft\WindowsApps"
$cliAlias = Join-Path $aliasDir "tonemap.exe"
$guiAlias = Join-Path $aliasDir "tonemap-gui.exe"
Write-Host "Execution Aliases:" -ForegroundColor Cyan
Write-Host "  CLI : $cliAlias ($(if (Test-Path $cliAlias) { 'OK' } else { 'pending PATH refresh' }))"
Write-Host "  GUI : $guiAlias ($(if (Test-Path $guiAlias) { 'OK' } else { 'pending PATH refresh' }))"

if (Test-Path $cliAlias) {
    Write-Host ""
    Write-Host "Verifying 'tonemap version':" -ForegroundColor Cyan
    & $cliAlias version
}

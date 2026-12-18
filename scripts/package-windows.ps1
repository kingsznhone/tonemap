<#
.SYNOPSIS
    Builds and packages Tonemap for Windows release:
      1) dist/Tonemap-<Version>-win64-portable.exe (standalone single-file GUI executable)
      2) dist/tonemap-<Version>-win64-cli.exe      (standalone single-file CLI executable)
      3) dist/Tonemap-<Version>-win64.msix         (Microsoft Store / MSIX package with GUI + CLI)

.EXAMPLE
    .\scripts\package-windows.ps1
.EXAMPLE
    .\scripts\package-windows.ps1 -Version 0.1.0 -IdentityName "12345Publisher.Tonemap" -Publisher "CN=XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX" -PublisherDisplayName "Your Name"
#>
[CmdletBinding()]
param(
    [string]$Version = "",
    [string]$IdentityName = "Tonemap.AudioSpectrogram",
    [string]$Publisher = "CN=TonemapDev",
    [string]$PublisherDisplayName = "Tonemap",
    [string]$VcpkgRoot = "",
    [switch]$SkipWebBuild,
    [switch]$SkipCppBuild
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

if (-not $VcpkgRoot) {
    if ($env:VCPKG_ROOT -and (Test-Path $env:VCPKG_ROOT)) {
        $VcpkgRoot = $env:VCPKG_ROOT
    } elseif ($env:VCPKG_INSTALLATION_ROOT -and (Test-Path $env:VCPKG_INSTALLATION_ROOT)) {
        $VcpkgRoot = $env:VCPKG_INSTALLATION_ROOT
    } else {
        $VcpkgRoot = "C:\Users\kings\Documents\GitHub\vcpkg"
    }
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$PrevEnvVersion = $env:TONEMAP_VERSION
if (-not $Version) {
    if ($PrevEnvVersion -and $PrevEnvVersion.Trim()) {
        $Version = $PrevEnvVersion.Trim()
    } elseif (Test-Path (Join-Path $RepoRoot "VERSION")) {
        $Version = (Get-Content -Raw -Encoding UTF8 (Join-Path $RepoRoot "VERSION")).Trim()
    } else {
        $Version = "0.1.0"
    }
}
$Version = $Version -replace '^[vV]', ''

if ($Version -match '^(\d+\.\d+\.\d+)') {
    $MsixVersion = "$($Matches[1]).0"
} else {
    throw "Invalid SemVer version '$Version' (expected e.g. 0.1.0 or 1.2.3-rc.1)."
}
Write-Host "==> Packaging Tonemap v$Version (MSIX: $MsixVersion)" -ForegroundColor Green

$DistDir = Join-Path $RepoRoot "dist"
$StaticGuiExe = Join-Path $RepoRoot "build\release-static\host\tonemap-gui.exe"
$StaticCliExe = Join-Path $RepoRoot "build\release-static\core\tonemap.exe"

try {
$env:TONEMAP_VERSION = $Version

function Find-SdkTool([string]$ToolName) {
    $kitsBin = "C:\Program Files (x86)\Windows Kits\10\bin"
    $found = Get-ChildItem $kitsBin -Recurse -Filter $ToolName -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -like "*\x64\*" } |
        Sort-Object FullName -Descending |
        Select-Object -First 1
    if (-not $found) {
        throw "Could not find $ToolName in $kitsBin. Install Windows 10/11 SDK."
    }
    return $found.FullName
}

function Find-VcVars64 {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $inst = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
        if ($inst) {
            $cand = Join-Path $inst "VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path $cand) { return $cand }
        }
    }
    $candidates = @(
        "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    )
    foreach ($c in $candidates) {
        if (Test-Path $c) { return $c }
    }
    throw "Could not locate vcvars64.bat."
}

# 1. Build frontend bundle (web/dist)
if (-not $SkipWebBuild) {
    Write-Host "==> [1/4] Building web frontend..." -ForegroundColor Cyan
    Push-Location (Join-Path $RepoRoot "web")
    try {
        npm run build
        if ($LASTEXITCODE -ne 0) { throw "npm run build failed." }
    } finally {
        Pop-Location
    }
}

# 2. Configure & build static single-EXE binaries (tonemap-gui.exe + tonemap.exe)
if (-not $SkipCppBuild) {
    Write-Host "==> [2/4] Building static tonemap-gui.exe + tonemap.exe (x64-windows-static)..." -ForegroundColor Cyan
    $vcvars = Find-VcVars64
    $toolchain = (Join-Path $VcpkgRoot "scripts\buildsystems\vcpkg.cmake") -replace '\\', '/'
    $installedDir = (Join-Path $RepoRoot "vcpkg_installed_static") -replace '\\', '/'
    $cmd = "call `"$vcvars`" >nul && cmake --preset release-static `"-DCMAKE_TOOLCHAIN_FILE=$toolchain`" `"-DVCPKG_INSTALLED_DIR=$installedDir`" && cmake --build --preset release-static"
    cmd.exe /c $cmd
    if ($LASTEXITCODE -ne 0) { throw "CMake release-static build failed." }
}

if (-not (Test-Path $StaticGuiExe)) {
    throw "Static GUI executable not found at $StaticGuiExe"
}
if (-not (Test-Path $StaticCliExe)) {
    throw "Static CLI executable not found at $StaticCliExe"
}

# 3. Stage portable single-EXE binaries (clean stale release files first to avoid launching old versions)
Write-Host "==> [3/4] Writing standalone portable executables (GUI + CLI)..." -ForegroundColor Cyan
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null
Get-ChildItem -Path $DistDir -Filter "*tonemap-*-win64*" -File -ErrorAction SilentlyContinue | Remove-Item -Force
$PortableGuiOut = Join-Path $DistDir "Tonemap-$Version-win64-portable.exe"
$PortableCliOut = Join-Path $DistDir "tonemap-$Version-win64-cli.exe"
Copy-Item -Force $StaticGuiExe $PortableGuiOut
Copy-Item -Force $StaticCliExe $PortableCliOut

# 4. Stage & pack MSIX (contains tonemap-gui.exe + tonemap.exe + AppxManifest.xml + Assets/ + resources.pri)
Write-Host "==> [4/4] Packaging MSIX..." -ForegroundColor Cyan
$AssetsDir = Join-Path $RepoRoot "packaging\msix\Assets"
if (-not (Test-Path (Join-Path $AssetsDir "StoreLogo.png"))) {
    python (Join-Path $RepoRoot "packaging\msix\generate_assets.py")
    if ($LASTEXITCODE -ne 0) { throw "generate_assets.py failed." }
}

$StageDir = Join-Path $RepoRoot "build\msix-stage"
if (Test-Path $StageDir) { Remove-Item -Recurse -Force $StageDir }
New-Item -ItemType Directory -Force -Path $StageDir | Out-Null

Copy-Item -Force $StaticGuiExe (Join-Path $StageDir "tonemap-gui.exe")
Copy-Item -Force $StaticCliExe (Join-Path $StageDir "tonemap.exe")
Copy-Item -Recurse -Force $AssetsDir (Join-Path $StageDir "Assets")

$ManifestTemplate = Get-Content -Raw -Encoding UTF8 (Join-Path $RepoRoot "packaging\msix\AppxManifest.xml.in")
$ManifestXml = $ManifestTemplate `
    -replace '@MSIX_IDENTITY_NAME@', $IdentityName `
    -replace '@MSIX_PUBLISHER@', $Publisher `
    -replace '@MSIX_PUBLISHER_DISPLAY_NAME@', $PublisherDisplayName `
    -replace '@MSIX_VERSION@', $MsixVersion
[System.IO.File]::WriteAllText((Join-Path $StageDir "AppxManifest.xml"), $ManifestXml, (New-Object System.Text.UTF8Encoding($false)))

$MakePri = Find-SdkTool "makepri.exe"
$MakeAppx = Find-SdkTool "makeappx.exe"
$PriConfig = Join-Path $RepoRoot "build\priconfig.xml"

& $MakePri createconfig /cf $PriConfig /dq en-US /o | Out-Null
if ($LASTEXITCODE -ne 0) { throw "makepri createconfig failed." }
# Keep a single unified resources.pri for standalone .msix (avoid split .scale-200.pri meant for .msixbundle)
$priXml = Get-Content -Raw -Encoding UTF8 $PriConfig
$priXml = [regex]::Replace($priXml, '(?s)<packaging>.*?</packaging>', '')
[System.IO.File]::WriteAllText($PriConfig, $priXml, (New-Object System.Text.UTF8Encoding($false)))
& $MakePri new /pr $StageDir /cf $PriConfig /mn (Join-Path $StageDir "AppxManifest.xml") /of (Join-Path $StageDir "resources.pri") /o | Out-Null
if ($LASTEXITCODE -ne 0) { throw "makepri new failed." }

$MsixOut = Join-Path $DistDir "Tonemap-$Version-win64.msix"
& $MakeAppx pack /d $StageDir /p $MsixOut /o
if ($LASTEXITCODE -ne 0) { throw "makeappx pack failed." }

Write-Host ""
Write-Host "Release artifacts ready:" -ForegroundColor Green
Get-Item $PortableGuiOut, $PortableCliOut, $MsixOut | Select-Object Name, @{Name="SizeMB";Expression={[math]::Round($_.Length / 1MB, 2)}}, FullName | Format-Table -AutoSize
} finally {
    if ($null -eq $PrevEnvVersion) {
        Remove-Item Env:TONEMAP_VERSION -ErrorAction SilentlyContinue
    } else {
        $env:TONEMAP_VERSION = $PrevEnvVersion
    }
}

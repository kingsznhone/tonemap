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
    [string]$IdentityName = "",
    [string]$Publisher = "",
    [string]$PublisherDisplayName = "",
    [string]$VcpkgRoot = "",
    [switch]$SkipWebBuild,
    [switch]$SkipCppBuild,
    [switch]$SkipMsix,
    [switch]$DevMsix
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

if (-not $VcpkgRoot) {
    if ($env:VCPKG_ROOT -and (Test-Path $env:VCPKG_ROOT)) {
        $VcpkgRoot = $env:VCPKG_ROOT
    } elseif ($env:VCPKG_INSTALLATION_ROOT -and (Test-Path $env:VCPKG_INSTALLATION_ROOT)) {
        $VcpkgRoot = $env:VCPKG_INSTALLATION_ROOT
    } elseif (-not $SkipCppBuild) {
        throw "vcpkg root not found. Set the VCPKG_ROOT environment variable or pass -VcpkgRoot <path>."
    }
} elseif (-not $SkipCppBuild -and -not (Test-Path $VcpkgRoot)) {
    throw "Specified -VcpkgRoot path does not exist: '$VcpkgRoot'. Set VCPKG_ROOT or pass a valid -VcpkgRoot <path>."
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path

# Resolve MSIX identity: explicit CLI params -> local git-ignored msstore.local.json -> optional -DevMsix fallback
$LocalStoreJson = Join-Path $RepoRoot "packaging\msix\msstore.local.json"
$MsixSkipReason = ""
$DoMsix = -not $SkipMsix

if ($DoMsix -and (Test-Path $LocalStoreJson)) {
    $storeCfg = Get-Content -Raw -Encoding UTF8 $LocalStoreJson | ConvertFrom-Json
    if (-not $IdentityName -and $storeCfg.PSObject.Properties["identityName"]) {
        $IdentityName = [string]$storeCfg.identityName
    }
    if (-not $Publisher -and $storeCfg.PSObject.Properties["publisher"]) {
        $Publisher = [string]$storeCfg.publisher
    }
    if (-not $PublisherDisplayName -and $storeCfg.PSObject.Properties["publisherDisplayName"]) {
        $PublisherDisplayName = [string]$storeCfg.publisherDisplayName
    }
    Write-Host "==> Loaded Microsoft Store identity from packaging/msix/msstore.local.json" -ForegroundColor Cyan
}

$HasCompleteIdentity = (-not [string]::IsNullOrWhiteSpace($IdentityName)) `
    -and (-not [string]::IsNullOrWhiteSpace($Publisher)) `
    -and (-not [string]::IsNullOrWhiteSpace($PublisherDisplayName))
$HasPlaceholderIdentity = ($IdentityName -match '12345YourPublisher') -or ($Publisher -match 'XXXXXXXX')

if ($DoMsix -and (-not $HasCompleteIdentity -or $HasPlaceholderIdentity)) {
    if ($DevMsix) {
        if (-not $IdentityName)         { $IdentityName         = "Tonemap.AudioSpectrogram" }
        if (-not $Publisher)            { $Publisher            = "CN=TonemapDev" }
        if (-not $PublisherDisplayName) { $PublisherDisplayName = "Tonemap" }
        Write-Host "==> Using local development MSIX identity (-DevMsix): $IdentityName ($Publisher)" -ForegroundColor Yellow
    } else {
        $DoMsix = $false
        if (-not (Test-Path $LocalStoreJson)) {
            $MsixSkipReason = "missing"
        } else {
            $MsixSkipReason = "incomplete"
        }
    }
}

function Show-MsStoreIdentityGuide([string]$Reason) {
    Write-Host ""
    if ($Reason -eq "incomplete") {
        Write-Host "[WARN] Skipped MSIX packaging: packaging/msix/msstore.local.json is incomplete or still contains placeholders." -ForegroundColor Yellow
    } else {
        Write-Host "[WARN] Skipped MSIX packaging: packaging/msix/msstore.local.json was not found." -ForegroundColor Yellow
    }
    Write-Host "       Portable GUI & CLI executables were still built normally." -ForegroundColor DarkYellow
    Write-Host ""
    Write-Host "How to restore packaging/msix/msstore.local.json from Microsoft Partner Center:" -ForegroundColor Cyan
    Write-Host "  1. Open Partner Center -> Apps and games -> Tonemap -> Product management -> Product Identity"
    Write-Host "  2. Copy packaging/msix/msstore.local.example.json to packaging/msix/msstore.local.json"
    Write-Host "  3. Fill in the 3 required fields (others are optional reference metadata):"
    Write-Host ""
    Write-Host @'
  {
    "identityName": "<Package/Identity/Name>",
    "publisher": "<Package/Identity/Publisher, e.g. CN=XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX>",
    "publisherDisplayName": "<Package/Properties/PublisherDisplayName>",
    "pfn": "<Optional: Package Family Name (PFN)>",
    "storeId": "<Optional: Store ID, e.g. 9XXXXXXXXXXX>",
    "storeUrl": "<Optional: https://apps.microsoft.com/detail/...>",
    "storeProtocolLink": "<Optional: ms-windows-store://pdp/?productid=...>",
    "msaAppId": "<Optional: App ID>"
  }
'@ -ForegroundColor Gray
    Write-Host "Tip: To build an unsigned local dev MSIX for sideload testing without Store credentials, pass -DevMsix." -ForegroundColor DarkGray
    Write-Host ""
}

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
$GuiExe = Join-Path $RepoRoot "build\release\host\tonemap-gui.exe"
$CliExe = Join-Path $RepoRoot "build\release\core\tonemap.exe"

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

# 2. Configure & build single-EXE binaries (tonemap-gui.exe + tonemap.exe)
if (-not $SkipCppBuild) {
    Write-Host "==> [2/4] Building tonemap-gui.exe + tonemap.exe (x64-windows-static)..." -ForegroundColor Cyan
    $vcvars = Find-VcVars64
    $toolchain = (Join-Path $VcpkgRoot "scripts\buildsystems\vcpkg.cmake") -replace '\\', '/'
    $cmd = "call `"$vcvars`" >nul && cmake --preset release `"-DCMAKE_TOOLCHAIN_FILE=$toolchain`" -DTONEMAP_EMBED_WEB_DIST=ON && cmake --build --preset release --target tonemap-gui tonemap --parallel"
    cmd.exe /c $cmd
    if ($LASTEXITCODE -ne 0) { throw "CMake release build failed." }
}

if (-not (Test-Path $GuiExe)) {
    throw "GUI executable not found at $GuiExe"
}
if (-not (Test-Path $CliExe)) {
    throw "CLI executable not found at $CliExe"
}

# 3. Stage portable single-EXE binaries (clean stale versions; tolerate file lock if user has current EXE open)
Write-Host "==> [3/4] Writing standalone portable executables (GUI + CLI)..." -ForegroundColor Cyan
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null
$PortableGuiOut = Join-Path $DistDir "Tonemap-$Version-win64-portable.exe"
$PortableCliOut = Join-Path $DistDir "tonemap-$Version-win64-cli.exe"
$MsixOut = Join-Path $DistDir "Tonemap-$Version-win64.msix"
$KeepNames = @(
    (Split-Path -Leaf $PortableGuiOut),
    (Split-Path -Leaf $PortableCliOut),
    (Split-Path -Leaf $MsixOut)
)
Get-ChildItem -Path $DistDir -Filter "*tonemap-*-win64*" -File -ErrorAction SilentlyContinue |
    Where-Object { $KeepNames -notcontains $_.Name } |
    Remove-Item -Force -ErrorAction SilentlyContinue

foreach ($pair in @(@($GuiExe, $PortableGuiOut), @($CliExe, $PortableCliOut))) {
    try {
        Copy-Item -Force $pair[0] $pair[1]
    } catch {
        Write-Warning "Could not overwrite locked file '$($pair[1])' (close running process to refresh it); continuing MSIX packaging."
    }
}

# 4. Stage & pack MSIX (contains tonemap-gui.exe + tonemap.exe + AppxManifest.xml + Assets/ + resources.pri)
$MsixOut = Join-Path $DistDir "Tonemap-$Version-win64.msix"
if ($DoMsix) {
    Write-Host "==> [4/4] Packaging MSIX..." -ForegroundColor Cyan
    $AssetsDir = Join-Path $RepoRoot "packaging\msix\Assets"
    if (-not (Test-Path (Join-Path $AssetsDir "StoreLogo.png"))) {
        python (Join-Path $RepoRoot "packaging\msix\generate_assets.py")
        if ($LASTEXITCODE -ne 0) { throw "generate_assets.py failed." }
    }

    $StageDir = Join-Path $RepoRoot "build\msix-stage"
    if (Test-Path $StageDir) { Remove-Item -Recurse -Force $StageDir }
    New-Item -ItemType Directory -Force -Path $StageDir | Out-Null

    Copy-Item -Force $GuiExe (Join-Path $StageDir "tonemap-gui.exe")
    Copy-Item -Force $CliExe (Join-Path $StageDir "tonemap.exe")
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

    & $MakeAppx pack /d $StageDir /p $MsixOut /o
    if ($LASTEXITCODE -ne 0) { throw "makeappx pack failed." }
} elseif ($SkipMsix) {
    Write-Host "==> [4/4] Skipping MSIX packaging (-SkipMsix)" -ForegroundColor Yellow
} else {
    Write-Host "==> [4/4] Skipping MSIX packaging (Microsoft Store identity not configured)" -ForegroundColor Yellow
    Show-MsStoreIdentityGuide $MsixSkipReason
}

$artifacts = @($PortableGuiOut, $PortableCliOut)
if ($DoMsix) {
    $artifacts += $MsixOut
}

Write-Host ""
Write-Host "Release artifacts ready:" -ForegroundColor Green
Get-Item $artifacts | Select-Object Name, @{Name="SizeMB";Expression={[math]::Round($_.Length / 1MB, 2)}}, FullName | Format-Table -AutoSize
} finally {
    if ($null -eq $PrevEnvVersion) {
        Remove-Item Env:TONEMAP_VERSION -ErrorAction SilentlyContinue
    } else {
        $env:TONEMAP_VERSION = $PrevEnvVersion
    }
}

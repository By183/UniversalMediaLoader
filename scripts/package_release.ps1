<#
.SYNOPSIS
    Reproducible Windows Release packager for Universal Media Loader.

.DESCRIPTION
    Performs a clean Release CMake build with UML_EMBED_FFMPEG=OFF, runs deterministic CTest
    suites with an isolated temp profile, verifies pinned SHA-256 hashes for ffmpeg.exe,
    ffprobe.exe, yt-dlp.exe, and tools\qjs.exe (failing immediately on any mismatch), stages
    UniversalMediaLoader.exe with windeployqt, copies VC++ CRT DLLs, places ffmpeg.exe,
    ffprobe.exe, and qjs.exe under tools\, extracts verbatim THIRD_PARTY_LICENSES.txt from
    the shipped yt-dlp.exe into licenses\, verifies clean-PATH image plugins + tools layout +
    F-11 env-override guard, verifies PE import closure (dumpbin.exe), and packs the final
    UniversalMediaLoader-v<version>-win64.zip archive.

.PARAMETER QtDir
    Path to the Qt 6 MSVC prefix (e.g. C:\Qt\6.8.3\msvc2022_64).

.PARAMETER FfmpegDir
    Directory containing pinned ffmpeg.exe and ffprobe.exe (default: <repo>\ffmpeg).

.PARAMETER OutputDir
    Output directory for the clean build tree, staging folder, and final zip archive
    (default: <repo>\out\release).

.PARAMETER VcRedistDir
    Optional path to Microsoft.VC*.CRT x64 redistributable folder.

.PARAMETER YtDlpTag
    Pinned yt-dlp GitHub release tag to bundle (default: "2026.12.12"; "latest" is rejected).

.PARAMETER QuickJsNgTag
    Pinned QuickJS-NG GitHub release tag to bundle as tools\qjs.exe (default: "v0.18.0").

.PARAMETER LocalYtDlpExe
    Optional local path to an already-downloaded official yt-dlp.exe (still SHA-256 & --version verified).

.PARAMETER LocalQjsExe
    Optional local path to an already-downloaded official qjs.exe (still SHA-256 & --version verified).

.PARAMETER SkipTests
    Skip running ctest after building (default: false; tests run by default).
#>
[CmdletBinding()]
param(
    [string]$QtDir = "",
    [string]$FfmpegDir = "",
    [string]$OutputDir = "",
    [string]$VcRedistDir = "",
    [string]$YtDlpTag = "2026.12.12",
    [string]$QuickJsNgTag = "v0.18.0",
    [string]$LocalYtDlpExe = "",
    [string]$LocalQjsExe = "",
    [switch]$SkipTests
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

# Pinned release binary checksums (packaging fails immediately on any mismatch)
$PinnedFfmpegVersionTag = "7.1-essentials_build-www.gyan.dev"
$PinnedFfmpegSha256     = "2ce797a0f88d7f067180338fb227f7b1928ea727bd9a4d7a1d022f7c52af71a3"
$PinnedFfprobeSha256    = "436bf02524d50135ed9965b90d1e0ad7f26c5c236132613a2edb87ef8b6873d0"
$PinnedYtDlpTag         = "2026.12.12"
$PinnedYtDlpSha256      = "4ecf269cf8d492df9a1e5c8b52658a2b531bb18cb7739045229707fa3d8c76b6"
$PinnedQuickJsTag       = "v0.18.0"
$PinnedQuickJsSha256    = "ff03398d74ea6e6bd3a8e58058f7003225abcac229d7d57775b7aaae812a49c7"

function Resolve-RepoRoot {
    $scriptDir = Split-Path -Parent $PSCommandPath
    return (Resolve-Path (Join-Path $scriptDir "..")).Path
}

function Resolve-QtPrefix([string]$InputQtDir) {
    if ($InputQtDir) {
        if (-not (Test-Path (Join-Path $InputQtDir "bin\windeployqt.exe"))) {
            throw "windeployqt.exe not found under -QtDir: $InputQtDir"
        }
        return (Resolve-Path $InputQtDir).Path
    }
    foreach ($cand in @($env:CMAKE_PREFIX_PATH, $env:Qt6_DIR)) {
        if ($cand -and (Test-Path (Join-Path $cand "bin\windeployqt.exe"))) {
            return (Resolve-Path $cand).Path
        }
    }
    $autoQt = Get-ChildItem "C:\Qt\6.*\msvc*_64" -Directory -ErrorAction SilentlyContinue |
        Sort-Object {
            try { [version]$_.Parent.Name } catch { [version]"0.0.0" }
        } -Descending |
        Select-Object -First 1
    if ($autoQt -and (Test-Path (Join-Path $autoQt.FullName "bin\windeployqt.exe"))) {
        return $autoQt.FullName
    }
    throw "Could not locate Qt 6 MSVC prefix. Pass -QtDir (e.g. C:\Qt\6.8.3\msvc2022_64)."
}

function Find-VsInstallPath {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $found = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
        if ($found -and (Test-Path $found)) {
            return $found.Trim()
        }
    }
    $fallback = Get-ChildItem (Join-Path $env:ProgramFiles "Microsoft Visual Studio") -Directory -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending |
        ForEach-Object { Get-ChildItem $_.FullName -Directory -ErrorAction SilentlyContinue } |
        Where-Object { Test-Path (Join-Path $_.FullName "VC\Redist\MSVC") } |
        Select-Object -First 1
    if ($fallback) {
        return $fallback.FullName
    }
    return ""
}

function Resolve-VcRedistCrtDir([string]$InputDir) {
    if ($InputDir) {
        if (-not (Test-Path $InputDir)) {
            throw "Provided -VcRedistDir does not exist: $InputDir"
        }
        return (Resolve-Path $InputDir).Path
    }
    $vsRoot = Find-VsInstallPath
    if (-not $vsRoot) {
        throw "Could not locate Visual Studio installation for VC++ CRT DLLs. Pass -VcRedistDir."
    }
    $msvcRedistBase = Join-Path $vsRoot "VC\Redist\MSVC"
    if (-not (Test-Path $msvcRedistBase)) {
        throw "VC\Redist\MSVC not found under $vsRoot. Pass -VcRedistDir."
    }
    $crtDir = Get-ChildItem $msvcRedistBase -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match '^\d+\.' } |
        Sort-Object { [version]$_.Name } -Descending |
        ForEach-Object {
            Get-ChildItem (Join-Path $_.FullName "x64") -Directory -Filter "Microsoft.VC*.CRT" -ErrorAction SilentlyContinue
        } |
        Select-Object -First 1
    if (-not $crtDir) {
        throw "Could not locate x64 Microsoft.VC*.CRT folder under $msvcRedistBase. Pass -VcRedistDir."
    }
    return $crtDir.FullName
}

function Find-DumpbinExe {
    $vsRoot = Find-VsInstallPath
    if (-not $vsRoot) { return "" }
    $toolsBase = Join-Path $vsRoot "VC\Tools\MSVC"
    if (-not (Test-Path $toolsBase)) { return "" }
    $db = Get-ChildItem $toolsBase -Recurse -Filter "dumpbin.exe" -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match 'Hostx64\\x64\\dumpbin\.exe$' } |
        Sort-Object FullName -Descending |
        Select-Object -First 1
    if ($db) { return $db.FullName }
    return ""
}

function Extract-YtDlpThirdPartyLicenses([string]$YtDlpExePath, [string]$OutFilePath) {
    $bytes = [System.IO.File]::ReadAllBytes($YtDlpExePath)
    $cookiePos = -1
    for ($i = $bytes.Length - 8; $i -ge [Math]::Max(0, $bytes.Length - 65536); $i--) {
        if ($bytes[$i] -eq 0x4D -and $bytes[$i+1] -eq 0x45 -and $bytes[$i+2] -eq 0x49 -and $bytes[$i+3] -eq 0x0C -and
            $bytes[$i+4] -eq 0x0B -and $bytes[$i+5] -eq 0x0A -and $bytes[$i+6] -eq 0x0B -and $bytes[$i+7] -eq 0x0E) {
            $cookiePos = $i
            break
        }
    }
    if ($cookiePos -lt 0) {
        throw "PyInstaller archive cookie not found inside $YtDlpExePath"
    }
    $readBE32 = {
        param([byte[]]$b, [int]$o)
        return ([int]$b[$o] -shl 24) -bor ([int]$b[$o+1] -shl 16) -bor ([int]$b[$o+2] -shl 8) -bor [int]$b[$o+3]
    }
    $pkgLen = & $readBE32 $bytes ($cookiePos + 8)
    $tocOff = & $readBE32 $bytes ($cookiePos + 12)
    $tocLen = & $readBE32 $bytes ($cookiePos + 16)
    $archiveStart = ($cookiePos + 88) - $pkgLen
    $tocStart = $archiveStart + $tocOff
    $pos = $tocStart
    $end = $tocStart + $tocLen
    while ($pos -lt $end) {
        $entryLen = & $readBE32 $bytes $pos
        $dataOff  = & $readBE32 $bytes ($pos + 4)
        $compLen  = & $readBE32 $bytes ($pos + 8)
        $compFlag = $bytes[$pos + 16]
        $name = [System.Text.Encoding]::UTF8.GetString($bytes, $pos + 18, $entryLen - 18).Trim([char]0)
        if ($name -eq "THIRD_PARTY_LICENSES.txt") {
            $absOff = $archiveStart + $dataOff
            if ($compFlag -eq 1) {
                $ms = New-Object System.IO.MemoryStream($bytes, ($absOff + 2), ($compLen - 6))
                $ds = New-Object System.IO.Compression.DeflateStream($ms, [System.IO.Compression.CompressionMode]::Decompress)
                $sr = New-Object System.IO.StreamReader($ds, [System.Text.Encoding]::UTF8)
                $txt = $sr.ReadToEnd()
            } else {
                $txt = [System.Text.Encoding]::UTF8.GetString($bytes, $absOff, $compLen)
            }
            $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
            [System.IO.File]::WriteAllText($OutFilePath, ($txt -replace "`r?`n", "`r`n"), $utf8NoBom)
            return $txt.Length
        }
        $pos += $entryLen
    }
    throw "THIRD_PARTY_LICENSES.txt not found inside yt-dlp.exe PyInstaller archive: $YtDlpExePath"
}

if (-not $YtDlpTag -or $YtDlpTag -ieq "latest") {
    throw "Floating -YtDlpTag 'latest' is forbidden for reproducible releases; pass a pinned tag (default: $PinnedYtDlpTag)."
}
if (-not $QuickJsNgTag -or $QuickJsNgTag -ieq "latest") {
    throw "Floating -QuickJsNgTag 'latest' is forbidden for reproducible releases; pass a pinned tag (default: $PinnedQuickJsTag)."
}

$RepoRoot = Resolve-RepoRoot
$QtPrefix = Resolve-QtPrefix $QtDir
$WindeployQt = Join-Path $QtPrefix "bin\windeployqt.exe"
$ResolvedFfmpegDir = if ($FfmpegDir) { (Resolve-Path $FfmpegDir).Path } else { Join-Path $RepoRoot "ffmpeg" }
$ResolvedOutputDir = if ($OutputDir) { $OutputDir } else { Join-Path $RepoRoot "out\release" }
$ResolvedVcCrtDir = Resolve-VcRedistCrtDir $VcRedistDir

$SrcFfmpegExe  = Join-Path $ResolvedFfmpegDir "ffmpeg.exe"
$SrcFfprobeExe = Join-Path $ResolvedFfmpegDir "ffprobe.exe"
if (-not (Test-Path $SrcFfmpegExe) -or -not (Test-Path $SrcFfprobeExe)) {
    throw "ffmpeg.exe and ffprobe.exe are required in: $ResolvedFfmpegDir"
}

Write-Host "=== 0. Verify Pinned FFmpeg & FFprobe SHA-256 and Build Config ==="
$actualFfmpegSha = (Get-FileHash $SrcFfmpegExe -Algorithm SHA256).Hash.ToLower()
if ($actualFfmpegSha -ne $PinnedFfmpegSha256) {
    throw "ffmpeg.exe SHA-256 mismatch! expected=$PinnedFfmpegSha256 actual=$actualFfmpegSha (file: $SrcFfmpegExe)"
}
$actualFfprobeSha = (Get-FileHash $SrcFfprobeExe -Algorithm SHA256).Hash.ToLower()
if ($actualFfprobeSha -ne $PinnedFfprobeSha256) {
    throw "ffprobe.exe SHA-256 mismatch! expected=$PinnedFfprobeSha256 actual=$actualFfprobeSha (file: $SrcFfprobeExe)"
}
$prevEap = $ErrorActionPreference
$ErrorActionPreference = "Continue"
$ffBuildConf = (& $SrcFfmpegExe -buildconf 2>&1 | Out-String)
$ffBuildConfRc = $LASTEXITCODE
$ErrorActionPreference = $prevEap
if ($ffBuildConfRc -ne 0 -or $ffBuildConf -notmatch '--enable-libx264' -or $ffBuildConf -notmatch '--enable-libmp3lame') {
    throw "ffmpeg.exe buildconf check failed: libx264 and libmp3lame are required for trim fallback."
}
Write-Host ("  Verified ffmpeg.exe  ({0}, SHA-256: {1})" -f $PinnedFfmpegVersionTag, $actualFfmpegSha)
Write-Host ("  Verified ffprobe.exe ({0}, SHA-256: {1})" -f $PinnedFfmpegVersionTag, $actualFfprobeSha)

$RequiredVcDlls = @(
    "vcruntime140.dll",
    "vcruntime140_1.dll",
    "msvcp140.dll",
    "msvcp140_1.dll",
    "msvcp140_2.dll"
)
foreach ($dll in $RequiredVcDlls) {
    if (-not (Test-Path (Join-Path $ResolvedVcCrtDir $dll))) {
        throw "Required VC++ CRT DLL missing: $(Join-Path $ResolvedVcCrtDir $dll)"
    }
}

$LicensesSrc = Join-Path $RepoRoot "licenses"
if (-not (Test-Path $LicensesSrc)) {
    throw "licenses/ directory missing in repository: $LicensesSrc"
}

New-Item -ItemType Directory -Force $ResolvedOutputDir | Out-Null
$ResolvedOutputDir = (Resolve-Path $ResolvedOutputDir).Path
$BuildDir = Join-Path $ResolvedOutputDir "build"

Write-Host "=== 1. Clean Release Build (UML_EMBED_FFMPEG=OFF) ==="
if (Test-Path $BuildDir) {
    Remove-Item -Recurse -Force $BuildDir
}
& cmake -S $RepoRoot -B $BuildDir `
    "-DCMAKE_PREFIX_PATH=$QtPrefix" `
    -DUML_EMBED_FFMPEG=OFF `
    -DBUILD_TESTS=ON `
    -DBUILD_NETWORK_TESTS=OFF
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)" }

& cmake --build $BuildDir --config Release --parallel
if ($LASTEXITCODE -ne 0) { throw "CMake build failed ($LASTEXITCODE)" }

if (-not $SkipTests) {
    Write-Host "=== 2. Run Deterministic CTest Suite (Isolated Temp Profile) ==="
    $testEnvRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("uml_pkg_ctest_" + [Guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Force (Join-Path $testEnvRoot "tools"), (Join-Path $testEnvRoot "roaming"), (Join-Path $testEnvRoot "local") | Out-Null
    $oldCfg = $env:UML_CONFIG_PATH
    $oldTools = $env:UML_TOOLS_DIR
    $oldAppData = $env:APPDATA
    $oldLocalAppData = $env:LOCALAPPDATA
    try {
        $env:UML_CONFIG_PATH = Join-Path $testEnvRoot "uml_config.json"
        $env:UML_TOOLS_DIR = Join-Path $testEnvRoot "tools"
        $env:APPDATA = Join-Path $testEnvRoot "roaming"
        $env:LOCALAPPDATA = Join-Path $testEnvRoot "local"
        & ctest --test-dir $BuildDir -C Release --output-on-failure
        if ($LASTEXITCODE -ne 0) { throw "CTest failed ($LASTEXITCODE)" }
    } finally {
        $env:UML_CONFIG_PATH = $oldCfg
        $env:UML_TOOLS_DIR = $oldTools
        $env:APPDATA = $oldAppData
        $env:LOCALAPPDATA = $oldLocalAppData
        if (Test-Path $testEnvRoot) { Remove-Item -Recurse -Force $testEnvRoot -ErrorAction SilentlyContinue }
    }
}

$BuiltExe = Get-Item (Join-Path $BuildDir "Release\UniversalMediaLoader.exe")
if ($BuiltExe.Length -ge 10MB) {
    throw "Built UniversalMediaLoader.exe is unexpectedly large ($($BuiltExe.Length) B); expected UML_EMBED_FFMPEG=OFF (< 10 MB)."
}
$AppVersion = $BuiltExe.VersionInfo.ProductVersion.Trim()
if (-not $AppVersion) {
    throw "Could not read ProductVersion from $($BuiltExe.FullName)"
}
Write-Host ("Built UniversalMediaLoader.exe v{0} ({1} B / {2:N2} MB)" -f $AppVersion, $BuiltExe.Length, ($BuiltExe.Length / 1MB))

$PackageName = "UniversalMediaLoader-v$AppVersion-win64"
$StageDir = Join-Path $ResolvedOutputDir $PackageName
$ZipPath = Join-Path $ResolvedOutputDir "$PackageName.zip"

if (Test-Path $StageDir) { Remove-Item -Recurse -Force $StageDir }
if (Test-Path $ZipPath) { Remove-Item -Force $ZipPath }
New-Item -ItemType Directory -Force $StageDir | Out-Null
$StageToolsDir = Join-Path $StageDir "tools"
New-Item -ItemType Directory -Force $StageToolsDir | Out-Null

Write-Host "=== 3. Stage Executable + Qt Runtime (windeployqt) ==="
Copy-Item $BuiltExe.FullName (Join-Path $StageDir "UniversalMediaLoader.exe")
& $WindeployQt --release --no-compiler-runtime (Join-Path $StageDir "UniversalMediaLoader.exe")
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed ($LASTEXITCODE)" }

Write-Host "=== 4. Copy Required VC++ CRT DLLs & Stage tools\ffmpeg.exe + tools\ffprobe.exe ==="
foreach ($dll in $RequiredVcDlls) {
    $src = Join-Path $ResolvedVcCrtDir $dll
    $dst = Join-Path $StageDir $dll
    Copy-Item $src $dst
    $ver = (Get-Item $dst).VersionInfo.FileVersion
    Write-Host ("  Copied {0,-20} (v{1})" -f $dll, $ver)
}
Copy-Item $SrcFfmpegExe (Join-Path $StageToolsDir "ffmpeg.exe")
Copy-Item $SrcFfprobeExe (Join-Path $StageToolsDir "ffprobe.exe")
Write-Host "  Staged tools\ffmpeg.exe and tools\ffprobe.exe"

Write-Host "=== 5. Stage & Verify Pinned Official yt-dlp.exe ($YtDlpTag) ==="
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$ghHeaders = @{ "User-Agent" = "UniversalMediaLoader-ReleasePackager" }

$dlTemp = Join-Path ([System.IO.Path]::GetTempPath()) ("uml_pkg_ytdlp_" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $dlTemp | Out-Null
try {
    $ytBinTemp = Join-Path $dlTemp "yt-dlp.exe"
    if ($LocalYtDlpExe) {
        if (-not (Test-Path $LocalYtDlpExe)) {
            throw "Provided -LocalYtDlpExe does not exist: $LocalYtDlpExe"
        }
        Copy-Item $LocalYtDlpExe $ytBinTemp
        $resolvedTag = $YtDlpTag
        $actualSha = (Get-FileHash $ytBinTemp -Algorithm SHA256).Hash.ToLower()
        if ($resolvedTag -ne $PinnedYtDlpTag) {
            throw "Local -LocalYtDlpExe requires pinned tag $PinnedYtDlpTag (got $resolvedTag)"
        }
        if ($actualSha -ne $PinnedYtDlpSha256) {
            throw "yt-dlp.exe SHA-256 mismatch! expected=$PinnedYtDlpSha256 actual=$actualSha"
        }
    } else {
        $relUrl = "https://api.github.com/repos/yt-dlp/yt-dlp/releases/tags/$YtDlpTag"
        $releaseInfo = Invoke-RestMethod -Uri $relUrl -Headers $ghHeaders
        $resolvedTag = $releaseInfo.tag_name
        if (-not $resolvedTag) { throw "Failed to resolve yt-dlp release tag from $relUrl" }

        $sumsTemp = Join-Path $dlTemp "SHA2-256SUMS"
        Invoke-WebRequest -UseBasicParsing -Headers $ghHeaders `
            -Uri "https://github.com/yt-dlp/yt-dlp/releases/download/$resolvedTag/yt-dlp.exe" `
            -OutFile $ytBinTemp
        Invoke-WebRequest -UseBasicParsing -Headers $ghHeaders `
            -Uri "https://github.com/yt-dlp/yt-dlp/releases/download/$resolvedTag/SHA2-256SUMS" `
            -OutFile $sumsTemp

        $sumLine = Get-Content $sumsTemp | Where-Object { $_ -match '\s\*?yt-dlp\.exe\s*$' } | Select-Object -First 1
        if (-not $sumLine) {
            throw "yt-dlp.exe entry not found in SHA2-256SUMS for release $resolvedTag"
        }
        $expectedSha = ($sumLine -split '\s+')[0].ToLower()
        $actualSha = (Get-FileHash $ytBinTemp -Algorithm SHA256).Hash.ToLower()
        if ($actualSha -ne $expectedSha) {
            throw "yt-dlp.exe SHA-256 mismatch against SHA2-256SUMS! expected=$expectedSha actual=$actualSha"
        }
        if ($resolvedTag -eq $PinnedYtDlpTag -and $actualSha -ne $PinnedYtDlpSha256) {
            throw "yt-dlp.exe SHA-256 mismatch against pinned checksum! expected=$PinnedYtDlpSha256 actual=$actualSha"
        }
    }

    $ytVer = (& $ytBinTemp --version).Trim()
    if ($LASTEXITCODE -ne 0 -or $ytVer -ne $resolvedTag) {
        throw "yt-dlp.exe --version mismatch (exit=$LASTEXITCODE, version='$ytVer', tag='$resolvedTag')"
    }
    Copy-Item $ytBinTemp (Join-Path $StageDir "yt-dlp.exe")
    Write-Host ("  Verified yt-dlp.exe {0} (SHA-256: {1})" -f $ytVer, $actualSha)
} finally {
    if (Test-Path $dlTemp) { Remove-Item -Recurse -Force $dlTemp }
}

Write-Host "=== 6. Stage & Verify Pinned Official QuickJS-NG Runtime (tools\qjs.exe, $QuickJsNgTag) ==="
$qjsDlTemp = Join-Path ([System.IO.Path]::GetTempPath()) ("uml_pkg_qjs_" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $qjsDlTemp | Out-Null
try {
    $qjsBinTemp = Join-Path $qjsDlTemp "qjs.exe"
    if ($LocalQjsExe) {
        if (-not (Test-Path $LocalQjsExe)) {
            throw "Provided -LocalQjsExe does not exist: $LocalQjsExe"
        }
        Copy-Item $LocalQjsExe $qjsBinTemp
        $resolvedQjsTag = $QuickJsNgTag
        if ($resolvedQjsTag -ne $PinnedQuickJsTag) {
            throw "Local -LocalQjsExe requires pinned tag $PinnedQuickJsTag (got $resolvedQjsTag)"
        }
        $actualQjsSha = (Get-FileHash $qjsBinTemp -Algorithm SHA256).Hash.ToLower()
        if ($actualQjsSha -ne $PinnedQuickJsSha256) {
            throw "QuickJS-NG qjs.exe SHA-256 mismatch! expected=$PinnedQuickJsSha256 actual=$actualQjsSha"
        }
    } else {
        $qjsRelUrl = "https://api.github.com/repos/quickjs-ng/quickjs/releases/tags/$QuickJsNgTag"
        $qjsReleaseInfo = Invoke-RestMethod -Uri $qjsRelUrl -Headers $ghHeaders
        $resolvedQjsTag = $qjsReleaseInfo.tag_name
        if (-not $resolvedQjsTag) { throw "Failed to resolve QuickJS-NG release tag from $qjsRelUrl" }

        $qjsAsset = $qjsReleaseInfo.assets | Where-Object { $_.name -eq "qjs-windows-x86_64.exe" } | Select-Object -First 1
        if (-not $qjsAsset) {
            throw "qjs-windows-x86_64.exe asset not found in QuickJS-NG release $resolvedQjsTag"
        }
        if (-not $qjsAsset.digest -or $qjsAsset.digest -notmatch '^sha256:([0-9a-fA-F]{64})$') {
            throw "Published SHA-256 digest missing or invalid for qjs-windows-x86_64.exe in release $resolvedQjsTag"
        }
        $expectedQjsSha = $Matches[1].ToLower()
        if ($resolvedQjsTag -eq $PinnedQuickJsTag -and $expectedQjsSha -ne $PinnedQuickJsSha256) {
            throw "QuickJS-NG $PinnedQuickJsTag published digest mismatch against pinned checksum! api=$expectedQjsSha pinned=$PinnedQuickJsSha256"
        }

        Invoke-WebRequest -UseBasicParsing -Headers $ghHeaders `
            -Uri $qjsAsset.browser_download_url `
            -OutFile $qjsBinTemp

        $actualQjsSha = (Get-FileHash $qjsBinTemp -Algorithm SHA256).Hash.ToLower()
        if ($actualQjsSha -ne $expectedQjsSha) {
            throw "QuickJS-NG qjs.exe SHA-256 mismatch! expected=$expectedQjsSha actual=$actualQjsSha"
        }
    }

    $qjsVer = (& $qjsBinTemp --version).Trim()
    $expectedQjsVer = $resolvedQjsTag.TrimStart('v')
    if ($LASTEXITCODE -ne 0 -or $qjsVer -ne $expectedQjsVer) {
        throw "QuickJS-NG qjs.exe --version mismatch (exit=$LASTEXITCODE, version='$qjsVer', expected='$expectedQjsVer')"
    }
    Copy-Item $qjsBinTemp (Join-Path $StageToolsDir "qjs.exe")
    $qjsSize = (Get-Item (Join-Path $StageToolsDir "qjs.exe")).Length
    Write-Host ("  Verified tools\qjs.exe (QuickJS-NG {0}, {1} B, SHA-256: {2})" -f $qjsVer, $qjsSize, $actualQjsSha)
} finally {
    if (Test-Path $qjsDlTemp) { Remove-Item -Recurse -Force $qjsDlTemp }
}

Write-Host "=== 7. Copy Third-Party Licenses & Extract Verbatim yt-dlp Third-Party Licenses ==="
$StageLicensesDir = Join-Path $StageDir "licenses"
Copy-Item $LicensesSrc $StageLicensesDir -Recurse -Force
$tpExtractedLen = Extract-YtDlpThirdPartyLicenses (Join-Path $StageDir "yt-dlp.exe") (Join-Path $StageLicensesDir "LICENSE-yt-dlp-third-party.txt")
Write-Host ("  Extracted verbatim LICENSE-yt-dlp-third-party.txt ({0} chars)" -f $tpExtractedLen)

$RequiredLicenseFiles = @(
    "LICENSE-UniversalMediaLoader.txt",
    "LICENSE-FFmpeg-GPLv3.txt",
    "NOTICE-FFmpeg.txt",
    "LICENSE-Qt-LGPLv3.txt",
    "NOTICE-Qt.txt",
    "LICENSE-yt-dlp.txt",
    "LICENSE-yt-dlp-third-party.txt",
    "LICENSE-QuickJS-NG.txt",
    "THIRD-PARTY-NOTICES.txt"
)
foreach ($lf in $RequiredLicenseFiles) {
    $p = Join-Path $StageLicensesDir $lf
    if (-not (Test-Path $p) -or (Get-Item $p).Length -le 0) {
        throw "Required license/notice file missing or empty in staging folder: $p"
    }
}

Write-Host "=== 7b. Verify Released Layout Under Clean PATH + Poisoned Override Guard (F-11) ==="
foreach ($reqPlugin in @("imageformats\qjpeg.dll", "imageformats\qwebp.dll")) {
    $pluginPath = Join-Path $StageDir $reqPlugin
    if (-not (Test-Path $pluginPath)) {
        throw "Required Qt imageformat plugin missing from release folder: $pluginPath (ensure Qt module 'qtimageformats' is installed in $QtPrefix)"
    }
}
$pluginVerifyDir = Join-Path ([System.IO.Path]::GetTempPath()) ("uml_pkg_layout_verify_" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $pluginVerifyDir | Out-Null
try {
    $poisonDir = Join-Path $pluginVerifyDir "poison_override"
    New-Item -ItemType Directory -Force (Join-Path $poisonDir "tools") | Out-Null
    foreach ($stub in @("yt-dlp.exe", "ffmpeg.exe", "ffprobe.exe", "tools\qjs.exe")) {
        [System.IO.File]::WriteAllText((Join-Path $poisonDir $stub), "POISON")
    }

    $pluginReportJson = Join-Path $pluginVerifyDir "layout_report.json"
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = (Join-Path $StageDir "UniversalMediaLoader.exe")
    $psi.Arguments = "--verify-image-plugins `"$pluginReportJson`""
    $psi.WorkingDirectory = $StageDir
    $psi.UseShellExecute = $false
    $psi.EnvironmentVariables.Clear()
    $psi.EnvironmentVariables["SystemRoot"] = $env:SystemRoot
    $psi.EnvironmentVariables["WINDIR"] = $env:WINDIR
    $psi.EnvironmentVariables["TEMP"] = $pluginVerifyDir
    $psi.EnvironmentVariables["TMP"] = $pluginVerifyDir
    $psi.EnvironmentVariables["APPDATA"] = (Join-Path $pluginVerifyDir "AppData\Roaming")
    $psi.EnvironmentVariables["LOCALAPPDATA"] = (Join-Path $pluginVerifyDir "AppData\Local")
    $psi.EnvironmentVariables["UML_CONFIG_PATH"] = (Join-Path $pluginVerifyDir ".uml_config.json")
    # Poison UML_APP_DIR / UML_TOOLS_DIR to prove release binary ignores test overrides (F-11)
    $psi.EnvironmentVariables["UML_APP_DIR"] = $poisonDir
    $psi.EnvironmentVariables["UML_TOOLS_DIR"] = $poisonDir
    $psi.EnvironmentVariables["PATH"] = "$env:SystemRoot\System32;$env:SystemRoot"
    New-Item -ItemType Directory -Force $psi.EnvironmentVariables["APPDATA"], $psi.EnvironmentVariables["LOCALAPPDATA"] | Out-Null

    $verifyProc = [System.Diagnostics.Process]::Start($psi)
    if (-not $verifyProc.WaitForExit(15000)) {
        $verifyProc.Kill()
        throw "Timed out verifying released layout under clean PATH"
    }
    if ($verifyProc.ExitCode -ne 0 -or -not (Test-Path $pluginReportJson)) {
        $repText = if (Test-Path $pluginReportJson) { Get-Content $pluginReportJson -Raw } else { "<no report>" }
        throw "Clean-PATH layout verification failed (exit=$($verifyProc.ExitCode)):`n$repText"
    }
    $repObj = Get-Content $pluginReportJson -Raw | ConvertFrom-Json
    if ($repObj.appVersion -ne $AppVersion) {
        throw "appVersion mismatch: expected=$AppVersion got=$($repObj.appVersion)"
    }
    if ($repObj.hasEmbeddedResources -ne $false) {
        throw "Release UniversalMediaLoader.exe unexpectedly reported hasEmbeddedResources=true"
    }
    if ($repObj.toolsAvailable -ne $true) {
        throw "Release UniversalMediaLoader.exe failed to find tools\ffmpeg.exe and tools\ffprobe.exe"
    }
    $normStageTools = [System.IO.Path]::GetFullPath($StageToolsDir).TrimEnd('\')
    $normGotFfDir   = [System.IO.Path]::GetFullPath($repObj.resolvedFfmpegDir).TrimEnd('\')
    $normStageYt    = [System.IO.Path]::GetFullPath((Join-Path $StageDir "yt-dlp.exe"))
    $normGotYt      = [System.IO.Path]::GetFullPath($repObj.resolvedYtDlpCmd)
    $normStageQjs   = [System.IO.Path]::GetFullPath((Join-Path $StageToolsDir "qjs.exe"))
    $normGotQjs     = [System.IO.Path]::GetFullPath($repObj.resolvedJsRuntime)
    if ($normGotFfDir -ine $normStageTools) { throw "F-11 / tools lookup mismatch: resolvedFfmpegDir=$normGotFfDir expected=$normStageTools" }
    if ($normGotYt -ine $normStageYt)       { throw "F-11 / yt-dlp lookup mismatch: resolvedYtDlpCmd=$normGotYt expected=$normStageYt" }
    if ($normGotQjs -ine $normStageQjs)     { throw "F-11 / qjs lookup mismatch: resolvedJsRuntime=$normGotQjs expected=$normStageQjs" }
    Write-Host ("  Verified clean-PATH v{0}: qjpeg, qwebp, tools\ffmpeg+ffprobe+qjs, yt-dlp, F-11 guard OK" -f $repObj.appVersion)
} finally {
    if (Test-Path $pluginVerifyDir) { Remove-Item -Recurse -Force $pluginVerifyDir -ErrorAction SilentlyContinue }
}

Write-Host "=== 8. Audit Staging Folder & PE Import Closure ==="
$forbiddenPatterns = @("*.pdb", "*.lib", "*.exp", "*.ilk", "*.obj", "Test*.exe", "Fake*.exe", "*.tmp", "*.download", "*.bak*", "*.invalid*")
$forbidden = @(Get-ChildItem $StageDir -Recurse -File -Include $forbiddenPatterns)
if ($forbidden.Count -gt 0) {
    throw "Forbidden artifacts found in staging folder: $($forbidden.FullName -join ', ')"
}

$dumpbin = Find-DumpbinExe
if ($dumpbin) {
    $stageDllNames = @{}
    Get-ChildItem $StageDir -Recurse -File -Include "*.dll" | ForEach-Object {
        $stageDllNames[$_.Name.ToLower()] = $true
    }
    $sys32 = Join-Path $env:SystemRoot "System32"
    $missingDeps = New-Object System.Collections.Generic.List[string]
    $bins = Get-ChildItem $StageDir -Recurse -File -Include "*.exe","*.dll" | Where-Object { $_.Name -ne "yt-dlp.exe" }
    foreach ($b in $bins) {
        $depLines = & $dumpbin /dependents $b.FullName
        foreach ($dl in $depLines) {
            if ($dl -match '^\s+([A-Za-z0-9_.-]+\.dll)\s*$') {
                $dep = $Matches[1]
                $depLower = $dep.ToLower()
                $inStage = $stageDllNames.ContainsKey($depLower)
                $inSys32 = Test-Path (Join-Path $sys32 $dep)
                $isApiSet = $depLower -like "api-ms-win-*" -or $depLower -like "ext-ms-win-*"
                if (-not ($inStage -or $inSys32 -or $isApiSet)) {
                    $missingDeps.Add("$($b.Name) -> $dep")
                }
            }
        }
    }
    if ($missingDeps.Count -gt 0) {
        throw "Unresolved PE imports: $($missingDeps -join '; ')"
    }
    Write-Host "  PE import closure verified: all imports resolve to staging folder or Windows System32/ApiSet."
} else {
    Write-Warning "dumpbin.exe not found; skipped PE import closure check."
}

Write-Host "=== 9. Create Release Archive ==="
Compress-Archive -Path $StageDir -DestinationPath $ZipPath -CompressionLevel Optimal -Force
$zipItem = Get-Item $ZipPath
$zipHash = (Get-FileHash $ZipPath -Algorithm SHA256).Hash
Write-Host ("ARCHIVE: {0}" -f $zipItem.FullName)
Write-Host ("SIZE:    {0} bytes ({1:N2} MB)" -f $zipItem.Length, ($zipItem.Length / 1MB))
Write-Host ("SHA-256: {0}" -f $zipHash)

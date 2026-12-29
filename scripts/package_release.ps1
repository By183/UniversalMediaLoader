<#
.SYNOPSIS
    Reproducible Windows Release packager for Universal Media Loader.

.DESCRIPTION
    Performs a clean Release CMake build with embedded ffmpeg/ffprobe, runs deterministic CTest
    suites, stages UniversalMediaLoader.exe with windeployqt, copies the exact required VC++ CRT
    DLLs, downloads and SHA-256-verifies official yt-dlp.exe against SHA2-256SUMS and QuickJS-NG
    (tools\qjs.exe) against the official GitHub release SHA-256 digest, includes the licenses/
    directory, verifies PE import closure (if dumpbin.exe is available), and packs the final
    UniversalMediaLoader-v<version>-win64.zip archive.

.PARAMETER QtDir
    Path to the Qt 6 MSVC prefix (e.g. C:\Qt\6.8.3\msvc2022_64). Falls back to CMAKE_PREFIX_PATH
    or Qt6_DIR environment variables if omitted.

.PARAMETER FfmpegDir
    Directory containing ffmpeg.exe and ffprobe.exe to embed (default: <repo>\ffmpeg).

.PARAMETER OutputDir
    Output directory for the clean build tree, staging folder, and final zip archive
    (default: <repo>\out\release).

.PARAMETER VcRedistDir
    Optional path to Microsoft.VC*.CRT x64 redistributable folder. Auto-discovered via vswhere
    if omitted.

.PARAMETER YtDlpTag
    yt-dlp GitHub release tag to bundle (default: "latest").

.PARAMETER QuickJsNgTag
    QuickJS-NG GitHub release tag to bundle as tools\qjs.exe (default: "v0.18.0").

.PARAMETER SkipTests
    Skip running ctest after building (default: false; tests run by default).
#>
[CmdletBinding()]
param(
    [string]$QtDir = "",
    [string]$FfmpegDir = "",
    [string]$OutputDir = "",
    [string]$VcRedistDir = "",
    [string]$YtDlpTag = "latest",
    [string]$QuickJsNgTag = "v0.18.0",
    [switch]$SkipTests
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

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

$RepoRoot = Resolve-RepoRoot
$QtPrefix = Resolve-QtPrefix $QtDir
$WindeployQt = Join-Path $QtPrefix "bin\windeployqt.exe"
$ResolvedFfmpegDir = if ($FfmpegDir) { (Resolve-Path $FfmpegDir).Path } else { Join-Path $RepoRoot "ffmpeg" }
$ResolvedOutputDir = if ($OutputDir) { $OutputDir } else { Join-Path $RepoRoot "out\release" }
$ResolvedVcCrtDir = Resolve-VcRedistCrtDir $VcRedistDir

if (-not (Test-Path (Join-Path $ResolvedFfmpegDir "ffmpeg.exe")) -or
    -not (Test-Path (Join-Path $ResolvedFfmpegDir "ffprobe.exe"))) {
    throw "ffmpeg.exe and ffprobe.exe are required in: $ResolvedFfmpegDir"
}

$repoFfmpegDir = Join-Path $RepoRoot "ffmpeg"
if ($ResolvedFfmpegDir.TrimEnd('\') -ne $repoFfmpegDir.TrimEnd('\')) {
    throw "CMake app.rc embeds <repo>\ffmpeg\ffmpeg.exe and ffprobe.exe; place matching binaries in $repoFfmpegDir or omit -FfmpegDir."
}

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

Write-Host "=== 1. Clean Release Build (UML_EMBED_FFMPEG=ON) ==="
if (Test-Path $BuildDir) {
    Remove-Item -Recurse -Force $BuildDir
}
& cmake -S $RepoRoot -B $BuildDir `
    "-DCMAKE_PREFIX_PATH=$QtPrefix" `
    -DUML_EMBED_FFMPEG=ON `
    -DBUILD_TESTS=ON `
    -DBUILD_NETWORK_TESTS=OFF
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)" }

& cmake --build $BuildDir --config Release --parallel
if ($LASTEXITCODE -ne 0) { throw "CMake build failed ($LASTEXITCODE)" }

if (-not $SkipTests) {
    Write-Host "=== 2. Run Deterministic CTest Suite ==="
    & ctest --test-dir $BuildDir -C Release --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "CTest failed ($LASTEXITCODE)" }
}

$BuiltExe = Get-Item (Join-Path $BuildDir "Release\UniversalMediaLoader.exe")
if ($BuiltExe.Length -lt 100MB) {
    throw "Built UniversalMediaLoader.exe is unexpectedly small ($($BuiltExe.Length) B); expected embedded ffmpeg/ffprobe."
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

Write-Host "=== 3. Stage Executable + Qt Runtime (windeployqt) ==="
Copy-Item $BuiltExe.FullName (Join-Path $StageDir "UniversalMediaLoader.exe")
& $WindeployQt --release --no-compiler-runtime (Join-Path $StageDir "UniversalMediaLoader.exe")
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed ($LASTEXITCODE)" }

Write-Host "=== 4. Copy Required VC++ CRT DLLs ==="
foreach ($dll in $RequiredVcDlls) {
    $src = Join-Path $ResolvedVcCrtDir $dll
    $dst = Join-Path $StageDir $dll
    Copy-Item $src $dst
    $ver = (Get-Item $dst).VersionInfo.FileVersion
    Write-Host ("  Copied {0,-20} (v{1})" -f $dll, $ver)
}

Write-Host "=== 4b. Verify Image Plugins (qjpeg + qwebp) Under Clean PATH ==="
foreach ($reqPlugin in @("imageformats\qjpeg.dll", "imageformats\qwebp.dll")) {
    $pluginPath = Join-Path $StageDir $reqPlugin
    if (-not (Test-Path $pluginPath)) {
        throw "Required Qt imageformat plugin missing from release folder: $pluginPath (ensure Qt module 'qtimageformats' is installed in $QtPrefix)"
    }
}
$pluginVerifyDir = Join-Path ([System.IO.Path]::GetTempPath()) ("stagec_pkg_imgverify_" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $pluginVerifyDir | Out-Null
try {
    $pluginReportJson = Join-Path $pluginVerifyDir "image_plugins_report.json"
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
    $psi.EnvironmentVariables["UML_TOOLS_DIR"] = (Join-Path $pluginVerifyDir "tools")
    $psi.EnvironmentVariables["PATH"] = "$env:SystemRoot\System32;$env:SystemRoot"
    New-Item -ItemType Directory -Force $psi.EnvironmentVariables["APPDATA"], $psi.EnvironmentVariables["LOCALAPPDATA"], $psi.EnvironmentVariables["UML_TOOLS_DIR"] | Out-Null

    $verifyProc = [System.Diagnostics.Process]::Start($psi)
    if (-not $verifyProc.WaitForExit(15000)) {
        $verifyProc.Kill()
        throw "Timed out verifying imageformat plugins under clean PATH"
    }
    if ($verifyProc.ExitCode -ne 0 -or -not (Test-Path $pluginReportJson)) {
        $repText = if (Test-Path $pluginReportJson) { Get-Content $pluginReportJson -Raw } else { "<no report>" }
        throw "Clean-PATH qjpeg/qwebp verification failed (exit=$($verifyProc.ExitCode)):`n$repText"
    }
    $repObj = Get-Content $pluginReportJson -Raw | ConvertFrom-Json
    Write-Host ("  Verified clean-PATH qjpeg ({0}) & qwebp ({1})" -f $repObj.qjpegModulePath, $repObj.qwebpModulePath)
} finally {
    if (Test-Path $pluginVerifyDir) { Remove-Item -Recurse -Force $pluginVerifyDir -ErrorAction SilentlyContinue }
}

Write-Host "=== 5. Download & Verify Official yt-dlp.exe ==="
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$ghHeaders = @{ "User-Agent" = "UniversalMediaLoader-ReleasePackager" }
$relUrl = if ($YtDlpTag -eq "latest") {
    "https://api.github.com/repos/yt-dlp/yt-dlp/releases/latest"
} else {
    "https://api.github.com/repos/yt-dlp/yt-dlp/releases/tags/$YtDlpTag"
}
$releaseInfo = Invoke-RestMethod -Uri $relUrl -Headers $ghHeaders
$resolvedTag = $releaseInfo.tag_name
if (-not $resolvedTag) { throw "Failed to resolve yt-dlp release tag from $relUrl" }

$dlTemp = Join-Path ([System.IO.Path]::GetTempPath()) ("stagec_pkg_ytdlp_" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $dlTemp | Out-Null
try {
    $ytBinTemp = Join-Path $dlTemp "yt-dlp.exe"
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
        throw "yt-dlp.exe SHA-256 mismatch! expected=$expectedSha actual=$actualSha"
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

Write-Host "=== 6. Download & Verify Official QuickJS-NG Runtime (tools\qjs.exe) ==="
$qjsRelUrl = if ($QuickJsNgTag -eq "latest") {
    "https://api.github.com/repos/quickjs-ng/quickjs/releases/latest"
} else {
    "https://api.github.com/repos/quickjs-ng/quickjs/releases/tags/$QuickJsNgTag"
}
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
if ($resolvedQjsTag -eq "v0.18.0") {
    $pinnedQjsSha = "ff03398d74ea6e6bd3a8e58058f7003225abcac229d7d57775b7aaae812a49c7"
    if ($expectedQjsSha -ne $pinnedQjsSha) {
        throw "QuickJS-NG v0.18.0 published digest mismatch against pinned checksum! api=$expectedQjsSha pinned=$pinnedQjsSha"
    }
}

$qjsDlTemp = Join-Path ([System.IO.Path]::GetTempPath()) ("stagec_pkg_qjs_" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $qjsDlTemp | Out-Null
try {
    $qjsBinTemp = Join-Path $qjsDlTemp "qjs.exe"
    Invoke-WebRequest -UseBasicParsing -Headers $ghHeaders `
        -Uri $qjsAsset.browser_download_url `
        -OutFile $qjsBinTemp

    $actualQjsSha = (Get-FileHash $qjsBinTemp -Algorithm SHA256).Hash.ToLower()
    if ($actualQjsSha -ne $expectedQjsSha) {
        throw "QuickJS-NG qjs.exe SHA-256 mismatch! expected=$expectedQjsSha actual=$actualQjsSha"
    }
    $qjsVer = (& $qjsBinTemp --version).Trim()
    $expectedQjsVer = $resolvedQjsTag.TrimStart('v')
    if ($LASTEXITCODE -ne 0 -or $qjsVer -ne $expectedQjsVer) {
        throw "QuickJS-NG qjs.exe --version mismatch (exit=$LASTEXITCODE, version='$qjsVer', expected='$expectedQjsVer')"
    }
    $StageToolsDir = Join-Path $StageDir "tools"
    New-Item -ItemType Directory -Force $StageToolsDir | Out-Null
    Copy-Item $qjsBinTemp (Join-Path $StageToolsDir "qjs.exe")
    $qjsSize = (Get-Item (Join-Path $StageToolsDir "qjs.exe")).Length
    Write-Host ("  Verified tools\qjs.exe (QuickJS-NG {0}, {1} B, SHA-256: {2})" -f $qjsVer, $qjsSize, $actualQjsSha)
} finally {
    if (Test-Path $qjsDlTemp) { Remove-Item -Recurse -Force $qjsDlTemp }
}

Write-Host "=== 7. Copy Third-Party Licenses ==="
Copy-Item $LicensesSrc (Join-Path $StageDir "licenses") -Recurse -Force

Write-Host "=== 8. Audit Staging Folder & PE Import Closure ==="
$forbiddenPatterns = @("*.pdb", "*.lib", "*.exp", "*.ilk", "*.obj", "Test*.exe", "Fake*.exe", "*.tmp", "*.download", "*.bak*")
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

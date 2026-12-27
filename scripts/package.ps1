#Requires -Version 7.0
<#
.SYNOPSIS
    打包 MentorRecorder / Package MentorRecorder.

.DESCRIPTION
    生成自带运行时的 Windows 发布目录、zip 和 Inno Setup 安装器：
      1. 先核对 CHANGELOG 与版本号，再运行 scripts/verify.ps1；正式构建在独立目录
         build-distribution\ 中进行（MR_BUILD_DIR 可另指，但不得是开发用的 build\）
      2. dotnet publish Collector（self-contained, win-x64）
      3. 复制 Desktop 可执行文件并用 windeployqt 收集 Qt 运行时
      4. 补齐 MinGW 运行时、许可证、README、docs 与校验和
      5. 断言输出中不含 Npcap、deucalion 注入载荷、合成协议档案、数据库、日志，
         也不含 FFmpeg（在线语音只播 WAV，只随包 Windows 多媒体后端）
      6. 生成独立的离线 OCR 组件包与校验文件，安装器和便携 ZIP 不含 OCR 运行时
      7. -Verify：把两个 ZIP 解到不同的临时目录，分别验证 OCR 实际识别以及
         Collector --version / --capture-doctor --json、Desktop --screenshot 与
         Desktop --speech-selftest，以此证明运行时依赖完整

    产物：artifacts/<name>/、便携 ZIP、OCR 组件 ZIP、对应 SHA256，可用时另出 Inno Setup 安装器。
    退出码：0 表示打包完成；非 0 表示某一步骤或断言失败。

.EXAMPLE
    pwsh -File scripts/package.ps1
    pwsh -File scripts/package.ps1 -Force -Verify
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release',

    [string]$OutputDir = 'artifacts',

    # Original policy-aware attachment of the last published stable tag, including late security corrections.
    [string]$PreviousUpdateMetadata,

    [switch]$SkipVerify,

    # Replace only this script's exact, versioned staging directory and archive.
    [switch]$Force,

    # Unzip the artifact into a temporary directory and run both executables from it.
    [switch]$Verify,

    # Skip the Inno Setup installer even when ISCC.exe is available.
    [switch]$NoInstaller,

    # Package a version without a prerelease label although -SkipVerify is given or HEAD is not
    # its "chore(release): X.Y.Z" release commit (Get-UnsuffixedVersionRefusal). For deliberate exceptions only.
    [switch]$AllowUnsuffixedVersion,

    # Package a version whose tag v<Version> already exists and points at another commit
    # (Get-ReusedVersionRefusal), that scripts/released-versions.txt or the clone's own record of
    # public releases (Read-LocalReleasedVersionLedger) records for another commit or
    # for an unreproducible tree (Get-LedgerReuseRefusal), while the working ledger has lost a
    # committed line (Get-LedgerRemovalRefusal), or whose tag or ledger cannot be read. A number
    # published publicly must not be reissued with different content;
    # for a deliberate exception only.
    [switch]$AllowReusedVersion
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot 'package-runtime.ps1')
. (Join-Path $PSScriptRoot 'package-version.ps1')
. (Join-Path $PSScriptRoot 'ocr-runtime.ps1')
. (Join-Path $PSScriptRoot 'qtgraphs-runtime.ps1')
. (Join-Path $PSScriptRoot 'qt-private-runtime.ps1')

try { [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false } catch { }

$RepoRoot = Split-Path -Parent $PSScriptRoot
$VerifyScript = Join-Path $PSScriptRoot 'verify.ps1'
$BuildScript = Join-Path $PSScriptRoot 'build.ps1'
$CollectorProject = Join-Path $RepoRoot 'src\Collector\MentorRecorder.Collector.csproj'
# The distribution flavour is built in a directory of its own, build-distribution\ unless the
# caller sets MR_BUILD_DIR for this packaging run, and verify.ps1 and build.ps1 are pointed at it
# below. MR_DEV_BUILD is a cached CMake option: configured OFF in the developers' build\, it would
# stay OFF for every later plain configure and build there, and that exe opens the installed
# copy's data directory and migrates its database (audit 2026-11-03, J-3 = M-2).
$configuredBuildDir = [Environment]::GetEnvironmentVariable('MR_BUILD_DIR')
$BuildDir = if ([string]::IsNullOrWhiteSpace($configuredBuildDir)) {
    Join-Path $RepoRoot 'build-distribution'
} elseif ([System.IO.Path]::IsPathRooted($configuredBuildDir)) {
    [System.IO.Path]::GetFullPath($configuredBuildDir)
} else {
    [System.IO.Path]::GetFullPath((Join-Path $RepoRoot $configuredBuildDir))
}
if ([string]::Equals(
        [IO.Path]::GetFullPath($BuildDir).TrimEnd('\', '/'),
        [IO.Path]::GetFullPath((Join-Path $RepoRoot 'build')).TrimEnd('\', '/'),
        [StringComparison]::OrdinalIgnoreCase)) {
    throw ("MR_BUILD_DIR 指向开发构建目录 {0}；打包会把它配置成正式构建并留在那里。请取消 MR_BUILD_DIR（默认使用 build-distribution）或改用其他目录。" -f $BuildDir)
}
$DesktopExe = Join-Path $BuildDir 'src\Desktop\MentorRecorder.Desktop.exe'
$DesktopManifest = Join-Path $BuildDir 'src\Desktop\MentorRecorder.Desktop.exe.manifest'
# Example defaults for the documented machine; MR_QT_PREFIX / MR_MINGW_BIN override them
# (same variables as scripts/build.ps1).
$QtPrefixConfigured = [Environment]::GetEnvironmentVariable('MR_QT_PREFIX')
$QtBin = if ([string]::IsNullOrWhiteSpace($QtPrefixConfigured)) { 'D:\APPS\Qt\6.12.1\mingw_64\bin' } else { Join-Path $QtPrefixConfigured 'bin' }
$Windeployqt = Join-Path $QtBin 'windeployqt.exe'
$QmlSourceDir = Join-Path $RepoRoot 'src\Desktop\qml'
$MinGwBinConfigured = [Environment]::GetEnvironmentVariable('MR_MINGW_BIN')
$MinGwBin = if ([string]::IsNullOrWhiteSpace($MinGwBinConfigured)) { 'D:\APPS\Qt\Tools\mingw1510_64\bin' } else { $MinGwBinConfigured }
$OutputRoot = if ([System.IO.Path]::IsPathRooted($OutputDir)) {
    [System.IO.Path]::GetFullPath($OutputDir)
} else {
    [System.IO.Path]::GetFullPath((Join-Path $RepoRoot $OutputDir))
}

# Directory.Build.props is the single source of truth for the version: MSBuild stamps the
# Collector assembly from it, the root CMakeLists.txt reads it for the Desktop VERSIONINFO
# resource and the --version compile definition, and the staging directory, the zip,
# BUILD-METADATA.json and ISCC's /DAppVersion are all derived from it.
#
# Two shapes come out of it and both are used below. $Version is the full string a person
# reads and may carry a prerelease suffix (1.4.0-beta.1); $VersionNumeric is the three
# numbers alone, which is all a Windows version resource can hold. Read-ProductVersion and
# the comparison helpers live in package-version.ps1 so they can be self-tested
# (tools/package-verification/test_package_version.py).
$PropsPath = Join-Path $RepoRoot 'Directory.Build.props'
$ProductVersion = Read-ProductVersion -PropsPath $PropsPath
$Version = $ProductVersion.Full
$VersionNumeric = $ProductVersion.Prefix
$IsPrerelease = $ProductVersion.Prerelease

# The artifact name carries the version so that a stale tree from an older version cannot
# survive a repackage run without -Force and be shipped as the new release.
$ArtifactName = if ($Configuration -eq 'Release') {
    "MentorRecorder-{0}-win-x64" -f $Version
} else {
    "MentorRecorder-{0}-{1}-win-x64" -f $Version, $Configuration.ToLowerInvariant()
}
$StageDir = Join-Path $OutputRoot $ArtifactName
$CollectorStage = Join-Path $OutputRoot '_collector_publish'
$ZipPath = Join-Path $OutputRoot ($ArtifactName + '.zip')
$ZipHashPath = $ZipPath + '.sha256'
$OcrZipPath = Join-Path $OutputRoot ("MentorRecorder-{0}-ocr-win-x64.zip" -f $Version)
$OcrZipHashPath = $OcrZipPath + '.sha256'
$SourceNotePath = Join-Path $StageDir 'SOURCE_CODE.md'
$BuildMetadataPath = Join-Path $StageDir 'BUILD-METADATA.json'
$HashPath = Join-Path $StageDir 'SHA256SUMS.txt'
$ChangelogPath = Join-Path $RepoRoot 'CHANGELOG.md'
# Each installed README links to the other languages and to the release notes beside it.
$PackagedRootDocs = @('README.md', 'README.zh-TW.md', 'README.en.md', 'README.ja.md', 'CHANGELOG.md')
$InstallerScript = Join-Path $RepoRoot 'installer\MentorRecorder.iss'
$InstallerPath = Join-Path $OutputRoot ("MentorRecorder-{0}-setup.exe" -f $Version)
$InstallerHashPath = $InstallerPath + '.sha256'
$IsccCandidates = @(
    (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe'),
    (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe'),
    (Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe')
)
$Iscc = $IsccCandidates | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1

function Write-Head([string]$Text) {
    Write-Host ''
    Write-Host "== $Text" -ForegroundColor Cyan
}

function Assert-File([string]$Path, [string]$Label) {
    if (-not (Test-Path -LiteralPath $Path)) {
        throw ("{0}: {1}" -f $Label, $Path)
    }
}

function Remove-IfExists([string]$Path) {
    if (Test-Path -LiteralPath $Path) {
        $fullOutput = [System.IO.Path]::GetFullPath($OutputRoot).TrimEnd('\') + '\'
        $fullTarget = [System.IO.Path]::GetFullPath($Path)
        if (-not $fullTarget.StartsWith($fullOutput, [StringComparison]::OrdinalIgnoreCase)) {
            throw ("拒绝删除输出目录之外的路径: {0}" -f $fullTarget)
        }

        $item = Get-Item -LiteralPath $fullTarget -Force
        if (($item.Attributes -band [System.IO.FileAttributes]::ReparsePoint) -ne 0) {
            throw ("拒绝递归删除重解析点: {0}" -f $fullTarget)
        }

        Remove-Item -LiteralPath $fullTarget -Recurse -Force
    }
}

function Invoke-WithPackageOutputLock([string]$Directory, [scriptblock]$Build) {
    # All versions share _collector_publish. A create-new file in the actual output directory
    # also excludes runs using different spellings or a junction to the same directory.
    [IO.Directory]::CreateDirectory($Directory) | Out-Null
    $lockPath = Join-Path $Directory '.mentorrecorder-package.lock'
    try {
        $handle = [IO.FileStream]::new($lockPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write,
            [IO.FileShare]::None, 1, [IO.FileOptions]::DeleteOnClose)
    }
    catch [IO.IOException] {
        $code = $_.Exception.GetBaseException().HResult -band 0xffff
        if ($code -in 32, 80, 183) {
            throw ("打包输出目录已被占用：{0}。请等待当前打包完成，或指定其他 -OutputDir。" -f $Directory)
        }
        throw
    }
    try {
        & $Build
    }
    finally {
        $handle.Dispose()
    }
}

function Assert-ReplaceAllowed([string[]]$Paths) {
    $existing = @($Paths | Where-Object { Test-Path -LiteralPath $_ })
    if ($existing.Count -gt 0 -and -not $Force) {
        throw ("输出已存在；请换一个 -OutputDir，或显式使用 -Force 只替换以下目标:`n{0}" -f
            ($existing -join [Environment]::NewLine))
    }
}

function Copy-TrackedDocumentation([string]$Repository, [string]$Destination, [switch]$AllowManifestFallback) {
    # Use the index for membership and the working tree for each file's contents.
    # The three developer-only directories stay excluded even if a file is force-added. So do the
    # licence texts directly in docs/licenses/ocr/: they belong to the Tesseract-era OCR no build ships
    # since 1.7.0-beta.3 and stay in the repository only (the manifest and local-ai/ still ship).
    $paths = $null
    if (Get-Command git -CommandType Application -ErrorAction SilentlyContinue) {
        $index = & git -C $Repository ls-files -z --error-unmatch -- docs/ ':(exclude,icase)docs/diagrams/**' `
            ':(exclude,icase)docs/plans/**' ':(exclude,icase)docs/reviews/**' `
            ':(exclude,glob)docs/licenses/ocr/*.txt' ':(exclude,glob)docs/licenses/ocr/*.md' `
            ':(exclude,glob)docs/licenses/ocr/*.rst' 2>$null
        if ($LASTEXITCODE -eq 0) { $paths = $index -split "`0" }
    }
    if ($null -eq $paths) {
        if (-not $AllowManifestFallback) {
            throw '无法从 Git 读取受控文档清单。显式使用 -AllowReusedVersion 的本地打包可采用源码附带的文档清单。'
        }
        $manifest = Join-Path $Repository 'scripts/package-docs.txt'
        $paths = [IO.File]::ReadAllLines($manifest)
        Write-Warning 'Git 索引不可读，本地打包使用 scripts/package-docs.txt 中列出的文档。'
    }
    foreach ($relative in $paths) {
        if (-not $relative) { continue }
        # Require a repository-relative docs path without empty, dot or parent components.
        if ($relative -notlike 'docs/*' -or $relative -match '[:\\]|(^|/)\.{0,2}(/|$)|^docs/(diagrams|plans|reviews)(/|$)') {
            throw ("文档清单包含禁止打包的路径：{0}" -f $relative)
        }
        $target = Join-Path $Destination $relative
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
        [IO.File]::Copy((Join-Path $Repository $relative), $target, $true)
    }
}

function Add-MinGwRuntime([string]$TargetDir) {
    foreach ($name in 'libgcc_s_seh-1.dll', 'libstdc++-6.dll', 'libwinpthread-1.dll') {
        $source = Join-Path $MinGwBin $name
        $target = Join-Path $TargetDir $name
        Assert-File $source '缺少 MinGW 运行时'
        if (-not (Test-Path -LiteralPath $target)) {
            Copy-Item -LiteralPath $source -Destination $target
        }
    }
}

function Add-OffscreenPlatformPlugin([string]$TargetDir) {
    # windeployqt follows the interactive import graph and installs qwindows only. The
    # documented --screenshot mode selects qoffscreen before QApplication is constructed,
    # so that plugin is a runtime dependency as well.
    $source = Join-Path (Split-Path -Parent $QtBin) 'plugins\platforms\qoffscreen.dll'
    $platformDir = Join-Path $TargetDir 'platforms'
    Assert-File $source '缺少 Qt offscreen 平台插件'
    New-Item -ItemType Directory -Path $platformDir -Force | Out-Null
    Copy-Item -LiteralPath $source -Destination (Join-Path $platformDir 'qoffscreen.dll') -Force
}

function Remove-UnusedQuickStyles([string]$TargetDir) {
    # main.cpp selects Basic before creating the QML engine. windeployqt also
    # copies the optional imports from Controls/qmldir, even with --no-<module>.
    $controls = $TargetDir
    foreach ($part in 'qml', 'QtQuick', 'Controls') {
        $controls = Join-Path $controls $part
        if ((Get-Item -LiteralPath $controls -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "拒绝沿重解析点清理 Qt 样式: $controls"
        }
    }
    Assert-File (Join-Path $controls 'Basic\qmldir') '缺少 Qt Quick Controls Basic 模块'
    Assert-File (Join-Path $controls 'Basic\qtquickcontrols2basicstyleplugin.dll') '缺少 Qt Quick Controls Basic 插件'
    Assert-File (Join-Path $TargetDir 'Qt6QuickControls2Basic.dll') '缺少 Qt Quick Controls Basic 运行库'

    # Keep shared implementation modules, native dialogs and any new SDK imports.
    foreach ($style in 'Fusion', 'Imagine', 'Material', 'Universal', 'FluentWinUI3', 'Windows') {
        Remove-IfExists (Join-Path $controls $style)
        Remove-IfExists (Join-Path $TargetDir "Qt6QuickControls2$style.dll")
        Remove-IfExists (Join-Path $TargetDir "Qt6QuickControls2${style}StyleImpl.dll")
    }
}

function Add-QtGraphs2DModule([string]$TargetDir, [version]$QtVersion) {
    if ($QtVersion -lt [version]'6.12') { return }

    # Qt Graphs 6.12 loads QtGraphs2D.impl at runtime, so the static QML import scan
    # does not deploy it. Use the same SDK as windeployqt and ship release files only.
    $relativeImport = 'qml\QtGraphs2D\impl'
    $sourceImport = Join-Path (Split-Path -Parent $QtBin) $relativeImport
    $moduleFiles = foreach ($name in @('qmldir', 'qtgraphs2dimplplugin.dll', 'PointMarker.qml', 'ZoomAreaDelegate.qml')) {
        Join-Path $sourceImport $name
    }
    $implementation = Join-Path $QtBin 'Qt6Graphs2DImpl.dll'
    foreach ($source in ($moduleFiles + $implementation)) {
        Assert-File $source '缺少 Qt Graphs 2D 运行时文件'
    }

    $targetImport = Join-Path $TargetDir $relativeImport
    New-Item -ItemType Directory -Path $targetImport -Force | Out-Null
    Copy-Item -LiteralPath $moduleFiles -Destination $targetImport -Force
    Copy-Item -LiteralPath $implementation -Destination $TargetDir -Force
}

# Online speech plays the Collector's 16-bit PCM WAV files with QSoundEffect, which the
# Windows Media Foundation backend handles alone (main.cpp sets QT_MEDIA_BACKEND=windows).
# The FFmpeg backend is therefore not shipped: windeployqt runs with --no-ffmpeg
# --exclude-plugins ffmpegmediaplugin. Also reject optional video DLLs from other
# components such as OpenCV, not only Qt's backend and FFmpeg's library aliases.
$ForbiddenMediaPatterns = @(
    '*ffmpeg*'
    'avcodec-*.dll'
    'avformat-*.dll'
    'avutil-*.dll'
    'avdevice-*.dll'
    'avfilter-*.dll'
    'swresample-*.dll'
    'swscale-*.dll'
    'postproc-*.dll'
)

function Test-ForbiddenMediaFile([System.IO.FileInfo]$File) {
    foreach ($pattern in $ForbiddenMediaPatterns) {
        if ($File.Name -like $pattern) { return $true }
    }
    return $false
}

function Assert-MultimediaLayout([string]$TargetDir) {
    # Exactly one multimedia backend, the Windows one, and nothing FFmpeg anywhere.
    $pluginDir = Join-Path $TargetDir 'multimedia'
    $plugins = @(Get-ChildItem -LiteralPath $pluginDir -File -ErrorAction SilentlyContinue |
        Select-Object -ExpandProperty Name)
    $expected = @('windowsmediaplugin.dll')
    $unexpected = @($plugins | Where-Object { $expected -notcontains $_ })
    $missing = @($expected | Where-Object { $plugins -notcontains $_ })
    if ($unexpected.Count -gt 0 -or $missing.Count -gt 0) {
        throw ("multimedia 插件目录应当只有 {0}；实际: {1}" -f ($expected -join ', '), ($plugins -join ', '))
    }
    $ffmpeg = @(Get-ChildItem -LiteralPath $TargetDir -Recurse -File | Where-Object { Test-ForbiddenMediaFile $_ })
    if ($ffmpeg.Count -gt 0) {
        throw ("打包输出包含 FFmpeg 文件:`n{0}" -f (($ffmpeg | ForEach-Object { $_.FullName }) -join [Environment]::NewLine))
    }
    Write-Host ("  多媒体后端: multimedia\{0}；无 FFmpeg。" -f ($plugins -join ', ')) -ForegroundColor Green
}

function New-SilentWave([string]$Path) {
    # Canonical 44-byte RIFF/WAVE header plus 0.3 s of 24 kHz mono 16-bit silence: the
    # format the Collector writes into tts-cache\.
    $sampleRate = 24000
    $dataBytes = [int]($sampleRate * 2 * 3 / 10)
    $stream = [System.IO.File]::Create($Path)
    try {
        $writer = New-Object System.IO.BinaryWriter($stream)
        $ascii = [System.Text.Encoding]::ASCII
        $writer.Write($ascii.GetBytes('RIFF'))
        $writer.Write([uint32](36 + $dataBytes))
        $writer.Write($ascii.GetBytes('WAVEfmt '))
        $writer.Write([uint32]16)
        $writer.Write([uint16]1)
        $writer.Write([uint16]1)
        $writer.Write([uint32]$sampleRate)
        $writer.Write([uint32]($sampleRate * 2))
        $writer.Write([uint16]2)
        $writer.Write([uint16]16)
        $writer.Write($ascii.GetBytes('data'))
        $writer.Write([uint32]$dataBytes)
        $writer.Write((New-Object byte[] $dataBytes))
        $writer.Flush()
    }
    finally {
        $stream.Dispose()
    }
}

function Assert-NoForbiddenPayload([string]$TargetDir) {
    $forbidden = Get-ChildItem -LiteralPath $TargetDir -Recurse -File | Where-Object {
        # Injection payload, proprietary Oodle library, pcap runtime, game binaries and
        # raw capture files: docs/privacy-boundary.md sections 3, 4 and 7.
        $_.Name -like 'deucalion*' -or
        $_.Name -like 'oo2net*.dll' -or
        $_.Name -ieq 'wpcap.dll' -or
        $_.Name -ieq 'Packet.dll' -or
        $_.Name -like '*npcap*' -or
        $_.Name -ieq 'ffxiv.exe' -or
        $_.Name -ieq 'ffxiv_dx11.exe' -or
        $_.Extension -ieq '.pcap' -or
        $_.Extension -ieq '.pcapng' -or

        # A database or log would carry a user's recorded play history and machine
        # diagnostics; neither belongs in a package.
        $_.Extension -ieq '.db' -or
        $_.Extension -ieq '.db-wal' -or
        $_.Extension -ieq '.db-shm' -or
        $_.Extension -ieq '.sqlite' -or
        $_.Extension -ieq '.sqlite3' -or
        $_.Extension -ieq '.log' -or

        # Symbols ship embedded (Directory.Build.props sets DebugType=embedded plus PathMap
        # for Release). A loose .pdb must never be staged: portable PDBs store absolute
        # source paths segment by segment and would leak the maintainer's drive layout.
        $_.Extension -ieq '.pdb' -or

        # A .trx or coverage file means test output leaked into the staging directory.
        $_.Extension -ieq '.trx' -or

        # FFmpeg: not needed to play WAV files (see $ForbiddenMediaPatterns).
        (Test-ForbiddenMediaFile $_)
    }

    if ($forbidden) {
        $names = $forbidden | ForEach-Object { $_.FullName }
        throw ("打包输出包含被禁止的文件:`n{0}" -f ($names -join [Environment]::NewLine))
    }

    # Synthetic profiles describe no real client and must never be offered to the live
    # profile selector in an installed build.
    $synthetic = Get-ChildItem -LiteralPath $TargetDir -Recurse -Force -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match '[\\/]protocol-profiles[\\/]synthetic([\\/]|$)' }
    if ($synthetic) {
        $names = $synthetic | ForEach-Object { $_.FullName }
        throw ("打包输出包含合成协议档案:`n{0}" -f ($names -join [Environment]::NewLine))
    }
}

function Invoke-StagedCollectorJson {
    # Query the packaged Collector instead of asserting a literal in this script. What each
    # field is worth:
    #
    #   packaged_verified_profile_status is derived from the artifact: --list-profiles walks
    #   the profile files that were staged, so it changes when the package changes.
    #
    #   live_capture_status and the doctor's own public_distribution_ready are not
    #   measurements but compile-time constants in the staged binary
    #   (src/Collector/Capture/CaptureDiagnostics.cs: CaptureDiagnosticsSnapshot
    #   .LiveCaptureStatus, and a literal `true`). Reading them proves only that the metadata
    #   and the shipped binary came from one build, so they must not be described as
    #   measured. The release blockers are the three that follow: no VERIFIED profile in the
    #   package, a source worktree that is dirty or that git cannot read, -SkipVerify.
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [Parameter(Mandatory = $true)][string[]]$CollectorArgs,
        [Parameter(Mandatory = $true)][int[]]$AllowedExitCodes,
        [Parameter(Mandatory = $true)][string]$Label,
        [int]$ProbeTimeoutSeconds = 60
    )

    $exe = Join-Path $TargetDir 'MentorRecorder.Collector.exe'
    Assert-File $exe '缺少 Collector 可执行文件'

    # Scratch data directory: the probe must not write a database or log into the artifact
    # it is describing, which Assert-NoForbiddenPayload would then reject.
    $scratch = Join-Path ([System.IO.Path]::GetTempPath()) ("mr-pkg-probe-{0}" -f ([guid]::NewGuid().ToString('N')))
    New-Item -ItemType Directory -Path $scratch -Force | Out-Null
    try {
        $startInfo = New-IsolatedPackageStartInfo -Executable $exe -Arguments $CollectorArgs `
            -WorkingDirectory $TargetDir
        $childEnvironment = $startInfo.get_EnvironmentVariables()
        $childEnvironment['MR_DATA_DIR'] = $scratch
        # Shared-calibration kill switch (docs/privacy-boundary.md section 8.2): a packaging probe never downloads.
        $childEnvironment['MR_DISABLE_SHARED_FETCH'] = '1'
        # Online-speech kill switch (docs/privacy-boundary.md section 8.3): a packaging probe never speaks online.
        $childEnvironment['MR_DISABLE_ONLINE_SPEECH'] = '1'
        # Update-check kill switch (docs/privacy-boundary.md section 8.4): a packaging probe never checks for updates.
        $childEnvironment['MR_DISABLE_UPDATE_CHECK'] = '1'
        # Duty-community kill switch (docs/privacy-boundary.md section 8.7): a packaging probe never fetches or submits.
        $childEnvironment['MR_DISABLE_DUTY_COMMUNITY'] = '1'
        $childEnvironment['MR_DISABLE_MENTOR_POOL'] = '1'

        $process = [System.Diagnostics.Process]::Start($startInfo)
        try {
            $stdoutTask = $process.StandardOutput.ReadToEndAsync()
            $stderrTask = $process.StandardError.ReadToEndAsync()
            # Bounded: --capture-doctor probes Npcap and looks for the game process, so a
            # wedged driver or hung enumeration would otherwise stall the packaging run
            # with no output.
            if (-not $process.WaitForExit($ProbeTimeoutSeconds * 1000)) {
                try { $process.Kill($true) } catch { }
                throw ("{0} 在 {1} 秒内没有退出，已强制结束。" -f $Label, $ProbeTimeoutSeconds)
            }
            $processExit = $process.ExitCode
            $stdout = $stdoutTask.GetAwaiter().GetResult()
            $stderr = $stderrTask.GetAwaiter().GetResult()
        }
        finally {
            $process.Dispose()
        }

        if ($AllowedExitCodes -notcontains $processExit) {
            throw ("{0} 退出码 {1}（允许 {2}）:`n{3}`n{4}" -f $Label, $processExit, ($AllowedExitCodes -join ','),
                (Format-ProcessOutputExcerpt $stdout), (Format-ProcessOutputExcerpt $stderr))
        }

        try {
            return ($stdout | ConvertFrom-Json)
        }
        catch {
            throw ("{0} 的输出不是 JSON:`n{1}" -f $Label, (Format-ProcessOutputExcerpt $stdout))
        }
    }
    finally {
        Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue
    }
}

function Get-PackagedVerifiedProfileIds($ProfileReport) {
    # Synthetic profiles have already been removed from the stage, so this lists what an
    # installed build would offer the selector.
    if (-not $ProfileReport -or -not $ProfileReport.profiles) { return @() }
    return @($ProfileReport.profiles |
        Where-Object { $_.status -eq 'VERIFIED' -and $_.usable } |
        ForEach-Object { [string]$_.profile_id } |
        Sort-Object)
}

function Format-PackagedProfileStatus([string[]]$VerifiedIds) {
    if ($VerifiedIds.Count -eq 0) { return 'NONE' }
    return ('VERIFIED ({0})' -f ($VerifiedIds -join ', '))
}

function Assert-NoLocalPathLeak([string]$TargetDir) {
    # Assert-NoForbiddenPayload rejects a file that must not be here; this rejects a string
    # that must not be here: the maintainer's repository path embedded in a shipped binary.
    # Directory.Build.props sets PathMap so the compiler never records it, and this check
    # proves it against the artifact rather than against the setting.
    #
    # Both encodings are searched: .NET metadata and PE debug directories store UTF-8, while
    # a Qt/Win32 resource or wide-char literal stores UTF-16LE.
    #
    # Both separators are searched: MSVC and .NET record the backslash form, while CMake,
    # qmlcachegen and the rest of the Qt build write __FILE__ and generated-source paths
    # with forward slashes.
    $latin1 = [System.Text.Encoding]::GetEncoding(28591)
    $needleRoot = [System.IO.Path]::GetFullPath($RepoRoot).TrimEnd('\')
    $needleForms = [ordered]@{
        'backslash'   = $needleRoot
        'forwardslash' = $needleRoot.Replace('\', '/')
    }
    $needles = [ordered]@{}
    foreach ($form in $needleForms.Keys) {
        $value = $needleForms[$form]
        if ($form -ne 'backslash' -and $value -eq $needleForms['backslash']) { continue }
        $needles["UTF-8/$form"] = $latin1.GetString([System.Text.Encoding]::UTF8.GetBytes($value))
        $needles["UTF-16LE/$form"] =
            $latin1.GetString([System.Text.Encoding]::Unicode.GetBytes($value))
    }

    $offenders = @()
    foreach ($file in Get-ChildItem -LiteralPath $TargetDir -Recurse -File) {
        # Documentation and checksums legitimately name the source tree, so only binaries
        # and generated metadata are scanned.
        if ($file.Extension -imatch '^\.(md|txt|json)$') { continue }

        $bytes = [System.IO.File]::ReadAllBytes($file.FullName)
        $text = $latin1.GetString($bytes)
        foreach ($encoding in $needles.Keys) {
            if ($text.IndexOf($needles[$encoding], [StringComparison]::Ordinal) -ge 0) {
                $offenders += ('{0} ({1})' -f $file.FullName, $encoding)
            }
        }
    }

    if ($offenders.Count -gt 0) {
        throw ("发布产物内嵌了本机源码路径（{0}）；请确认 Directory.Build.props 的 PathMap/DebugType 生效:`n{1}" -f
            $needleRoot, ($offenders -join [Environment]::NewLine))
    }

    Write-Host ("  产物中不含本机源码路径（{0}）。" -f $needleRoot) -ForegroundColor Green
}

function Assert-StagedVersion([string]$TargetDir) {
    # Every place a version can be read off this release must agree with
    # Directory.Build.props, in the shape that place is able to carry:
    #
    #   FileVersion      a Win32 VERSIONINFO resource: four numbers, no suffix. Compared
    #                    against the numeric part.
    #   ProductVersion   a string field (the Collector's comes from InformationalVersion,
    #                    the Desktop's from app.rc.in). Compared against the full version,
    #                    so a test build that lost its -beta.N on the way into a binary is
    #                    caught here rather than by a user who cannot tell the two apart.
    #   BUILD-METADATA   the full version, plus `prerelease` saying what that shape means.
    #   CHANGELOG.md     [Unreleased] while this is a prerelease, "## [x.y.z]" for a release.
    $observed = [ordered]@{}
    $mismatched = @()

    foreach ($exe in 'MentorRecorder.Collector.exe', 'MentorRecorder.Desktop.exe') {
        $path = Join-Path $TargetDir $exe
        Assert-File $path '缺少可执行文件'
        $info = (Get-Item -LiteralPath $path).VersionInfo
        $observed["$exe (FileVersion)"] = @((Get-NormalizedVersion $info.FileVersion), $VersionNumeric)
        $observed["$exe (ProductVersion)"] = @((Get-FullVersion $info.ProductVersion), $Version)
    }

    $metadataPath = Join-Path $TargetDir 'BUILD-METADATA.json'
    Assert-File $metadataPath '缺少 BUILD-METADATA.json'
    $metadata = (Get-Content -LiteralPath $metadataPath -Raw -Encoding UTF8) | ConvertFrom-Json
    $observed['BUILD-METADATA.json'] = @((Get-FullVersion $metadata.version), $Version)
    $observed['BUILD-METADATA.json (prerelease)'] =
        @([string][bool]$metadata.prerelease, [string]$IsPrerelease)
    if ($null -ne $updatePolicy) {
        if ($metadata.PSObject.Properties.Name -cnotcontains 'update_policy' -or
            (ConvertTo-Json -InputObject $metadata.update_policy -Compress) -cne
            (ConvertTo-Json -InputObject $updatePolicy -Compress)) {
            throw 'BUILD-METADATA.json 的 update_policy 与版本预检不一致。'
        }
    }

    foreach ($key in $observed.Keys) {
        $value = $observed[$key][0]
        $expected = $observed[$key][1]
        Write-Host ("  {0,-44} {1}" -f $key, $(if ($value) { $value } else { '(读不到 / unreadable)' }))
        if ($value -ne $expected) { $mismatched += ("{0}（应为 {1}）" -f $key, $expected) }
    }

    # The CHANGELOG rule is not an equality, so it is reported on its own line.
    $heading = Get-TopChangelogHeading $ChangelogPath
    Write-Host ("  {0,-44} {1}" -f 'CHANGELOG.md', $(if ($heading) { "[$heading]" } else { '(读不到 / unreadable)' }))
    $refusal = Get-ChangelogTopRefusal -Heading $heading -Version $Version
    if ($refusal) { $mismatched += $refusal }

    if ($mismatched.Count -gt 0) {
        throw ("版本不一致：Directory.Build.props 是 {0}，但:`n{1}" -f
            $Version, (($mismatched | ForEach-Object { '  - ' + $_ }) -join [Environment]::NewLine))
    }

    Write-Host ("  全部与 Directory.Build.props 一致（{0}{1}）。" -f
        $Version, $(if ($IsPrerelease) { '，先行版' } else { '' })) -ForegroundColor Green
}

function Assert-ReleasedChangelogSectionsUnchanged {
    # A published section records what a tag contains, so every "## [X.Y.Z]" or
    # "## [X.Y.Z-beta.N]" section with a matching tag must read exactly as it did at that tag -
    # heading line included - and must still be there. Newer entries belong under [Unreleased]
    # or the next version.
    # The comparison itself is Get-ReleasedChangelogSectionChange in package-version.ps1.
    $git = Get-Command git -ErrorAction SilentlyContinue
    if (-not $git) {
        Write-Host '  跳过：找不到 git，无法核对已发布的 CHANGELOG 段落。' -ForegroundColor Yellow
        return
    }
    $tags = @(& git -C $RepoRoot tag --list 'v*' 2>$null)
    if ($LASTEXITCODE -ne 0) {
        Write-Host '  跳过：当前目录不是 git 仓库，无法核对已发布的 CHANGELOG 段落。' -ForegroundColor Yellow
        return
    }
    $working = Get-Content -LiteralPath $ChangelogPath -Raw -Encoding UTF8
    $changed = @()
    $checked = 0
    $protected = [System.Collections.Generic.HashSet[string]]::new()
    # git writes UTF-8; PowerShell decodes native output with the console code page, which on
    # a Chinese Windows is GBK. Read the tagged file through UTF-8 or every CJK line "differs".
    $previousEncoding = [Console]::OutputEncoding
    try {
    [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false
    foreach ($tag in $tags) {
        # Formal and prerelease tags alike: a beta is published as its own section under an
        # empty [Unreleased] (audit 2026-11-20 N2-3). A beta tag from before that practice has
        # no such section and is skipped below as having nothing to protect.
        $version = Get-ReleasedChangelogTagVersion -Tag $tag
        if ($null -eq $version) { continue }
        # The tagged text is read first: a section that is missing from the working copy -
        # deleted, or renamed to another version - is a change, not a reason to skip.
        $tagged = & git -C $RepoRoot show ("{0}:CHANGELOG.md" -f $tag) 2>$null
        if ($LASTEXITCODE -ne 0) { continue }  # tag predates the changelog
        $taggedText = $tagged -join "`n"
        if ($null -eq (Get-ChangelogSection -Text $taggedText -Version $version)) { continue }   # never released with a section: nothing to protect
        $checked++
        $protected.Add($version) | Out-Null
        $change = Get-ReleasedChangelogSectionChange -Tagged $taggedText -Working $working -Version $version
        if ($change) { $changed += ("{0}（{1}）" -f $tag, $change) }
    }
    # Every version in scripts/released-versions.txt is released too, tagged or not: local tags
    # can be missing or deleted, and an untagged beta was still published under its section
    # (audit 2026-12-02, M-3).
    # - A version listed when the ledger was seeded keeps the text its section had then, recorded
    #   as a fingerprint in scripts/released-changelog-sections.txt: many of those sections were
    #   edited after their package was built, before any guard existed, so no commit holds the
    #   text to protect (audit 2026-12-02, H-1).
    # - A version added later is compared with the CHANGELOG.md of the commit its package was
    #   built from; for a "+dirty" or "unknown" entry, or a commit this clone lacks, with the first
    #   commit that wrote its heading (Get-LedgerChangelogBaseCommit).
    $ledger = Read-ReleasedVersionLedger -Path (Get-ReleasedVersionLedgerPath -RepoRoot $RepoRoot)
    if ($ledger.Problem -and -not (Test-Path -LiteralPath $ledger.Path)) {
        Write-Host ('  跳过已用版本号清单：{0}。' -f $ledger.Problem) -ForegroundColor Yellow
    }
    elseif ($ledger.Problem) {
        throw ("无法核对已发布的 CHANGELOG 段落：{0}" -f $ledger.Problem)
    }
    else {
        $frozen = Read-ReleasedChangelogFingerprints -Path (Get-ReleasedChangelogFingerprintPath -RepoRoot $RepoRoot)
        if ($frozen.Problem) { throw ("无法核对已发布的 CHANGELOG 段落：{0}" -f $frozen.Problem) }
        foreach ($version in $ledger.Entries.Keys) {
            if ($protected.Contains($version)) { continue }
            if ($frozen.Entries.Contains($version)) {
                $checked++
                $change = Get-FrozenChangelogSectionChange -Working $working -Version $version -Fingerprint $frozen.Entries[$version]
                if ($change) { $changed += ("{0}（scripts/released-changelog-sections.txt：{1}）" -f $version, $change) }
                continue
            }
            $base = Get-LedgerChangelogBaseCommit -RepoRoot $RepoRoot -Version $version -Recorded $ledger.Entries[$version]
            if ($base.Problem) { throw ("无法核对已发布的 CHANGELOG 段落：{0}" -f $base.Problem) }
            if ($null -eq $base.Commit) { continue }   # never committed with a section: nothing to protect
            $based = & git -C $RepoRoot show ("{0}:CHANGELOG.md" -f $base.Commit) 2>$null
            if ($LASTEXITCODE -ne 0) { continue }   # commit predates the changelog
            $basedText = $based -join "`n"
            if ($null -eq (Get-ChangelogSection -Text $basedText -Version $version)) { continue }
            $checked++
            $change = Get-ReleasedChangelogSectionChange -Tagged $basedText -Working $working -Version $version
            if ($change) {
                $changed += ("{0}（scripts/released-versions.txt，对照 {1}：{2}）" -f
                    $version, $base.Commit.Substring(0, 12), $change)
            }
        }
    }
    } finally { [Console]::OutputEncoding = $previousEncoding }
    if ($changed.Count -gt 0) {
        throw (("CHANGELOG.md 里已发布的段落在发布之后被修改了：{0}。" +
                "已发布段落记录的是那个 tag 或打包提交的内容（清单建立前发布的段落记录的是冻结时的文字）；" +
                "新的变更请写到 [Unreleased] 或下一个版本。") -f
               ($changed -join '; '))
    }
    Write-Host ("  已核对 {0} 个已发布段落与其 tag、打包提交或冻结时的文字一致。" -f $checked) -ForegroundColor Green
}

function Assert-InstallDeleteCoverage([string]$TargetDir) {
    # [InstallDelete] in installer/MentorRecorder.iss clears the loose-file directories before
    # an upgrade copies the new ones over them, so a protocol profile, Qt plugin or QML module
    # withdrawn in this release cannot survive in {app}; a stale protocol profile would still
    # be offered by the selector.
    #
    # That list is hand-written while the layout it must cover comes from windeployqt, which
    # adds and renames plugin directories between Qt releases. An uncovered directory would
    # fail silently, on upgrade, on a user's machine, so the list is checked against the
    # layout actually being shipped.
    if (-not (Test-Path -LiteralPath $InstallerScript)) {
        throw ("找不到安装器脚本: {0}" -f $InstallerScript)
    }

    $declared = [System.Collections.Generic.HashSet[string]]::new(
        [System.StringComparer]::OrdinalIgnoreCase)
    foreach ($line in Get-Content -LiteralPath $InstallerScript -Encoding UTF8) {
        # Matches the directory name in:  Type: filesandordirs; Name: "{app}\qml"
        $match = [regex]::Match($line, 'Name:\s*"\{app\}\\([^"\\]+)"')
        if ($match.Success) { [void]$declared.Add($match.Groups[1].Value) }
    }

    $staged = @(Get-ChildItem -LiteralPath $TargetDir -Directory | Select-Object -ExpandProperty Name)
    $uncovered = @($staged | Where-Object { -not $declared.Contains($_) })

    if ($uncovered.Count -gt 0) {
        $names = $uncovered -join [Environment]::NewLine
        throw ("以下目录会被安装到 {app}，但 installer/MentorRecorder.iss 的 [InstallDelete] " +
            "没有覆盖它们；升级时上一版本的内容会残留：" + [Environment]::NewLine + $names)
    }

    Write-Host ("  [InstallDelete] 覆盖了全部 {0} 个子目录。" -f $staged.Count) -ForegroundColor Green
}

# One "<sha256>  <relative/path>" line per file under $TargetDir, in path order: what
# SHA256SUMS.txt holds. The manifest itself is not one of its lines.
function Get-StageChecksumLines([string]$TargetDir) {
    foreach ($file in Get-ChildItem -LiteralPath $TargetDir -Recurse -File | Sort-Object FullName) {
        $relative = [System.IO.Path]::GetRelativePath($TargetDir, $file.FullName) -replace '\\', '/'
        if ($relative -ceq 'SHA256SUMS.txt') { continue }
        $hash = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        '{0}  {1}' -f $hash, $relative
    }
}

# ISCC packs $TargetDir as it is when it runs. It must still hold exactly what its SHA256SUMS.txt
# lists - the files the zip was made from - or the installer would ship something no checksum
# describes.
function Assert-StageMatchesChecksums([string]$TargetDir) {
    $manifest = Join-Path $TargetDir 'SHA256SUMS.txt'
    Assert-File $manifest '发布目录缺少 SHA256SUMS.txt'
    $listed = [string[]]@(Get-Content -LiteralPath $manifest -Encoding utf8 | Where-Object { $_ })
    $current = [string[]]@(Get-StageChecksumLines $TargetDir)
    $listedSet = [System.Collections.Generic.HashSet[string]]::new($listed, [StringComparer]::Ordinal)
    $currentSet = [System.Collections.Generic.HashSet[string]]::new($current, [StringComparer]::Ordinal)
    $differences = @($listed | Where-Object { -not $currentSet.Contains($_) } | ForEach-Object { "- $_" }) +
        @($current | Where-Object { -not $listedSet.Contains($_) } | ForEach-Object { "+ $_" })
    if ($differences.Count -gt 0) {
        throw ("发布目录在生成 SHA256SUMS.txt 之后有改动，不能据此生成安装器（- 为清单所列，+ 为现状）：" +
            [Environment]::NewLine + ($differences -join [Environment]::NewLine))
    }
}

function Get-ArtifactChecksumLine([string]$Path) {
    $digest = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
    '{0}  {1}' -f $digest, (Split-Path -Leaf $Path)
}

function New-OcrComponentArchive([string]$Path) {
    $source = Get-OcrRuntimeDirectory -RepoRoot $RepoRoot
    $manifest = Assert-OcrRuntime -RuntimeDirectory $source -RepoRoot $RepoRoot
    Assert-NoForbiddenPayload $source
    Assert-NoLocalPathLeak $source

    # Emit only pinned, regular files with the exact path spelling the Collector accepts.
    # A build cache can lack its own copy of the manifest, so use the same bytes as MSBuild.
    $zip = [IO.Compression.ZipFile]::Open($Path, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($file in $manifest.files) {
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $zip, (Join-Path $source $file.path), ('ocr/' + $file.path))
        }
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $zip, (Join-Path $RepoRoot 'docs/licenses/ocr/dependency-manifest.json'), 'ocr/OCR-DEPENDENCIES.json')
    }
    finally {
        $zip.Dispose()
    }
    if ((Get-Item -LiteralPath $Path).Length -gt 160MB) {
        throw 'OCR 组件包超过下载上限 160 MiB。'
    }
}

function Assert-RequiredContent([string]$TargetDir) {
    # What a GPL-3.0 distribution and a reproducible validation build must carry; a missing
    # entry is a licensing or traceability failure.
    $required = @(
        'MentorRecorder.Collector.exe'
        'MentorRecorder.Desktop.exe'
        'Qt6Multimedia.dll'
        'multimedia\windowsmediaplugin.dll'
        'LICENSE'
        'THIRD_PARTY_NOTICES.md'
        $PackagedRootDocs
        'SOURCE_CODE.md'
        'BUILD-METADATA.json'
        'SHA256SUMS.txt'
        'docs\privacy-boundary.md'
        'docs\release-checklist.md'
        'docs\third-party-licenses.md'
    )

    $missing = @()
    foreach ($relative in $required) {
        if (-not (Test-Path -LiteralPath (Join-Path $TargetDir $relative))) {
            $missing += $relative
        }
    }

    if ($missing.Count -gt 0) {
        throw ("打包输出缺少必需文件:`n{0}" -f ($missing -join [Environment]::NewLine))
    }

    if (Test-Path -LiteralPath (Join-Path $TargetDir 'ocr')) {
        throw '主程序发布目录内不应包含单独分发的 OCR 运行时。'
    }
    Write-Host ("  必需文件齐全（{0} 项）。" -f $required.Count) -ForegroundColor Green
}

function Get-EmbeddedManifest([string]$Path) {
    # The application manifest Windows reads when the process starts: resource type 24
    # (RT_MANIFEST), name 1, any language. Read straight out of the PE resource directory;
    # the file is never loaded or run. $null when the executable carries none.
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    $read16 = {
        param([long]$At)
        if ($At -lt 0 -or $At + 2 -gt $bytes.Length) { throw ("{0} 不是完整的 PE 文件" -f $Path) }
        [long][BitConverter]::ToUInt16($bytes, [int]$At)
    }
    $read32 = {
        param([long]$At)
        if ($At -lt 0 -or $At + 4 -gt $bytes.Length) { throw ("{0} 不是完整的 PE 文件" -f $Path) }
        [long][BitConverter]::ToUInt32($bytes, [int]$At)
    }
    if ((& $read16 0) -ne 0x5A4D) { throw ("{0} 不是 Windows 可执行文件" -f $Path) }
    $pe = & $read32 0x3C
    if ((& $read32 $pe) -ne 0x4550) { throw ("{0} 不是 Windows 可执行文件" -f $Path) }
    $sectionCount = & $read16 ($pe + 6)
    $optional = $pe + 24
    $directories = switch (& $read16 $optional) {
        0x20B { $optional + 112 }
        0x10B { $optional + 96 }
        default { throw ("{0} 的 PE 可选头无法识别" -f $Path) }
    }
    $resourceRva = & $read32 ($directories + 2 * 8)
    if ($resourceRva -eq 0) { return $null }
    $sectionTable = $optional + (& $read16 ($pe + 20))
    $toOffset = {
        param([long]$Rva)
        for ($i = 0; $i -lt $sectionCount; $i++) {
            $header = $sectionTable + 40 * $i
            $start = & $read32 ($header + 12)
            $size = [Math]::Max((& $read32 ($header + 8)), (& $read32 ($header + 16)))
            if ($Rva -ge $start -and $Rva -lt $start + $size) {
                return (& $read32 ($header + 20)) + ($Rva - $start)
            }
        }
        throw ("{0} 的资源表不在任何节内" -f $Path)
    }
    # Every level is an IMAGE_RESOURCE_DIRECTORY whose entries follow its 16-byte header. An
    # entry's first word is its id (top bit set: a name instead), its second the offset of
    # what it points to, relative to the resource root; top bit set means a subdirectory.
    $child = {
        param([long]$Directory, [long]$Id)
        $count = (& $read16 ($Directory + 12)) + (& $read16 ($Directory + 14))
        for ($i = 0; $i -lt $count; $i++) {
            $entry = $Directory + 16 + 8 * $i
            if ($Id -ge 0 -and (& $read32 $entry) -ne $Id) { continue }
            return & $read32 ($entry + 4)
        }
        return $null
    }
    $subdirectory = 0x80000000L
    $root = & $toOffset $resourceRva
    $types = & $child $root 24
    if ($null -eq $types -or ($types -band $subdirectory) -eq 0) { return $null }
    $names = & $child ($root + ($types -band 0x7FFFFFFFL)) 1
    if ($null -eq $names -or ($names -band $subdirectory) -eq 0) { return $null }
    $language = & $child ($root + ($names -band 0x7FFFFFFFL)) -1
    if ($null -eq $language -or ($language -band $subdirectory) -ne 0) { return $null }
    $start = & $toOffset (& $read32 ($root + $language))
    $size = & $read32 ($root + $language + 4)
    if ($start + $size -gt $bytes.Length) { throw ("{0} 的清单资源超出文件末尾" -f $Path) }
    return [System.Text.Encoding]::UTF8.GetString($bytes, [int]$start, [int]$size).TrimStart([char]0xFEFF)
}

function Assert-DesktopExecutable([string]$ExePath) {
    # What Windows applies to the Desktop process is declared inside the executable
    # (src/Desktop/resources/app/MentorRecorder.Desktop.manifest, embedded by app.rc.in): it
    # starts with the user's own rights, accepts long paths and runs as a Windows 10/11
    # program. A missing or different manifest fails the package; nothing depends on a side
    # file that is copied only if it happens to exist (review OJ-5).
    Assert-File $ExePath '缺少 Desktop 可执行文件'
    $problems = @()
    $text = Get-EmbeddedManifest $ExePath
    if (-not $text) {
        $problems += '没有内嵌应用程序清单（RT_MANIFEST 1）'
    }
    else {
        $manifest = [xml]$text
        $levels = @($manifest.SelectNodes("//*[local-name()='requestedExecutionLevel']"))
        if ($levels.Count -ne 1 -or $levels[0].GetAttribute('level') -ne 'asInvoker' -or
            $levels[0].GetAttribute('uiAccess') -eq 'true') {
            $problems += '清单的 requestedExecutionLevel 不是 asInvoker'
        }
        $longPaths = @($manifest.SelectNodes("//*[local-name()='longPathAware']"))
        if ($longPaths.Count -ne 1 -or $longPaths[0].InnerText.Trim() -ne 'true') {
            $problems += '清单没有声明 longPathAware = true'
        }
        $supported = @($manifest.SelectNodes("//*[local-name()='supportedOS']") |
            ForEach-Object { $_.GetAttribute('Id') })
        if ($supported -notcontains '{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}') {
            $problems += '清单没有声明支持 Windows 10/11'
        }
    }

    # MR_DEV_COLLECTOR_DISCOVERY (src/Desktop/CMakeLists.txt) compiles in the MR_COLLECTOR_PATH
    # override and the walk up into a source checkout, for developer builds only (reviews OH-8,
    # DT2-X3). qEnvironmentVariable receives a NUL-terminated narrow string. The bundled
    # changelog and QM source messages also mention the name, followed by Markdown or
    # message delimiters; those resource bytes do not mean the override was compiled in.
    $latin1 = [System.Text.Encoding]::Latin1.GetString([System.IO.File]::ReadAllBytes($ExePath))
    if ($latin1.IndexOf('MR_COLLECTOR_PATH' + [char]0, [StringComparison]::Ordinal) -ge 0) {
        $problems += '以 MR_DEV_COLLECTOR_DISCOVERY 构建（开发用的 Collector 查找），不得发布'
    }

    # MR_DEV_BUILD (src/Desktop/CMakeLists.txt, src/Desktop/cpp/transport/BuildFlavour.h): a development
    # build keeps its data under %LOCALAPPDATA%\MentorRecorder-dev and serves its own pipe, so
    # it must never ship as the software. The binary carries exactly one NUL-terminated narrow
    # stamp naming its flavour; the development one fails the package, and a binary without
    # the distribution one is not a build this script knows how to vouch for.
    if ($latin1.IndexOf('MR_BUILD_FLAVOUR=development' + [char]0, [StringComparison]::Ordinal) -ge 0) {
        $problems += '以 MR_DEV_BUILD=ON 构建（开发构建：数据目录 MentorRecorder-dev、独立管道、dev 标记），不得发布；请经 scripts/build.ps1 -Distribution 构建'
    }
    elseif ($latin1.IndexOf('MR_BUILD_FLAVOUR=distribution' + [char]0, [StringComparison]::Ordinal) -lt 0) {
        $problems += '可执行文件中没有正式构建的口味标记（MR_BUILD_FLAVOUR），无法确认其数据目录与管道'
    }

    if ($problems.Count -gt 0) {
        throw ("{0}:`n{1}" -f $ExePath, (($problems | ForEach-Object { '  - ' + $_ }) -join [Environment]::NewLine))
    }
    Write-Host '  Desktop 内嵌清单：asInvoker、长路径、Windows 10/11；不含开发用的 Collector 查找；正式构建口味。' -ForegroundColor Green
}

Write-Head '打包 / Packaging'
Write-Host ("配置: {0}" -f $Configuration)
Write-Host ("输出目录: {0}" -f $OutputRoot)

Assert-File $CollectorProject '缺少 Collector 项目文件'
Assert-File $Windeployqt '缺少 windeployqt'
Assert-File $BuildScript '缺少构建脚本'
Assert-File $VerifyScript '缺少验证脚本'

# The CHANGELOG rules need nothing built, so they are checked before the verify and build steps:
# a run that cannot pass them stops here instead of after twenty minutes of building the
# distribution flavour (audit 2026-11-03, M-2). Assert-StagedVersion checks the binaries later.
Write-Head '版本预检 / Version preflight'
$changelogRefusal = Get-ChangelogTopRefusal -Heading (Get-TopChangelogHeading $ChangelogPath) -Version $Version
if ($changelogRefusal) {
    throw ("版本不一致：Directory.Build.props 是 {0}，但 {1}" -f $Version, $changelogRefusal)
}
Assert-ReleasedChangelogSectionsUnchanged
# What HEAD shows about being the release commit of this version: its subject, whether it writes the
# version's CHANGELOG section, and whether an earlier commit already carries the same release subject.
# A subject alone let an empty "chore(release): 1.10.1-beta.3" on top of a CI fix pass for the release
# commit (audit 2026-12-06, M-1).
$releaseCommit = Get-ReleaseCommitState -RepoRoot $RepoRoot -Version $Version
# A release number handed to anyone is spent: the real release under the same number is never
# offered as an update (audit 2026-11-20 M-2). Refused here, before twenty minutes of building.
$unsuffixedRefusal = Get-UnsuffixedVersionRefusal -Version $Version -SkipVerify:$SkipVerify `
    -ReleaseCommit $releaseCommit
if ($unsuffixedRefusal) {
    if (-not $AllowUnsuffixedVersion) {
        throw $unsuffixedRefusal
    }
    Write-Host ("  按 -AllowUnsuffixedVersion 继续：{0}" -f $unsuffixedRefusal) -ForegroundColor Yellow
}
# A verified prerelease package comes from its own "chore(release): X.Y.Z-beta.N" commit, which
# records what the number contains; a -SkipVerify tester build may come from any tree and is
# reported as spending its number at the end of the run (audit 2026-12-02, M-1).
$prereleaseRefusal = Get-PrereleaseSourceRefusal -Version $Version -SkipVerify:$SkipVerify `
    -ReleaseCommit $releaseCommit
if ($prereleaseRefusal) {
    throw $prereleaseRefusal
}
# A published number, beta included, is never issued again with other content: an installed
# copy compares equal to the reissue and is never offered it (audit 2026-11-26 M-2). The tag
# v<Version> may exist only on HEAD itself. Tags can be missing or deleted, and a tester build or
# an untagged beta spends a number without one, so scripts/released-versions.txt is consulted as
# well: a listed version may be packaged again only from its recorded commit, clean (audit
# 2026-12-02, M-1 and M-3).
$versionTag = Get-VersionTagState -RepoRoot $RepoRoot -Version $Version
$sourceStateBeforeVerify = Get-SourceTreeState -RepoRoot $RepoRoot
$versionProblem = $versionTag.Problem
if ($versionTag.TagCommit -and $sourceStateBeforeVerify.Problem) { $versionProblem = $sourceStateBeforeVerify.Problem }
$reusedVersionRefusal = Get-ReusedVersionRefusal -Version $Version -TagCommit $versionTag.TagCommit `
    -HeadCommit $sourceStateBeforeVerify.Commit -Problem $versionProblem -Dirty ([bool]$sourceStateBeforeVerify.Dirty)
$releasedLedger = Read-ReleasedVersionLedger -Path (Get-ReleasedVersionLedgerPath -RepoRoot $RepoRoot)
# The working copy of the ledger does not count as a change (Get-SourceTreeState), so a committed
# line removed from it went unnoticed and its number could be issued again (audit 2026-12-06, M-1).
if (-not $reusedVersionRefusal) {
    $reusedVersionRefusal = Get-LedgerRemovalRefusal -Ledger $releasedLedger `
        -Committed (Read-CommittedReleasedVersionLedger -RepoRoot $RepoRoot)
}
# Lines written before the 2026-12-04 history rewrite name the old commits; the map in
# scripts/rewritten-commits.txt gives the new commit with the same tree (audit 2026-12-06, M-3).
if (-not $reusedVersionRefusal) {
    $reusedVersionRefusal = Get-LedgerReuseRefusal -Version $Version -Ledger $releasedLedger `
        -HeadCommit $sourceStateBeforeVerify.Commit -Dirty ([bool]$sourceStateBeforeVerify.Dirty) `
        -Problem $sourceStateBeforeVerify.Problem `
        -Rewritten (Read-RewrittenCommitMap -Path (Get-RewrittenCommitMapPath -RepoRoot $RepoRoot))
}
# The clone's copy protects a public release if its uncommitted ledger entry is lost.
$localLedger = Read-LocalReleasedVersionLedger -RepoRoot $RepoRoot
foreach ($line in (Get-LocalLedgerLinesMissingFromWorkingLedger -Local $localLedger -Ledger $releasedLedger)) {
    Write-Host ("  本机已登记公开版本，但 scripts/released-versions.txt 中没有这一行，请把它加回清单并提交：{0}" -f $line) `
        -ForegroundColor Yellow
}
if (-not $reusedVersionRefusal) {
    $reusedVersionRefusal = Get-LedgerReuseRefusal -Version $Version -Ledger $localLedger `
        -HeadCommit $sourceStateBeforeVerify.Commit -Dirty ([bool]$sourceStateBeforeVerify.Dirty) `
        -Problem $sourceStateBeforeVerify.Problem `
        -Rewritten (Read-RewrittenCommitMap -Path (Get-RewrittenCommitMapPath -RepoRoot $RepoRoot))
}
if ($reusedVersionRefusal) {
    if (-not $AllowReusedVersion) {
        throw $reusedVersionRefusal
    }
    Write-Host ("  按 -AllowReusedVersion 继续：{0}" -f $reusedVersionRefusal) -ForegroundColor Yellow
}

$taggedPolicies = if ($SkipVerify) { $null } else {
    Read-TaggedUpdatePolicies -RepoRoot $RepoRoot -Ledger $releasedLedger -Version $Version
}
# BUILD-METADATA.json writes update_policy beside source_commit: a verified package takes the policy only
# as the commit read above holds it, never an untracked or edited copy (review 2026-12-14, item 17).
$policyRefusal = if ($SkipVerify) { $null } else {
    Get-UncommittedUpdatePolicyRefusal -RepoRoot $RepoRoot -Commit $sourceStateBeforeVerify.Commit
}
if ($policyRefusal) { throw $policyRefusal }
$previousPublished = $null
$updatePolicy = Read-ReleaseUpdatePolicy -Path (Join-Path $RepoRoot 'scripts/release-update-policy.txt') `
    -Version $Version -TaggedPolicies $taggedPolicies -SkipVerify:$SkipVerify -PreviousPublished ([ref]$previousPublished)
if ($reusedVersionRefusal -and $null -ne $updatePolicy -and $updatePolicy.security -ceq $Version) {
    throw "安全补发必须使用更高的 ALL SECURITY 正式版本，不允许通过 -AllowReusedVersion 重用 $Version。"
}
if ($previousPublished -and -not $SkipVerify -and -not $IsPrerelease) {
    $prior = Get-VersionTagState -RepoRoot $RepoRoot -Version $previousPublished
    if ($prior.Problem -or -not $prior.TagCommit) { throw "无法核对上一正式版 v$previousPublished 的源码提交。" }
    Assert-PublishedUpdateContinuity -Previous $previousPublished -Commit $prior.TagCommit `
        -Policy $updatePolicy -MetadataPath $PreviousUpdateMetadata
}

Invoke-WithPackageOutputLock -Directory $OutputRoot -Build {
    # The source the binaries are built from, read before verify.ps1 and build.ps1 run and required
    # unchanged where BUILD-METADATA.json records it (audit 2026-10-20, M-2): a checkout, stash or
    # commit by another session in between would otherwise leave a clean source_commit beside
    # binaries built from another tree.
    $verificationResult = $null

    # verify.ps1, build.ps1 and the scripts they run read their CMake directory from MR_BUILD_DIR:
    # point them at this run's $BuildDir, and give the caller's value back however the steps end.
    $callerBuildDir = [Environment]::GetEnvironmentVariable('MR_BUILD_DIR')
    $env:MR_BUILD_DIR = $BuildDir
    try {
        if (-not $SkipVerify) {
            Write-Head '预验证 / Preflight verify'
            # -Distribution: the whole chain (verify -> test -> build) builds and tests the
            # distribution flavour of the Desktop, which is the binary packaged below
            # (docs/build-and-package.md section 3.7).
            & $VerifyScript -Configuration $Configuration -Distribution -Result ([ref]$verificationResult)
            if ($LASTEXITCODE -ne 0) {
                exit $LASTEXITCODE
            }
        } else {
            Write-Head '预验证 / Preflight verify'
            Write-Host '按 -SkipVerify 跳过；该产物只适合本地快速联调。' -ForegroundColor Yellow
        }

        Write-Head '补构建 / Ensure build outputs'
        # Only verify.ps1 has already restored the solution for this run.
        & $BuildScript -Configuration $Configuration -NoRestore:(-not $SkipVerify) -Distribution
        if ($LASTEXITCODE -ne 0) {
            exit $LASTEXITCODE
        }
    } finally {
        # $null removes the variable again; [Environment]::SetEnvironmentVariable would get ''.
        $env:MR_BUILD_DIR = $callerBuildDir
    }

    Assert-File $DesktopExe '缺少 Desktop 可执行文件'
    Assert-DesktopExecutable $DesktopExe

    Write-Head '准备目录 / Prepare staging directories'
    # The same-version installer and its checksum are outputs of this run even when the installer
    # step will not run (-NoInstaller, or no ISCC here): left in place, an earlier run's setup.exe
    # would sit beside the new zip and pass for its installer.
    $releaseAssets = $StageDir + '-updates'
    Assert-ReplaceAllowed @($StageDir, $CollectorStage, $ZipPath, $ZipHashPath, $OcrZipPath, $OcrZipHashPath,
        $InstallerPath, $InstallerHashPath, $releaseAssets)
    if (Test-Path -LiteralPath $releaseAssets) {
        $old = Get-Item -LiteralPath $releaseAssets -Force
        if (-not $old.PSIsContainer -or ($old.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
            @(Get-ChildItem -LiteralPath $releaseAssets -Force | Where-Object {
                $_.PSIsContainer -or $_.Name -notin 'BUILD-METADATA.json', 'UPDATE-METADATA.json' -or
                ($_.Attributes -band [IO.FileAttributes]::ReparsePoint)
            }).Count) {
            throw "更新附件目录含其他内容，拒绝覆盖 $releaseAssets。"
        }
        Remove-IfExists $releaseAssets
    }
    Remove-IfExists $StageDir
    Remove-IfExists $CollectorStage
    foreach ($artifact in @($ZipPath, $ZipHashPath, $OcrZipPath, $OcrZipHashPath)) {
        if (-not (Test-Path -LiteralPath $artifact)) { continue }
        if (-not (Test-Path -LiteralPath $artifact -PathType Leaf)) { throw "拒绝用文件覆盖目录 $artifact。" }
        Remove-IfExists $artifact
    }
    Remove-IfExists $InstallerPath
    Remove-IfExists $InstallerHashPath
    New-Item -ItemType Directory -Path $StageDir | Out-Null
    New-Item -ItemType Directory -Path $CollectorStage | Out-Null

    Write-Head '发布 Collector / Publish Collector'
    # Self-contained: the installer promises no dependencies to install by hand, and the .NET
    # runtime is the only dependency this project may redistribute. Npcap is not (see the .iss).
    $publishSymbolOptions = @()
    if ($Configuration -eq 'Debug') {
        # Isolate this publish so the developer's normal Debug build keeps its portable PDB.
        $publishSymbolOptions = @('--artifacts-path', (Join-Path $BuildDir 'collector-publish-artifacts'),
            '-p:DebugType=embedded', "-p:PathMap=$RepoRoot=/_/")
    }
    & dotnet publish $CollectorProject @publishSymbolOptions `
        -c $Configuration `
        -r win-x64 `
        --self-contained true `
        -p:NuGetAudit=true `
        -p:NuGetAuditMode=all `
        -o $CollectorStage
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }

    Write-Head '组装发布目录 / Assemble staged layout'
    Copy-Item -Path (Join-Path $CollectorStage '*') -Destination $StageDir -Recurse -Force
    Copy-Item -LiteralPath $DesktopExe -Destination (Join-Path $StageDir 'MentorRecorder.Desktop.exe')
    # The manifest is inside the executable (Assert-DesktopExecutable). The side file Qt's CMake
    # used to generate beside it carried a placeholder identity; one left in an older build tree
    # is not shipped.
    if (Test-Path -LiteralPath $DesktopManifest) {
        Write-Host ("  不随包：构建目录中旧的外部清单 {0}" -f $DesktopManifest) -ForegroundColor Yellow
    }
    Copy-Item -LiteralPath (Join-Path $RepoRoot 'LICENSE') -Destination $StageDir
    foreach ($document in $PackagedRootDocs) {
        Copy-Item -LiteralPath (Join-Path $RepoRoot $document) -Destination $StageDir
    }
    Copy-Item -LiteralPath (Join-Path $RepoRoot 'THIRD_PARTY_NOTICES.md') -Destination $StageDir
    Copy-TrackedDocumentation -Repository $RepoRoot -Destination $StageDir -AllowManifestFallback:$AllowReusedVersion
    $qtGraphsContext = Get-QtGraphsContextFromBuild -BuildDirectory $BuildDir -RepoRoot $RepoRoot
    $qtPrivateRuntime = Read-QtPrivateRuntime -BuildDirectory $BuildDir

    # The development output carries synthetic profiles for replay tests. They must not reach the
    # live selector in an installed build, even though their fake game-build marker keeps them
    # fail-closed on real clients.
    $SyntheticProfiles = Join-Path $StageDir 'protocol-profiles\synthetic'
    Remove-IfExists $SyntheticProfiles

    @(
        '# Source Code Availability'
        ''
        'This package was produced from the MentorRecorder source tree.'
        'Complete corresponding source code for the packaged revision (see source_commit in'
        'BUILD-METADATA.json): https://github.com/Harendotes-Tang/MentorRouletteRecorder'
        'Licence: GPL-3.0-or-later (LICENSE); third-party notices: THIRD_PARTY_NOTICES.md.'
        # Only a Qt 6.11.2 build ships the patched QtGraphs; a Qt 6.12 build ships the SDK's own.
        if ($null -ne $qtGraphsContext) {
            'Project-specific QtGraphs corresponding source, patch and build recipe: docs/licenses/qtgraphs/README.md.'
        }
    ) | Set-Content -LiteralPath $SourceNotePath -Encoding utf8

    # A git that fails (not a repository, "dubious ownership", not installed) prints nothing, and
    # an empty `git status` must not pass for a clean tree: Get-SourceTreeState reports it as a
    # problem, which blocks the distribution claim below.
    $sourceState = Get-SourceTreeState -RepoRoot $RepoRoot
    if ($sourceStateBeforeVerify.Commit -ne $sourceState.Commit -or
        $sourceStateBeforeVerify.Dirty -ne $sourceState.Dirty -or
        [bool]$sourceStateBeforeVerify.Problem -ne [bool]$sourceState.Problem) {
        $describeSource = {
            param($state)
            if ($state.Problem) { return [string]$state.Problem }
            '提交 {0}（{1}）' -f $state.Commit, $(if ($state.Dirty) { '有未提交改动' } else { '工作区干净' })
        }
        throw ("源码在打包过程中发生了变化：验证与构建开始时为{0}，现在为{1}。产物中的程序无法确定来自哪一份源码；请在工作区不再变动时重新打包。" -f
            (& $describeSource $sourceStateBeforeVerify), (& $describeSource $sourceState))
    }

    Write-Head '读取构建自述 / Read build self-report'
    # Exit code 1 from --capture-doctor means this machine could not capture right now (no Npcap,
    # no game). That says nothing about the artifact and is accepted; only a crash or a non-JSON
    # answer is a failure.
    $stagedDoctor = Invoke-StagedCollectorJson -TargetDir $StageDir `
        -CollectorArgs @('--capture-doctor', '--json') -AllowedExitCodes @(0, 1) -Label 'staged-capture-doctor'
    $stagedProfiles = Invoke-StagedCollectorJson -TargetDir $StageDir `
        -CollectorArgs @('--list-profiles', '--json') -AllowedExitCodes @(0, 1) -Label 'staged-list-profiles'

    # @() so a single VERIFIED profile is still an array: Set-StrictMode Latest refuses
    # .Count on the bare string PowerShell would otherwise unwrap it to.
    $verifiedProfileIds = @(Get-PackagedVerifiedProfileIds $stagedProfiles)
    $packagedProfileStatus = Format-PackagedProfileStatus $verifiedProfileIds
    $liveCaptureStatus = [string]$stagedDoctor.live_capture_status

    # The status of the profile set in the source tree is declared in one place,
    # protocol-profiles/README.md, and read from there rather than repeated here.
    $ProfilesReadme = Join-Path $RepoRoot 'protocol-profiles\README.md'
    Assert-File $ProfilesReadme '缺少协议档案 README'
    $sourceProfileMatch = [regex]::Match(
        (Get-Content -LiteralPath $ProfilesReadme -Raw -Encoding UTF8),
        'PROTOCOL_PROFILE_STATUS\s*=\s*([A-Z0-9_]+)')
    if (-not $sourceProfileMatch.Success) {
        throw ("protocol-profiles/README.md 里找不到 PROTOCOL_PROFILE_STATUS = <状态>: {0}" -f $ProfilesReadme)
    }
    $sourceProfileStatus = $sourceProfileMatch.Groups[1].Value

    # public_distribution_ready is a claim about this artifact, so every blocker below must hold.
    # The first two are declarations, not findings: compile-time constants read back out of the
    # staged binary (see Invoke-StagedCollectorJson), recorded with a *_source field saying so and
    # kept only so a build whose declared status regressed cannot ship. The last three carry the
    # gate: whether the package carries a VERIFIED protocol profile, whether its source is a
    # clean commit that git can name, and whether verification was skipped.
    $distributionBlockers = @()
    if (-not $stagedDoctor.public_distribution_ready) {
        $distributionBlockers += '打包的 Collector 自述 public_distribution_ready=false（编译期常量）'
    }
    if ($liveCaptureStatus -ne 'VERIFIED_POP_TO_EXIT') {
        $distributionBlockers += ("live_capture_status={0}（编译期常量，应为 VERIFIED_POP_TO_EXIT）" -f $liveCaptureStatus)
    }
    if ($verifiedProfileIds.Count -eq 0) {
        $distributionBlockers += '包内没有任何 VERIFIED 协议档案'
    }
    if ($sourceState.Problem) {
        $distributionBlockers += ("无法确定源码提交与工作区状态：{0}" -f $sourceState.Problem)
    }
    elseif ($sourceState.Dirty) {
        $distributionBlockers += '源码工作区有未提交改动（source_worktree_dirty）'
    }
    if ($SkipVerify) {
        $distributionBlockers += '按 -SkipVerify 跳过了验证关卡'
    }
    elseif ($null -eq $verificationResult -or -not $verificationResult.Succeeded -or -not $verificationResult.Complete) {
        $distributionBlockers += '预验证只完成部分验证或未返回完整结果（verification_complete=false）'
    }
    if (-not $Verify) {
        # docs/release-checklist.md requires the unpack-and-run check of the archive (M-2).
        $distributionBlockers += '未按 -Verify 解包并运行产物（unpack_verified=false）'
    }
    if ($IsPrerelease) {
        # A beta is a test build by definition: the number says the work is not released yet,
        # so the artifact must never be offered as one. Packaging still succeeds - producing
        # the test build is the whole point - but the claim is false and says why.
        $distributionBlockers += ("版本 {0} 是先行版（测试包），按定义不作为正式发布分发" -f $Version)
    }
    $publicDistributionReady = $distributionBlockers.Count -eq 0

    Write-Host ("  live_capture_status              = {0}  (打包二进制中的编译期常量)" -f $liveCaptureStatus)
    Write-Host ("  packaged_verified_profile_status = {0}  (由包内档案实际得出)" -f $packagedProfileStatus)
    Write-Host ("  public_distribution_ready        = {0}" -f $publicDistributionReady)
    foreach ($blocker in $distributionBlockers) {
        Write-Host ("    - {0}" -f $blocker) -ForegroundColor Yellow
    }

    Write-Head '部署 Qt 运行时 / Deploy Qt runtime'
    # The MinGW SDK supplies release Qt DLLs even for a Debug build of our application.
    # Let windeployqt inspect the imports of the staged executable.
    # No DXC (dxcompiler.dll, dxil.dll): Qt Quick renders with Direct3D 11 here, as the packages
    # built with Qt 6.11.2 did without it. The Qt 6.12 MinGW SDK has Direct3D 12 support, so
    # windeployqt would otherwise copy the first DXC it finds on PATH or in a Windows SDK,
    # whichever program that copy belongs to.
    $qtDeploymentArguments = @('--no-system-dxc-compiler')
    # --no-ffmpeg / --exclude-plugins: online speech only plays WAV files, which the Windows
    # multimedia backend handles; see $ForbiddenMediaPatterns.
    & $Windeployqt `
        --compiler-runtime `
        --no-translations `
        --no-ffmpeg `
        --exclude-plugins ffmpegmediaplugin `
        @qtDeploymentArguments `
        --qmldir $QmlSourceDir `
        (Join-Path $StageDir 'MentorRecorder.Desktop.exe')
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }

    # Private Qt layouts require the exact DLL bytes recorded when configuring the build.
    Assert-QtPrivateRuntime -Manifest $qtPrivateRuntime -Directory $StageDir
    # windeployqt copies the SDK's original DLL; restore and verify the reviewed patch afterwards.
    if ($null -ne $qtGraphsContext) {
        Install-QtGraphsRuntime -Context $qtGraphsContext -DestinationDirectory $StageDir | Out-Null
    }

    Add-MinGwRuntime $StageDir
    Add-OffscreenPlatformPlugin $StageDir
    Add-QtGraphs2DModule $StageDir $qtPrivateRuntime.qt_version
    if ($Configuration -eq 'Release') { Remove-UnusedQuickStyles $StageDir }

    function Test-UnpackedPackage {
        Write-Head '解包验证 / Unpack and run'

        # This step uses nothing from the workspace: the archive is expanded elsewhere and both
        # executables are run from there, so a runtime dependency that is only satisfied by a
        # stray PATH entry or a file left in the build tree fails here, not on a user's machine.
        $verifyRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("mr-pkg-verify-{0}" -f ([guid]::NewGuid().ToString('N')))
        try {
            New-Item -ItemType Directory -Path $verifyRoot -Force | Out-Null
            Expand-Archive -LiteralPath $ZipPath -DestinationPath $verifyRoot -Force

            $unpacked = Join-Path $verifyRoot (Split-Path -Leaf $StageDir)
            Assert-File $unpacked '解包后找不到发布目录'
            Write-Host ("  解包目录: {0}" -f $unpacked)

            # The unpacked tree must satisfy the same content rules as the staging tree; a zip
            # that silently dropped or added a file is a broken artifact.
            Assert-NoForbiddenPayload $unpacked
            Assert-NoLocalPathLeak $unpacked
            Assert-MultimediaLayout $unpacked
            Assert-QtPrivateRuntime -Manifest $qtPrivateRuntime -Directory $unpacked
            if ($null -ne $qtGraphsContext) {
                Assert-InstalledQtGraphsRuntime -DestinationDirectory $unpacked -Context $qtGraphsContext | Out-Null
            }
            Assert-RequiredContent $unpacked
            Assert-StagedVersion $unpacked
            Assert-ReleasedChangelogSectionsUnchanged

            $collector = Join-Path $unpacked 'MentorRecorder.Collector.exe'
            $desktop = Join-Path $unpacked 'MentorRecorder.Desktop.exe'
            Assert-File $collector '解包目录缺少 Collector'
            Assert-File $desktop '解包目录缺少 Desktop'
            Assert-DesktopExecutable $desktop

            # Keep the base app's search paths free of OCR even during its smoke tests.
            $component = Join-Path $verifyRoot 'component'
            Expand-Archive -LiteralPath $OcrZipPath -DestinationPath $component
            Assert-File (Join-Path $component 'ocr/OCR-DEPENDENCIES.json') '组件包缺少 OCR 依赖清单'
            Assert-NoForbiddenPayload $component
            Assert-NoLocalPathLeak $component
            Test-OcrRuntime -RuntimeDirectory (Join-Path $component 'ocr') -RepoRoot $RepoRoot | Out-Null

            function Invoke-Unpacked([string]$Exe, [string[]]$PackageArgs, [int[]]$AllowedExitCodes, [string]$Label,
                                     [switch]$Offscreen) {
                $startInfo = New-IsolatedPackageStartInfo -Executable $Exe -Arguments $PackageArgs `
                    -WorkingDirectory $unpacked -Offscreen:$Offscreen
                # Kill switches for the unpacked runs (docs/privacy-boundary.md sections 8.2, 8.3, 8.4, 8.7).
                $startInfo.get_EnvironmentVariables()['MR_DISABLE_SHARED_FETCH'] = '1'
                $startInfo.get_EnvironmentVariables()['MR_DISABLE_ONLINE_SPEECH'] = '1'
                $startInfo.get_EnvironmentVariables()['MR_DISABLE_UPDATE_CHECK'] = '1'
                $startInfo.get_EnvironmentVariables()['MR_DISABLE_DUTY_COMMUNITY'] = '1'
                $startInfo.get_EnvironmentVariables()['MR_DISABLE_MENTOR_POOL'] = '1'
                $result = Invoke-PackageVerificationProcess -StartInfo $startInfo -TimeoutSeconds 60
                $processExit = $result.ExitCode
                $stdout = $result.Stdout
                $stderr = $result.Stderr

                if ($result.TimedOut) {
                    throw ("{0} 解包验证超过 60 秒，输出摘要如下。`n{1}`n{2}" -f $Label,
                        (Format-ProcessOutputExcerpt $stdout), (Format-ProcessOutputExcerpt $stderr))
                }

                if ($AllowedExitCodes -notcontains $processExit) {
                    throw ("{0} 退出码 {1}（允许 {2}），输出摘要如下。`n{3}`n{4}" -f
                        $Label, $processExit, ($AllowedExitCodes -join ','), (Format-ProcessOutputExcerpt $stdout),
                        (Format-ProcessOutputExcerpt $stderr))
                }

                Write-Host ("  [ok] {0} (exit {1})" -f $Label, $processExit) -ForegroundColor Green
                return $stdout
            }

            Invoke-Unpacked $collector @('--ocr-component', 'verify-legacy', (Join-Path $component 'ocr')) `
                @(0) 'collector-ocr-inventory' | Out-Null

            # Not $version: PowerShell variables are case-insensitive and $Version (from
            # Directory.Build.props) is still needed by the installer step below.
            $versionBanner = Invoke-Unpacked $collector @('--version') @(0) 'collector-version'
            $bannerMatch = [regex]::Match($versionBanner.Trim(),
                '^MentorRecorder\.Collector (\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?) \(ipc v\d+\)$')
            if (-not $bannerMatch.Success -or $bannerMatch.Groups[1].Value -ne $Version) {
                throw ("--version 横幅与 Directory.Build.props 的 {0} 不一致: {1}" -f $Version, $versionBanner.Trim())
            }
            Write-Host ("       {0}" -f $versionBanner.Trim())

            # The assertion is independent of the machine it runs on.
            #
            # --capture-doctor exits 0 when this machine could capture right now and 1 when it
            # could not (no Npcap, no game client, no suitable adapter). Both are accepted; only
            # a crash or a non-JSON answer is a failure. The three boundary tokens asserted below
            # are compile-time constants in src/Collector/Capture/CaptureDiagnostics.cs
            # (LiveCaptureStatus, MonitorType, InjectedHookEnabled), describing what the build is
            # allowed to do rather than what the machine has installed, so a CI runner without
            # Npcap must produce the same three values as a developer machine.
            $doctor = Invoke-Unpacked $collector @('--capture-doctor', '--json') @(0, 1) 'collector-doctor'
            $report = $doctor | ConvertFrom-Json
            if ($report.live_capture_status -ne 'VERIFIED_POP_TO_EXIT') {
                throw ("--capture-doctor 报告 live_capture_status = {0}，应为 VERIFIED_POP_TO_EXIT。" -f $report.live_capture_status)
            }
            if ($report.boundary.injected_hook_enabled) {
                throw '--capture-doctor 报告注入式钩子已启用；这是硬边界违规。'
            }
            if ($report.boundary.monitor_type -ne 'WinPCap') {
                throw ("--capture-doctor 报告 monitor_type = {0}，应为 WinPCap。" -f $report.boundary.monitor_type)
            }
            Write-Host ("       live_capture_status={0} monitor_type={1} injected_hook={2}" -f
                $report.live_capture_status, $report.boundary.monitor_type, $report.boundary.injected_hook_enabled)

            # BUILD-METADATA.json is what a downloader reads to tell a release from a local
            # experiment. Its status fields are checked against the unpacked build's own answers
            # and the distribution claim against its preconditions.
            #
            # The live_capture_status comparison proves only that the metadata and the packaged
            # binary came from the same build: both sides are the same compile-time constant. The
            # comparisons that can actually disagree are the profile status (read from the
            # packaged files) and the worktree state.
            $metadata = (Get-Content -LiteralPath (Join-Path $unpacked 'BUILD-METADATA.json') -Raw -Encoding UTF8) |
                ConvertFrom-Json
            $unpackedProfiles = Invoke-StagedCollectorJson -TargetDir $unpacked `
                -CollectorArgs @('--list-profiles', '--json') -AllowedExitCodes @(0, 1) -Label 'unpacked-list-profiles'
            $unpackedVerifiedIds = @(Get-PackagedVerifiedProfileIds $unpackedProfiles)
            $unpackedProfileStatus = Format-PackagedProfileStatus $unpackedVerifiedIds

            if ($metadata.live_capture_status -ne $report.live_capture_status) {
                throw ("BUILD-METADATA.json 的 live_capture_status = {0}，但解包后的 Collector 报告 {1}。" -f
                    $metadata.live_capture_status, $report.live_capture_status)
            }
            if ($metadata.packaged_verified_profile_status -ne $unpackedProfileStatus) {
                throw ("BUILD-METADATA.json 的 packaged_verified_profile_status = {0}，但包内实际是 {1}。" -f
                    $metadata.packaged_verified_profile_status, $unpackedProfileStatus)
            }

            if ($metadata.public_distribution_ready) {
                $verifyBlockers = @()
                if ($metadata.source_worktree_dirty) {
                    $verifyBlockers += '源码工作区有未提交改动：产物无法与任何提交对应'
                }
                if (-not $metadata.source_commit) {
                    $verifyBlockers += 'BUILD-METADATA.json 没有记录 source_commit：产物无法与任何提交对应'
                }
                # The same reading as at packaging time: a git that fails is not a clean tree.
                $verifySourceState = Get-SourceTreeState -RepoRoot $RepoRoot
                if ($verifySourceState.Problem) {
                    $verifyBlockers += ("无法确定源码工作区状态：{0}" -f $verifySourceState.Problem)
                }
                elseif ($verifySourceState.Dirty) {
                    $verifyBlockers += '打包后源码工作区又出现了未提交改动'
                }
                if ($unpackedVerifiedIds.Count -eq 0) {
                    $verifyBlockers += '包内没有任何 VERIFIED 协议档案'
                }
                if ($report.live_capture_status -ne 'VERIFIED_POP_TO_EXIT') {
                    $verifyBlockers += ("live_capture_status = {0}" -f $report.live_capture_status)
                }
                if ($verifyBlockers.Count -gt 0) {
                    throw ("BUILD-METADATA.json 声称 public_distribution_ready = true，但:`n{0}" -f
                        (($verifyBlockers | ForEach-Object { '  - ' + $_ }) -join [Environment]::NewLine))
                }
            }
            Write-Host ("  [ok] BUILD-METADATA.json 与包内实际一致（{0}，public_distribution_ready={1}）。" -f
                $unpackedProfileStatus, $metadata.public_distribution_ready) -ForegroundColor Green

            # The Desktop needs the whole Qt runtime, the QML modules and the offscreen platform
            # plugin; rendering a screenshot exercises all three.
            $shot = Join-Path $verifyRoot 'unpacked-smoke.png'
            Invoke-Unpacked $desktop @('--screenshot', $shot, '--page', '1', '--theme', 'dark',
                '--screenshot-delay', '400') @(0) 'desktop-screenshot' -Offscreen | Out-Null

            Assert-File $shot '解包后的 Desktop 没有产出截图'
            $shotBytes = (Get-Item -LiteralPath $shot).Length
            if ($shotBytes -lt 4096) {
                throw ("截图只有 {0} 字节，看起来不是一张真的界面。" -f $shotBytes)
            }
            Write-Host ("  [ok] 截图 {0} 字节" -f $shotBytes) -ForegroundColor Green

            # Online speech plays through QSoundEffect and the only multimedia backend in the
            # package. Exit 6 means this machine has no audio output device, which says nothing
            # about the artifact; anything else but 0 is a missing or broken runtime.
            $silentWave = Join-Path $verifyRoot 'speech-selftest.wav'
            New-SilentWave $silentWave
            $selftest = Invoke-Unpacked $desktop @('--speech-selftest', $silentWave) @(0, 6) 'desktop-speech-selftest'
            Write-Host ("       {0}" -f (($selftest -split "`r?`n" | Where-Object { $_ }) -join ' | '))

            # Nothing the run just did may have written a database or a log into the artifact.
            Assert-NoForbiddenPayload $unpacked
            Write-Host '  解包验证通过：运行时依赖完整。' -ForegroundColor Green
        }
        finally {
            Remove-Item -LiteralPath $verifyRoot -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    function Write-BuildMetadata {
        $buildMetadata = [ordered]@{
            product = 'MentorRecorder'
            version = $Version
            # True when `version` carries a prerelease suffix (1.4.0-beta.1): a test build, never
            # published as "latest". A reader that cannot parse the suffix can read this instead.
            prerelease = $IsPrerelease
            configuration = $Configuration
            runtime = 'win-x64'
            ocr_component = Split-Path -Leaf $OcrZipPath
            framework_dependent = $false
            # Both null when git could not answer; public_distribution_blockers then says why.
            source_commit = $sourceState.Commit
            source_worktree_dirty = $sourceState.Dirty
            live_capture_status = $liveCaptureStatus
            # Where each status came from, so a reader never has to guess whether a field is a
            # finding or a declaration: live_capture_status is a constant, not evidence that this
            # build was run against live game traffic.
            live_capture_status_source = 'CaptureDiagnostics constant in the staged binary'
            source_protocol_profile_status = $sourceProfileStatus
            packaged_verified_profile_status = $packagedProfileStatus
            packaged_verified_profile_status_source = 'staged --list-profiles over the packaged profile files'
            # Whether this run unpacks the archive and runs both executables from it (-Verify). That
            # replay and every intervening check share the failure cleanup below.
            unpack_verified = [bool]$Verify
            unpack_verified_source = 'package.ps1 -Verify; the unpack-and-run check follows this file and fails the run when it fails'
            public_distribution_ready = $publicDistributionReady
            public_distribution_ready_source = 'staged CaptureDiagnostics constant, packaged profiles, git worktree state, -SkipVerify and -Verify'
            public_distribution_blockers = @($distributionBlockers)
            qtgraphs_runtime = $(if ($null -ne $qtGraphsContext) { Assert-QtGraphsCachedRuntime -Context $qtGraphsContext } else { $null })
            qt_private_runtime = $qtPrivateRuntime
            produced_at_utc = [DateTimeOffset]::UtcNow.ToString('O')
        }
        if ($null -ne $updatePolicy) { $buildMetadata.update_policy = $updatePolicy }
        $buildMetadata | ConvertTo-Json | Set-Content -LiteralPath $BuildMetadataPath -Encoding utf8
    }

    try {
        Write-BuildMetadata
        Write-Head '禁止内容核对 / Forbidden content assertions'
        Assert-NoForbiddenPayload $StageDir
        Assert-NoLocalPathLeak $StageDir
        Assert-MultimediaLayout $StageDir

        Write-Head '生成校验和 / Generate checksums'
        $hashLines = @(Get-StageChecksumLines $StageDir)
        $hashLines | Set-Content -LiteralPath $HashPath -Encoding utf8

        # Runs here, not with the forbidden-content check: SHA256SUMS.txt is one of the files it
        # requires and the line above is what creates it.
        Write-Head '必需内容核对 / Required content assertions'
        Assert-RequiredContent $StageDir

        Write-Head '版本一致性核对 / Version consistency assertions'
        Assert-StagedVersion $StageDir
        Assert-ReleasedChangelogSectionsUnchanged

        Write-Head '升级残留核对 / Upgrade leftover assertions'
        Assert-InstallDeleteCoverage $StageDir

        Write-Head '压缩 / Zip artifact'
        Compress-Archive -LiteralPath $StageDir -DestinationPath $ZipPath -CompressionLevel Optimal
        Get-ArtifactChecksumLine $ZipPath | Set-Content -LiteralPath $ZipHashPath -Encoding ascii

        Write-Head '打包独立 OCR 组件 / Zip OCR component'
        New-OcrComponentArchive $OcrZipPath
        Get-ArtifactChecksumLine $OcrZipPath | Set-Content -LiteralPath $OcrZipHashPath -Encoding ascii

        if ($Verify) { Test-UnpackedPackage }
    }
    catch {
        # Keep the staged binaries for diagnosis. The metadata, manifests and any partial archive
        # from this attempt cannot be distributed until the archive checks finish.
        $packageFailure = $_
        $removed = @()
        $notRemoved = @()
        foreach ($claimant in @($ZipPath, $ZipHashPath, $OcrZipPath, $OcrZipHashPath, $BuildMetadataPath, $HashPath)) {
            if (-not (Test-Path -LiteralPath $claimant)) { continue }
            Remove-Item -LiteralPath $claimant -Force -ErrorAction SilentlyContinue
            if (Test-Path -LiteralPath $claimant) { $notRemoved += $claimant } else { $removed += $claimant }
        }
        $lines = @($packageFailure.Exception.Message)
        if ($removed.Count -gt 0) {
            $lines += ('打包未完成，已清除本次写出的元数据、压缩包或校验文件：{0}' -f ($removed -join ', '))
        }
        if ($notRemoved.Count -gt 0) {
            $lines += ('以下产物未能删除，请手动删除，不要分发：{0}' -f ($notRemoved -join ', '))
        }
        throw ($lines -join [Environment]::NewLine)
    }

    if (-not $NoInstaller) {
        Write-Head '安装器 / Installer'
        if (-not $Iscc) {
            Write-Host '  未找到 Inno Setup 6（ISCC.exe），跳过安装器。安装: winget install JRSoftware.InnoSetup' -ForegroundColor Yellow
        } else {
            Assert-File $InstallerScript '缺少安装器脚本'
            if (Test-Path -LiteralPath $InstallerPath) { Remove-IfExists $InstallerPath }
            # Two defines, because the two cannot be the same on a prerelease: AppVersion is what
            # the user sees in "Apps & features" and in the wizard, AppVersionNumeric is the
            # setup executable's own VERSIONINFO resource, which only holds numbers.
            $isccArgs = @('/Q', ("/DAppVersion={0}" -f $Version), ("/DAppVersionNumeric={0}" -f $VersionNumeric),
                ("/DStageDir={0}" -f $StageDir), ("/DOutputDir={0}" -f $OutputRoot), $InstallerScript)
            Assert-StageMatchesChecksums $StageDir
            Write-Host ("  ISCC {0}" -f ($isccArgs -join ' '))
            & $Iscc @isccArgs
            if ($LASTEXITCODE -ne 0) {
                exit $LASTEXITCODE
            }
            Assert-File $InstallerPath '安装器未生成'
            Get-ArtifactChecksumLine $InstallerPath | Set-Content -LiteralPath $InstallerHashPath -Encoding ascii
            Write-Host ("  安装器: {0} ({1:N0} 字节)" -f $InstallerPath, (Get-Item -LiteralPath $InstallerPath).Length) -ForegroundColor Green
        }
    }

    Write-Head '候选构建 / Release candidate'
    $ledgerLine = Format-ReleasedVersionLedgerLine -Version $Version -Commit $sourceState.Commit `
        -Dirty ([bool]$sourceState.Dirty)
    Write-Host "  $ledgerLine"
    Write-Host '  打包和私发不占用版本号。私发包与后续公开版同号时，需要手动重装。'
    if ($SkipVerify -or $sourceState.Dirty -or $sourceState.Problem) {
        Write-Host '  未完整验证或来源不确定，请勿公开发布此包。' -ForegroundColor Red
    } else {
        Write-Host '  公开发布后，按发布检查清单 §9.3 导出记录，运行 scripts/record-published-version.ps1 -ReleaseJson <记录文件> 并提交版本清单。'
    }

    Write-Host ''
    if ($publicDistributionReady -and -not $IsPrerelease) {
        Write-ReleaseUpdateAssets -BuildMetadataPath $BuildMetadataPath -Directory $releaseAssets
        Write-Host ("发布页须同时上传此目录内的两份更新清单：{0}" -f $releaseAssets) -ForegroundColor Green
    }
    Write-Host ("发布目录: {0}" -f $StageDir) -ForegroundColor Green
    Write-Host ("ZIP: {0}" -f $ZipPath) -ForegroundColor Green
    Write-Host ("ZIP SHA256: {0}" -f $ZipHashPath) -ForegroundColor Green
    Write-Host ("独立 OCR 组件: {0}" -f $OcrZipPath) -ForegroundColor Green
    Write-Host ("OCR ZIP SHA256: {0}" -f $OcrZipHashPath) -ForegroundColor Green
    if ($Iscc -and -not $NoInstaller) { Write-Host ("安装器: {0}" -f $InstallerPath) -ForegroundColor Green }
    Write-Host ("VERSION                   = {0}{1}" -f
        $Version, $(if ($IsPrerelease) { '  (先行版 / prerelease)' } else { '' })) -ForegroundColor Green
    Write-Host ("PUBLIC_DISTRIBUTION_READY = {0}" -f $publicDistributionReady.ToString().ToLowerInvariant()) `
        -ForegroundColor $(if ($publicDistributionReady) { 'Green' } else { 'Yellow' })
    # Repeated at the end, not only where it was computed: this is the line a maintainer reads
    # after a long packaging run, and "false" without its reason invites guessing.
    foreach ($blocker in $distributionBlockers) {
        Write-Host ("    - {0}" -f $blocker) -ForegroundColor Yellow
    }
    Write-Host ("LIVE_CAPTURE_STATUS       = {0}" -f $liveCaptureStatus) -ForegroundColor Green
    Write-Host ("PACKAGED_PROFILE_STATUS   = {0}" -f $packagedProfileStatus) -ForegroundColor Green
}

exit 0

#Requires -Version 7.0
# PowerShell 7, unlike build.ps1 / test.ps1: ProcessStartInfo.ArgumentList is needed to start
# the tools without a shell re-quoting the arguments. CI already runs every script with pwsh.
<#
.SYNOPSIS
    桌面端 C++ 静态分析 / Static analysis of the Qt/C++ Desktop tree.

.DESCRIPTION
    对 src/Desktop/cpp 与 tests/Desktop.Tests 的每个编译单元运行 clang-tidy、Clazy 与 cppcheck，
    把原始输出写到 artifacts/static-analysis/，并在控制台按检查项汇总。

    输入是 build/compile_commands.json（由 scripts/build.ps1 的 CMake configure 生成），
    因此运行前必须先构建一次；MR_BUILD_DIR 与 build.ps1 含义相同。

    默认阻塞 clang-tidy 和 Clazy 的编译错误、clang-analyzer-* 告警、cppcheck 的
    error 级结果。风格类告警（bugprone-narrowing-conversions、performance-* 等）会列出
    但不改变退出码；-Strict 让任何未被抑制的告警都算失败。

    脚本代为绕开的工具限制：
      * compile_commands.json 来自 MinGW g++，clang-tidy 的标准库自动发现随版本不同；
        因此从真实 GCC 探测目标和系统头路径，保留 libstdc++ 及 Clang 自带的内建头。
      * cppcheck 用 ANSI 文件 API，带非 ASCII 字符的绝对路径会打不开；因此一律以仓库根
        为工作目录传相对路径，并把编译宏写进一个强制包含的头文件而不是命令行。
      * cppcheck 不解析 Qt 头文件（太慢，且 --library=qt 已描述其语义），Q_OS_WIN 一类
        由 Qt 头文件推导的宏要显式给出，否则 #ifdef Q_OS_WIN 分支会被当作不存在。
        --library=qt 没写或写错的 Qt 宏（QtTest 的检查与等待、Q_DISABLE_COPY_MOVE 等）按 Qt
        头文件的写法补进同一个强制包含头；AUTOMOC 的 .moc 不在包含路径上，否则其 #error 会让
        整个编译单元不被分析。

.PARAMETER Tool
    all（默认）、clang-tidy、clazy 或 cppcheck。

.PARAMETER Path
    只分析仓库相对路径包含这些片段的文件（不区分大小写），例如 -Path IpcFraming。

.PARAMETER Strict
    任何未被抑制的告警都令退出码非零。

.EXAMPLE
    pwsh -File scripts/static-analysis.ps1
    pwsh -File scripts/static-analysis.ps1 -Tool cppcheck
    pwsh -File scripts/static-analysis.ps1 -Path IpcFraming,IpcClient -Strict
#>
[CmdletBinding()]
param(
    [ValidateSet('all', 'clang-tidy', 'clazy', 'cppcheck')]
    [string]$Tool = 'all',

    [string[]]$Path,

    [ValidateRange(1, 64)]
    [int]$Jobs = [Math]::Max(1, [Environment]::ProcessorCount),

    [string]$OutputDir = ('artifacts/static-analysis/run-' + [guid]::NewGuid().ToString('N')),

    [ValidateRange(1, 7200)]
    [int]$ToolTimeoutSeconds = 600,

    [switch]$Strict
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

try { [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false } catch { }

$RepoRoot = Split-Path -Parent $PSScriptRoot
$Utf8NoBom = New-Object System.Text.UTF8Encoding $false
. (Join-Path $PSScriptRoot 'package-runtime.ps1')

# ---------------------------------------------------------------- locations --
function Resolve-RepoPath([string]$Configured, [string]$Default) {
    $value = if ([string]::IsNullOrWhiteSpace($Configured)) { $Default } else { $Configured }
    if ([System.IO.Path]::IsPathRooted($value)) { return [System.IO.Path]::GetFullPath($value) }
    return [System.IO.Path]::GetFullPath((Join-Path $RepoRoot $value))
}

# Same override as build.ps1 / test.ps1: the analysis reads whatever that build configured.
$BuildDir = Resolve-RepoPath ([Environment]::GetEnvironmentVariable('MR_BUILD_DIR')) 'build'
$CompileDb = Join-Path $BuildDir 'compile_commands.json'
$OutputRoot = Resolve-RepoPath $OutputDir $OutputDir

# Toolchain locations follow the build.ps1 convention: the literal is the example default
# for the documented machine, the MR_* variable is the supported override. No user-profile
# path may ever appear here (this file is public).
function Get-ToolchainPath([string]$Variable, [string]$ExampleDefault) {
    $configured = [Environment]::GetEnvironmentVariable($Variable)
    if ([string]::IsNullOrWhiteSpace($configured)) { return $ExampleDefault }
    return $configured.Replace('\', '/')
}
$ClangTidyExe = Get-ToolchainPath 'MR_CLANG_TIDY_EXE' 'D:/APPS/Qt/Tools/QtCreator/bin/clang/bin/clang-tidy.exe'
$ClazyExe     = Get-ToolchainPath 'MR_CLAZY_EXE' 'D:/APPS/Qt/Tools/QtCreator/bin/clang/bin/clazy-standalone.exe'
$CppcheckExe  = Get-ToolchainPath 'MR_CPPCHECK_EXE'   'C:/Program Files/Cppcheck/cppcheck.exe'
# The cppcheck release CI installs and checks (.github/workflows/ci.yml). Another release runs other
# checks, so a local pass with it would not say what CI finds.
$PinnedCppcheckVersion = '2.21.0'

# Why `cppcheck --version` printed something other than the pinned release; $null when it is that one.
function Get-CppcheckVersionProblem([string]$VersionOutput, [string]$Pinned) {
    $reported = $VersionOutput.Trim()
    if ($reported -ceq ('Cppcheck ' + $Pinned)) { return $null }
    if (-not $reported) { $reported = '（无输出 / no output）' }
    return ("cppcheck 版本为 {0}，门禁固定为 {1}（与 CI 相同）；安装该版本或用 MR_CPPCHECK_EXE 指向它" -f $reported, $Pinned)
}

function Write-Head([string]$Text) {
    Write-Host ''
    Write-Host "== $Text" -ForegroundColor Cyan
}

# Repository-relative form of a path, or $null when it lies outside the repository. Every
# tool is started with the repository root as working directory, so a path that is not
# rooted is already relative to it.
function Convert-ToRepoRelative([string]$FullPath) {
    $normalizedRoot = $RepoRoot.Replace('\', '/').TrimEnd('/') + '/'
    $normalized = $FullPath.Replace('\', '/')
    if (-not [System.IO.Path]::IsPathRooted($normalized)) { return $normalized }
    if ($normalized.StartsWith($normalizedRoot, [StringComparison]::OrdinalIgnoreCase)) {
        return $normalized.Substring($normalizedRoot.Length)
    }
    return $null
}

# ----------------------------------------------------- compile_commands.json --
if (-not (Test-Path -LiteralPath $CompileDb)) {
    throw ("找不到 {0}。先运行 pwsh -File scripts/build.ps1（或设置 MR_BUILD_DIR 指向已 configure 的目录）。" -f $CompileDb)
}

# Splits one compile command the way the shell would: whitespace separates arguments unless
# inside double quotes, and a backslash-escaped quote is a literal quote (that is how CMake
# writes -DMR_APP_VERSION=\"0.9.0\").
function Split-CommandLine([string]$Command) {
    $arguments = New-Object System.Collections.Generic.List[string]
    $current = New-Object System.Text.StringBuilder
    $inQuotes = $false
    $pending = $false
    for ($i = 0; $i -lt $Command.Length; $i++) {
        $c = $Command[$i]
        if ($c -eq '\' -and $i + 1 -lt $Command.Length -and $Command[$i + 1] -eq '"') {
            [void]$current.Append('"'); $pending = $true; $i++; continue
        }
        if ($c -eq '"') { $inQuotes = -not $inQuotes; $pending = $true; continue }
        if (-not $inQuotes -and [char]::IsWhiteSpace($c)) {
            if ($pending) { $arguments.Add($current.ToString()); [void]$current.Clear(); $pending = $false }
            continue
        }
        [void]$current.Append($c); $pending = $true
    }
    if ($pending) { $arguments.Add($current.ToString()) }
    return $arguments
}

$entries = Get-Content -LiteralPath $CompileDb -Raw -Encoding UTF8 | ConvertFrom-Json
$units = @()
foreach ($entry in $entries) {
    $relative = Convert-ToRepoRelative $entry.file
    if (-not $relative) { continue }
    # Production sources and test suites are both grouped in folders, so both are selected recursively.
    if ($relative -notmatch '^(src/Desktop/cpp|tests/Desktop\.Tests)/(?:[^/]+/)*[^/]+\.cpp$') { continue }
    if ($Path) {
        $wanted = $false
        foreach ($fragment in $Path) {
            if ($relative.IndexOf($fragment, [StringComparison]::OrdinalIgnoreCase) -ge 0) { $wanted = $true }
        }
        if (-not $wanted) { continue }
    }
    $commandArguments = if ($entry.PSObject.Properties.Name -contains 'arguments') {
        @($entry.arguments)
    } else {
        @(Split-CommandLine $entry.command)
    }
    $units += [pscustomobject]@{
        Relative  = $relative
        Arguments = $commandArguments
        Directory = $entry.directory
    }
}
if ($units.Count -eq 0) {
    throw ("compile_commands.json 里没有匹配的桌面端编译单元（-Path {0}）。" -f ($Path -join ','))
}

# For messages: the repository-relative path when there is one, the absolute path otherwise.
function Format-PathLabel([string]$FullPath) {
    $relative = Convert-ToRepoRelative $FullPath
    if ($relative) { return $relative }
    return $FullPath
}

New-Item -ItemType Directory -Force -Path $OutputRoot | Out-Null
$outputLabel = Format-PathLabel $OutputRoot
Write-Head ("静态分析 / static analysis: {0} 个编译单元, {1} 并发, 输出 {2}" -f $units.Count, $Jobs, $outputLabel)

# Findings from every tool land here in one shape so the summary and the exit code are
# computed once.
$findings = New-Object System.Collections.Generic.List[object]
function Add-Finding([string]$ToolName, [string]$File, [int]$Line, [string]$Severity, [string]$Check, [string]$Message, [bool]$Hard, [bool]$ThirdParty) {
    $findings.Add([pscustomobject]@{
        Tool = $ToolName; File = $File; Line = $Line; Severity = $Severity
        Check = $Check; Message = $Message; Hard = $Hard; ThirdParty = $ThirdParty
    })
}
$toolFailures = @()

# Runs one external program with the repository root as working directory and UTF-8 output,
# without going through a shell (so a non-ASCII repository path never gets re-encoded).
function Start-Tool([string]$Exe, [string[]]$ArgumentList, [string]$StdoutPath,
                    [string]$WorkingDirectory = $RepoRoot, [switch]$CompilerProbe) {
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $Exe
    $info.WorkingDirectory = $WorkingDirectory
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = $Utf8NoBom
    $info.StandardErrorEncoding = $Utf8NoBom
    if ($CompilerProbe) { $info.Environment['LC_ALL'] = 'C' }
    foreach ($argument in $ArgumentList) { [void]$info.ArgumentList.Add($argument) }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $operation = Start-PackageVerificationProcess -StartInfo $info -TimeoutSeconds $ToolTimeoutSeconds
    return [pscustomobject]@{
        Job = $operation; Executable = $Exe; Stdout = ''; Stderr = ''; StdoutPath = $StdoutPath
        Clock = $clock; TimedOut = $false
    }
}

function Wait-Tool($Handle) {
    try {
        $result = $Handle.Job.Wait()
        $Handle.TimedOut = $result.TimedOut
        $Handle.Stdout = $result.Stdout
        $Handle.Stderr = $result.Stderr
        if ($result.OutputTruncated) {
            # Exit code 125 alone would not say why: the console and the .err log name the limit.
            $limit = Get-PackageOutputLimitMessage -Executable $Handle.Executable
            Write-Host ('  ' + $limit) -ForegroundColor Red
            $Handle.Stderr = $Handle.Stderr + "`n" + $limit
        }
        [System.IO.File]::WriteAllText($Handle.StdoutPath, $Handle.Stdout, $Utf8NoBom)
        [System.IO.File]::WriteAllText(($Handle.StdoutPath -replace '\.log$', '.err'), $Handle.Stderr, $Utf8NoBom)
        if ($Handle.TimedOut) { return 124 }
        return $result.ExitCode
    }
    finally {
        $Handle.Job.Dispose()
    }
}

function Invoke-CompilerProbe([string]$Compiler, [string[]]$Arguments, [string]$Directory, [string]$LogPath) {
    # The shared job gives the child NUL as stdin (EOF), including for GCC's trailing '-'.
    # It also owns cc1plus descendants and applies the same timeout/cleanup as analyzers.
    $handle = Start-Tool $Compiler $Arguments $LogPath -WorkingDirectory $Directory -CompilerProbe
    $exitCode = Wait-Tool $handle
    if ($exitCode -ne 0) {
        throw ("GCC probe failed (exit {0}): {1}; see {2}" -f $exitCode, $Compiler, (Format-PathLabel $LogPath))
    }
    return $handle
}

function Get-CompilerInvocation($Unit) {
    if ($Unit.Arguments.Count -eq 0) { throw ("Empty compile command: {0}" -f $Unit.Relative) }
    $compiler = $Unit.Arguments[0]
    $directory = [IO.Path]::GetFullPath($Unit.Directory)
    if (-not [IO.Path]::IsPathRooted($compiler)) {
        if ($compiler.Contains('/') -or $compiler.Contains('\')) {
            $compiler = Join-Path $directory $compiler
        } else {
            $resolved = Get-Command $compiler -CommandType Application -ErrorAction Stop | Select-Object -First 1
            $compiler = $resolved.Source
        }
    }
    $compiler = [IO.Path]::GetFullPath($compiler)
    if (-not (Test-Path -LiteralPath $compiler -PathType Leaf)) { throw ("GCC compiler not found: {0}" -f $compiler) }

    # Preserve options that select GCC's target/standard-library layout. Project -I/-D
    # arguments stay in compile_commands.json and must not become compiler-system paths.
    $probeArguments = @()
    for ($i = 1; $i -lt $Unit.Arguments.Count; $i++) {
        $argument = $Unit.Arguments[$i]
        if ($argument -cin @('--sysroot', '-isysroot', '-B')) {
            if ($i + 1 -ge $Unit.Arguments.Count) { throw ("Missing value for {0}: {1}" -f $argument, $Unit.Relative) }
            $probeArguments += $argument, $Unit.Arguments[++$i]
        } elseif ($argument -cmatch '^(-m|--sysroot=|-isysroot.|-B.)' -or
                  $argument -cin @('-nostdinc', '-nostdinc++')) {
            $probeArguments += $argument
        }
    }
    return [pscustomobject]@{ Compiler = $compiler; Directory = $directory; ProbeArguments = $probeArguments }
}

function Get-CompilerCompatibility($Invocation, [string]$ProbeDirectory, [int]$Index) {
    $compiler = $Invocation.Compiler
    $directory = $Invocation.Directory
    $probeArguments = $Invocation.ProbeArguments
    $prefix = Join-Path $ProbeDirectory ("gcc-{0}" -f $Index)
    $targetResult = Invoke-CompilerProbe $compiler ($probeArguments + '-dumpmachine') $directory ($prefix + '-target.log')
    $target = $targetResult.Stdout.Trim()
    if ($target -notmatch '^[A-Za-z0-9][A-Za-z0-9_.+-]*$') { throw ("Invalid GCC target: {0}" -f $target) }
    $includeResult = Invoke-CompilerProbe $compiler ($probeArguments + @('-E', '-x', 'c++', '-v', '-')) $directory ($prefix + '-includes.log')
    $includeOutput = $includeResult.Stderr + "`n" + $includeResult.Stdout
    $search = [regex]::Match($includeOutput, '(?ms)^#include <\.\.\.> search starts here:\s*\r?\n(?<paths>.*?)^End of search list\.')
    if (-not $search.Success) { throw ("GCC did not report its C++ include search list: {0}" -f $compiler) }
    $includes = @()
    foreach ($line in ($search.Groups['paths'].Value -split '\r?\n')) {
        $include = $line.Trim()
        if (-not $include) { continue }
        if (-not [IO.Path]::IsPathRooted($include)) { $include = Join-Path $directory $include }
        $include = [IO.Path]::GetFullPath($include).Replace('\', '/')
        if (-not (Test-Path -LiteralPath $include -PathType Container)) { throw ("GCC system include directory not found: {0}" -f $include) }
        if ($include -notin $includes) { $includes += $include }
    }
    if ($includes.Count -eq 0) { throw ("Empty GCC C++ include search list: {0}" -f $compiler) }

    # GCC's intrinsic headers contain GCC-only builtins. Keep clang-tidy's own resource
    # headers, while supplying all discovered libstdc++ and platform/SDK include paths.
    $resourceIncludes = @()
    foreach ($name in @('include', 'include-fixed')) {
        $resourceResult = Invoke-CompilerProbe $compiler ($probeArguments + ("-print-file-name={0}" -f $name)) $directory ($prefix + '-' + $name + '.log')
        $resourcePath = $resourceResult.Stdout.Trim()
        if ($resourcePath -eq $name) { continue } # GCC has no such optional resource directory.
        if (-not [IO.Path]::IsPathRooted($resourcePath)) { $resourcePath = Join-Path $directory $resourcePath }
        $resourceIncludes += [IO.Path]::GetFullPath($resourcePath).Replace('\', '/')
    }
    $systemIncludes = @($includes | Where-Object { $_ -notin $resourceIncludes })
    if ($systemIncludes.Count -eq 0) { throw ("GCC reported no standard-library or platform include paths: {0}" -f $compiler) }
    $extraArguments = @('--extra-arg=-stdlib=libstdc++', ("--extra-arg=--target={0}" -f $target))
    foreach ($include in $systemIncludes) { $extraArguments += ("--extra-arg=-isystem{0}" -f $include) }
    return [pscustomobject]@{
        Compiler = $compiler; Directory = $directory; ProbeArguments = $probeArguments
        Target = $target; DiscoveredIncludes = $includes; ClangResourceReplacements = $resourceIncludes
        SystemIncludes = $systemIncludes; ExtraArguments = $extraArguments
    }
}

function Read-CppcheckReport([string]$ReportPath) {
    $settings = [System.Xml.XmlReaderSettings]::new()
    $settings.DtdProcessing = [System.Xml.DtdProcessing]::Prohibit
    $settings.MaxCharactersInDocument = 64 * 1024 * 1024
    $reader = [System.Xml.XmlReader]::Create($ReportPath, $settings)
    try {
        $document = [System.Xml.XmlDocument]::new()
        $document.XmlResolver = $null
        $document.Load($reader)
    }
    finally { $reader.Dispose() }
    $root = $document.DocumentElement
    if ($root.Name -ne 'results' -or $root.GetAttribute('version') -ne '2' -or
        $document.SelectNodes('/results/cppcheck').Count -ne 1 -or
        [string]::IsNullOrWhiteSpace($document.SelectSingleNode('/results/cppcheck').GetAttribute('version')) -or
        $document.SelectNodes('/results/errors').Count -ne 1 -or
        $document.SelectNodes('/results/errors/*[not(self::error)]').Count -gt 0) {
        throw 'Malformed cppcheck XML v2 report; missing analysis is not a clean result.'
    }
    foreach ($issue in $document.SelectNodes('/results/errors/error')) {
        if ([string]::IsNullOrWhiteSpace($issue.GetAttribute('id')) -or
            $issue.GetAttribute('severity') -notin @('error', 'warning', 'style', 'performance', 'portability', 'information', 'debug') -or
            -not $issue.HasAttribute('msg')) {
            throw 'Malformed cppcheck finding; cannot determine its severity.'
        }
        if ($issue.GetAttribute('severity') -eq 'error' -and
            ($issue.GetAttribute('id') -eq 'internalError' -or
             $issue.SelectNodes('location[@file and normalize-space(@file) != ""]').Count -eq 0)) {
            throw 'cppcheck reported an internal or unlocated error; analysis did not complete.'
        }
    }
    return $document
}

# Both Clang tools use the MinGW compile database and the same diagnostic format.
$compatibility = @{}
foreach ($analyzer in 'clang-tidy', 'clazy') {
    if ($Tool -notin @('all', $analyzer)) { continue }
    Write-Head $analyzer
    if ($analyzer -eq 'clazy') {
        $executable = $ClazyExe
        $options = @('--checks=level1')
    } else {
        $executable = $ClangTidyExe
        $options = @('--config-file=.clang-tidy', '--quiet')
    }
    if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) {
        $toolFailures += ("{0} 不存在: {1}" -f $analyzer, $executable)
    } else {
        $tidyDir = Join-Path $OutputRoot $analyzer
        New-Item -ItemType Directory -Force -Path $tidyDir | Out-Null
        Get-ChildItem -LiteralPath $tidyDir -File | Remove-Item -Force
        $versionProbe = Start-Tool $executable @('--version') (Join-Path $OutputRoot "$analyzer-version.log")
        if ((Wait-Tool $versionProbe) -ne 0 -or [string]::IsNullOrWhiteSpace($versionProbe.Stdout)) {
            throw "$analyzer version probe failed; analyzer identity is unverified."
        }
        Write-Host ('  分析器 / analyzer: {0}' -f $executable)
        Write-Host $versionProbe.Stdout.Trim()
        $probeDir = Join-Path $OutputRoot 'toolchain'
        New-Item -ItemType Directory -Force -Path $probeDir | Out-Null
        foreach ($unit in $units) {
            # Cache only identical invocations: different directories can resolve relative
            # compiler/sysroot paths differently, and different target flags need a probe.
            $invocation = Get-CompilerInvocation $unit
            $key = $invocation | ConvertTo-Json -Compress
            if (-not $compatibility.ContainsKey($key)) {
                $compatibility[$key] = Get-CompilerCompatibility $invocation $probeDir ($compatibility.Count + 1)
            }
            $unit | Add-Member -Force -NotePropertyName ClangExtraArguments -NotePropertyValue $compatibility[$key].ExtraArguments
        }
        @($compatibility.Values) | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $probeDir 'compatibility.json') -Encoding utf8
        $buildArgument = Convert-ToRepoRelative $BuildDir
        if (-not $buildArgument) { $buildArgument = $BuildDir }
        $queue = New-Object System.Collections.Generic.Queue[object]
        # Clang tooling reads every command for a given path. Queue that path once
        # so targets sharing a source never overwrite each other's logs.
        foreach ($unit in $units | Sort-Object Relative -Unique) { $queue.Enqueue($unit) }
        $total = $queue.Count
        $running = New-Object System.Collections.Generic.List[object]
        $done = 0
        try {
            while ($queue.Count -gt 0 -or $running.Count -gt 0) {
                while ($queue.Count -gt 0 -and $running.Count -lt $Jobs) {
                    $unit = $queue.Dequeue()
                    # A path alone would map both foo_bar.cpp and foo/bar.cpp to foo_bar.log.
                    $stem = $unit.Relative -replace '\.cpp$', '' -replace '[/\\]', '_'
                    $logName = '{0:D4}_{1}.log' -f ($total - $queue.Count), $stem
                    $arguments = @('-p', $buildArgument) + $options + $unit.Relative + $unit.ClangExtraArguments
                    $handle = Start-Tool $executable $arguments (Join-Path $tidyDir $logName)
                    $handle | Add-Member -NotePropertyName Unit -NotePropertyValue $unit.Relative
                    $running.Add($handle)
                }
                $finished = $running | Where-Object {
                    $_.Job.IsCompleted
                }
                if (-not $finished) { Start-Sleep -Milliseconds 100; continue }
                foreach ($handle in @($finished)) {
                    $exitCode = Wait-Tool $handle
                    $running.Remove($handle) | Out-Null
                    $done++
                    Write-Host ("  [{0}/{1}] {2}" -f $done, $total, $handle.Unit)
                    # Clang tooling can skip a unit or fall back to a default command
                    # even on exit 0. The diagnostics parser handles plain "error:" lines.
                    $output = $handle.Stdout + "`n" + $handle.Stderr
                    $unanalysed = $output -match '(?m)^(Error while processing |Error reading configuration|Skipping .+Compile command not found|Error while trying to load a compilation database)'
                    if ($exitCode -ne 0 -or $unanalysed) {
                        $toolFailures += ("{0} 未能分析 {1}（退出码 {2}），见 {3}" -f $analyzer, $handle.Unit, $exitCode, (Format-PathLabel ($handle.StdoutPath -replace '\.log$', '.err')))
                    }
                }
            }
        } finally {
            # Ctrl+C or an exception above must not leave analyzers running detached.
            $cleanupFailures = @()
            foreach ($handle in $running) {
                try { $handle.Job.Dispose() }
                catch { $cleanupFailures += $_.Exception.Message }
            }
            if ($cleanupFailures.Count -gt 0) {
                throw ('Analyzer job cleanup failed: ' + ($cleanupFailures -join '; '))
            }
        }

        # Preserve dependency locations for traceability. A diagnostic in a Qt header
        # may originate in our call path and must participate in the same failure gate.
        # Clazy writes to stderr. Driver diagnostics may lack a location or check id.
        $pattern = '^(?:(?<file>.+?)(?::(?<line>\d+)(?::\d+)?)?: )?(?<severity>warning|(?:fatal )?error): (?<message>.*?)(?: \[(?<check>[\w.,-]+)\])?\s*$'
        foreach ($log in Get-ChildItem -LiteralPath $tidyDir -File) {
            foreach ($line in [System.IO.File]::ReadAllLines($log.FullName, $Utf8NoBom)) {
                if ($line -notmatch $pattern) { continue }
                $pathLabel = $Matches['file'] ?? $log.BaseName
                $relative = Convert-ToRepoRelative $pathLabel
                $file = $relative ?? $pathLabel.Replace('\', '/')
                $check = $Matches['check'] ?? 'compiler'
                $hard = ($Matches.severity -ne 'warning') -or $check.StartsWith('clang-analyzer-')
                Add-Finding $analyzer $file ([int]$Matches['line']) $Matches.severity $check $Matches.message $hard (-not $relative)
            }
        }
    }
}

# ------------------------------------------------------------------- cppcheck --
if ($Tool -in @('all', 'cppcheck')) {
    Write-Head 'cppcheck'
    if (-not (Test-Path -LiteralPath $CppcheckExe)) {
        $toolFailures += ("cppcheck 不存在: {0}（设置 MR_CPPCHECK_EXE）" -f $CppcheckExe)
    } else {
        $cppcheckDir = Join-Path $OutputRoot 'cppcheck'
        New-Item -ItemType Directory -Force -Path $cppcheckDir | Out-Null
        # The analysis still runs on another release, so its findings are shown, but the gate fails.
        $versionProbe = Start-Tool $CppcheckExe @('--version') (Join-Path $OutputRoot 'cppcheck-version.log')
        $versionExit = Wait-Tool $versionProbe
        Write-Host ('  分析器 / analyzer: {0}' -f $CppcheckExe)
        Write-Host $versionProbe.Stdout.Trim()
        $versionProblem = if ($versionExit -ne 0) {
            "cppcheck --version 退出码 $versionExit，分析器版本无法确认"
        } else {
            Get-CppcheckVersionProblem $versionProbe.Stdout $PinnedCppcheckVersion
        }
        if ($versionProblem) { $toolFailures += $versionProblem }

        # Every -D from the compile commands becomes a #define in one forced-include header,
        # so quoting never goes through a command line; every project -I is kept and every
        # -isystem (all of them Qt) is dropped in favour of --library=qt.
        $defines = New-Object System.Collections.Generic.List[string]
        $defineValues = @{}
        $includes = New-Object System.Collections.Generic.List[string]
        foreach ($unit in $units) {
            $arguments = $unit.Arguments
            for ($i = 0; $i -lt $arguments.Count; $i++) {
                $argument = $arguments[$i]
                if ($argument -eq '-isystem') { $i++; continue }
                if ($argument.StartsWith('-D')) {
                    $body = $argument.Substring(2)
                    $name, $value = $body -split '=', 2
                    if ($null -eq $value) { $value = '1' }
                    # One header serves every unit, so a macro must mean the same thing in
                    # all of them; a conflict would make the analysis order-dependent.
                    if ($defineValues.ContainsKey($name)) {
                        if ($defineValues[$name] -ne $value) {
                            $toolFailures += ("宏 {0} 在不同编译单元里取值不同（{1} / {2}），cppcheck 的强制包含头无法表达" -f $name, $defineValues[$name], $value)
                        }
                    } else {
                        $defineValues[$name] = $value
                        $defines.Add("#define $name $value")
                    }
                } elseif ($argument.StartsWith('-I')) {
                    $directory = $argument.Substring(2)
                    # AUTOMOC's include folder (<target>_autogen/include, or the ASCII autogen-<key>
                    # copy of it under %TEMP%) holds only the `#include "XTests.moc"` outputs. Their
                    # first lines #error unless Qt's own headers were parsed - which, see above, they
                    # never are - and that #error stops the whole unit. Off the include path the
                    # .moc is one more missing include, like the Qt headers, and the unit is checked.
                    if ($directory -match '(?:_autogen|[\\/]autogen-[0-9a-f]+)[\\/]include(?:_[^\\/]+)?[\\/]?$') { continue }
                    $relative = Convert-ToRepoRelative $directory
                    $include = if ($relative) { $relative } else { $directory }
                    if (-not $includes.Contains($include)) { $includes.Add($include) }
                }
            }
        }
        # Macros Qt's own headers would have derived from the compiler; cppcheck never sees
        # those headers, so without these every `#ifdef Q_OS_WIN` reads as dead code.
        foreach ($platformDefine in @('_WIN32', '_WIN64', '__MINGW32__', '__MINGW64__', 'Q_OS_WIN', 'Q_OS_WINDOWS')) {
            $defines.Add("#ifndef $platformDefine")
            $defines.Add("#define $platformDefine 1")
            $defines.Add('#endif')
        }
        # Qt macros the suites use that --library=qt does not describe, spelled as qtglobal.h and
        # qtest.h spell them (Qt is built without a namespace); unexpanded, cppcheck reports
        # unknownMacro or a broken syntax tree and skips the rest of the unit.
        $defines.Add('#ifndef QT_PREPEND_NAMESPACE')
        $defines.Add('#define QT_PREPEND_NAMESPACE(name) ::name')
        $defines.Add('#endif')
        $defines.Add('#ifndef QTEST_SET_MAIN_SOURCE_PATH')
        $defines.Add('#define QTEST_SET_MAIN_SOURCE_PATH QTest::setMainSourcePath(__FILE__);')
        $defines.Add('#endif')
        # qt.cfg (cppcheck 2.21.0) spells the move constructor Class(C&&), a constructor from an unknown
        # type C, and then reports it as an implicit conversion (noExplicitConstructor). As qtclasshelpermacros.h:
        $defines.Add('#undef Q_DISABLE_COPY_MOVE')
        $defines.Add('#define Q_DISABLE_COPY_MOVE(Class) Class(const Class &) = delete; Class &operator=(const Class &) = delete; Class(Class &&) = delete; Class &operator=(Class &&) = delete;')
        # qt.cfg reduces the QtTest checks to (void)(condition): a failed QVERIFY(pointer) goes on to
        # use the pointer, and a QTRY_* compares once, with no event loop in between, so every value a
        # test waits for reads as already known (nullPointer, knownConditionTrueFalse,
        # redundantAssignment). As qtestcase.h: a failed check returns, and QTRY_* waits in
        # QTest::qWait() until the expression holds, then checks it.
        $qtTestMacros = [ordered]@{
            'QVERIFY(statement)'            = 'do { if (!QTest::qVerify(static_cast<bool>(statement), #statement, "", __FILE__, __LINE__)) return; } while (false)'
            'QVERIFY2(statement, description)' = 'do { if (!QTest::qVerify(static_cast<bool>(statement), #statement, static_cast<const char *>(description), __FILE__, __LINE__)) return; } while (false)'
            'QCOMPARE(actual, expected)'    = 'do { if (!QTest::qCompare(actual, expected, #actual, #expected, __FILE__, __LINE__)) return; } while (false)'
            'QFAIL(message)'                = 'do { QTest::qFail(static_cast<const char *>(message), __FILE__, __LINE__); return; } while (false)'
            'QSKIP(statement, ...)'         = 'do { QTest::qSkip(static_cast<const char *>(statement), __FILE__, __LINE__); return; } while (false)'
            'MR_QTRY_LOOP_IMPL(expr)'       = 'if (!(expr)) { QTest::qWait(0); } for (int qt_test_i = 0; qt_test_i < 5000 && !(expr); qt_test_i += 50) { QTest::qWait(50); }'
            'QTRY_VERIFY_WITH_TIMEOUT(expr, timeout)' = 'do { (void)(timeout); MR_QTRY_LOOP_IMPL(expr) QVERIFY(expr); } while (false)'
            'QTRY_VERIFY(expr)'             = 'QTRY_VERIFY_WITH_TIMEOUT(expr, 5000)'
            'QTRY_VERIFY2_WITH_TIMEOUT(expr, message, timeout)' = 'do { (void)(timeout); MR_QTRY_LOOP_IMPL(expr) QVERIFY2(expr, message); } while (false)'
            'QTRY_VERIFY2(expr, message)'   = 'QTRY_VERIFY2_WITH_TIMEOUT(expr, message, 5000)'
            'QTRY_COMPARE_WITH_TIMEOUT(expr, expected, timeout)' = 'do { (void)(timeout); MR_QTRY_LOOP_IMPL((expr) == (expected)) QCOMPARE(expr, expected); } while (false)'
            'QTRY_COMPARE(expr, expected)'  = 'QTRY_COMPARE_WITH_TIMEOUT(expr, expected, 5000)'
        }
        foreach ($macro in $qtTestMacros.GetEnumerator()) {
            $defines.Add('#undef ' + ($macro.Key -replace '\(.*$', ''))
            $defines.Add('#define ' + $macro.Key + ' ' + $macro.Value)
        }
        $definesHeader = Join-Path $cppcheckDir 'compile-defines.h'
        [System.IO.File]::WriteAllLines($definesHeader, $defines, $Utf8NoBom)
        $xmlPath = Join-Path $cppcheckDir 'cppcheck.xml'
        # Relative when the output directory is inside the repository (the usual case, and
        # the one that keeps a non-ASCII repository path off cppcheck's command line);
        # absolute when -OutputDir points elsewhere.
        $definesArgument = Convert-ToRepoRelative $definesHeader
        if (-not $definesArgument) { $definesArgument = $definesHeader }
        $xmlArgument = Convert-ToRepoRelative $xmlPath
        if (-not $xmlArgument) { $xmlArgument = $xmlPath }
        $arguments = @(
            '--enable=warning,style,performance,portability',
            '--library=qt',
            '--std=c++20',
            '--platform=win64',
            '--inline-suppr',
            ('-j{0}' -f $Jobs),
            # A -D on the command line puts cppcheck in single-configuration mode (the
            # forced-include header carries the actual values).
            '-D_WIN32',
            ('--include={0}' -f $definesArgument),
            # Qt headers are not on the include path on purpose (see above).
            '--suppress=missingInclude',
            '--suppress=missingIncludeSystem',
            # Needs whole-program analysis of one executable; the test binaries alone would
            # report every helper of another binary as unused.
            '--suppress=unusedFunction',
            # Style opinions this code base has decided the other way:
            #   Q_PROPERTY getters return implicitly shared Qt values by value (QString,
            #   QVariantList) - that is the Qt convention, not a copy worth flagging.
            '--suppress=returnByReference',
            #   setFoo(const T &foo) next to foo() is the Qt setter/getter pairing.
            '--suppress=shadowFunction',
            #   A Q_PROPERTY or Q_INVOKABLE getter cannot become static; cppcheck cannot know.
            '--suppress=functionStatic',
            #   Raw loops over QJsonArray/QList are readable here; no STL rewrite wanted.
            '--suppress=useStlAlgorithm',
            '--suppress=checkersReport',
            '--xml',
            ('--output-file={0}' -f $xmlArgument)
        )
        foreach ($include in $includes) { $arguments += ('-I{0}' -f $include) }
        foreach ($unit in $units) { $arguments += $unit.Relative }

        $handle = Start-Tool $CppcheckExe $arguments (Join-Path $cppcheckDir 'cppcheck.log')
        $exitCode = Wait-Tool $handle
        if ($exitCode -ne 0 -or -not (Test-Path -LiteralPath $xmlPath)) {
            $toolFailures += ("cppcheck 退出码 {0}，见 {1}" -f $exitCode, (Format-PathLabel (Join-Path $cppcheckDir 'cppcheck.err')))
        } else {
            [xml]$report = Read-CppcheckReport $xmlPath
            foreach ($issue in $report.SelectNodes('/results/errors/error')) {
                $location = $issue.SelectSingleNode('location')
                $rawFile = if ($location) { $location.GetAttribute('file') } else { '' }
                $line = if ($location) { [int]$location.GetAttribute('line') } else { 0 }
                $relative = if ($rawFile) { Convert-ToRepoRelative $rawFile } else { $null }
                $thirdParty = -not $relative
                $file = if ($relative) { $relative } elseif ($rawFile) { $rawFile.Replace('\', '/') } else { '(none)' }
                $hard = ($issue.GetAttribute('severity') -eq 'error')
                Add-Finding 'cppcheck' $file $line $issue.GetAttribute('severity') $issue.GetAttribute('id') $issue.GetAttribute('msg') $hard $thirdParty
            }
        }
    }
}

# -------------------------------------------------------------------- summary --
Write-Head '汇总 / summary'
$external = @($findings | Where-Object { $_.ThirdParty })
$blocking = @($findings | Where-Object { $Strict -or $_.Hard })

if ($findings.Count -gt 0) {
    $findings | Group-Object Tool, Severity, Check | Sort-Object -Property @{ Expression = 'Count'; Descending = $true }, Name |
        ForEach-Object {
            $sample = $_.Group[0]
            '{0,5}  {1,-10} {2,-12} {3}' -f $_.Count, $sample.Tool, $sample.Severity, $sample.Check
        } | Write-Host
    Write-Host ''
    Write-Host '阻塞项 / blocking findings:' -ForegroundColor Yellow
    if ($blocking.Count -eq 0) { Write-Host '  无 / none' }
    foreach ($finding in $blocking | Sort-Object File, Line) {
        Write-Host ('  {0}:{1}  [{2}] {3}' -f $finding.File, $finding.Line, $finding.Check, $finding.Message)
    }
} else {
    Write-Host '  没有告警（包含依赖头文件诊断） / no findings, including dependency-header diagnostics'
}
if ($external.Count -gt 0) {
    Write-Host ('  其中 {0} 条位于外部头文件，同样参与门禁；完整路径见 {1}' -f $external.Count, $outputLabel)
}

$summaryPath = Join-Path $OutputRoot 'findings.csv'
$findings | Sort-Object Tool, File, Line | Export-Csv -LiteralPath $summaryPath -NoTypeInformation -Encoding UTF8
Write-Host ('  明细 / details: {0}' -f (Format-PathLabel $summaryPath))

foreach ($failure in $toolFailures) { Write-Host ("  工具失败 / tool failure: {0}" -f $failure) -ForegroundColor Red }

$failing = $toolFailures.Count -gt 0 -or $blocking.Count -gt 0
if ($failing) {
    Write-Host ''
    Write-Host '静态分析未通过 / static analysis FAILED' -ForegroundColor Red
    exit 1
}
Write-Host ''
Write-Host ('静态分析通过 / static analysis passed（{0} 条风格类告警未阻塞，-Strict 可令其阻塞）' -f $findings.Count) -ForegroundColor Green
exit 0

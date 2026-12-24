#Requires -Version 7.0
<#
.SYNOPSIS
    运行测试并报告真实用例数 / Run tests and report real case counts.

.DESCRIPTION
    枚举 tests/ 下声明 IsTestProject=true 的全部 .NET 测试项目，逐个运行并解析
    TRX 结果文件取得真实的通过/失败/跳过数量，再运行 Qt/C++ ctest。

    同时核对实际结果、计数与退出码：一个用例也没有运行的测试项目同样可能退出 0，
    而 "0 个测试" 不是通过。规则：
      * 任一项目失败数 > 0        → 失败
      * 任一项目用例总数 = 0      → 失败（空测试不是成功）
      * 找不到测试项目            → 失败
      * 找不到 TRX 文件           → 失败

    Qt/C++ 侧同理，并把静默跳过按失败处理：`MentorRecorderIpcIntegration` 在
    Collector 可执行文件未 stage 到测试二进制旁时会 `QSKIP` 掉整个二进制，
    QtTest 与 ctest 均记为通过，桌面端↔真实 Collector 的集成通路因此可能从未
    被执行。真实窗口用例（`MentorRecorder<套件>Native_<函数>`）同样不得跳过。
    脚本用 `--output-junit` 抓取每个用例的输出（以及 QtTest 日志），逐条核对跳过数。

    默认先执行完整构建；-NoBuild 要求 build/ 与 .NET 测试程序集（bin\x64\<配置>\）
    均已由同一配置生成，找不到程序集时直接判失败。
    -Python 额外运行 tools/ 下的 Python 自测（`dotnet test` 与 `ctest` 不覆盖）。
    每次运行的结果文件写入 artifacts/test-results/<唯一运行目录>/。
    退出码：0 表示全部通过；1 表示任一闸门失败。

.EXAMPLE
    pwsh -File scripts/test.ps1
    pwsh -File scripts/test.ps1 -Configuration Debug -NoBuild
    pwsh -File scripts/test.ps1 -Python
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release',

    [switch]$NoBuild,

    [switch]$NoRestore,

    # Build the Desktop as the distribution flavour (scripts/build.ps1 -Distribution), in
    # build-distribution\ unless MR_BUILD_DIR names another directory, never in build\;
    # only scripts/package.ps1 asks for this, through verify.ps1.
    [switch]$Distribution,

    # xunit trait filter passed to dotnet test, e.g. 'Category!=Soak'.
    [string]$Filter,

    # Also run the Python self-tests under tools/. verify.ps1 runs them as a
    # separate step, so this switch is for direct invocations of test.ps1.
    [switch]$Python,

    # Seconds to idle between the .NET suite and ctest; see the CTest section below.
    [ValidateRange(0, 120)]
    [int]$SettleSeconds = 5
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# Force UTF-8 so a legacy code page (e.g. GBK) does not mangle the Chinese
# output. Failure to set it is not fatal.
try { [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false } catch { }

$RepoRoot = Split-Path -Parent $PSScriptRoot
$TestsRoot = Join-Path $RepoRoot 'tests'
$DesktopTests = Join-Path $RepoRoot 'tests\Desktop.Tests\CMakeLists.txt'
# Keep the CTest target directory aligned with build.ps1 for isolated builds, the distribution
# flavour's build-distribution\ default and refusal of build\ included (RV5-2).
$configuredBuildDir = [Environment]::GetEnvironmentVariable('MR_BUILD_DIR')
$BuildDir = if ([string]::IsNullOrWhiteSpace($configuredBuildDir)) {
    Join-Path $RepoRoot $(if ($Distribution) { 'build-distribution' } else { 'build' })
} elseif ([System.IO.Path]::IsPathRooted($configuredBuildDir)) {
    [System.IO.Path]::GetFullPath($configuredBuildDir)
} else {
    [System.IO.Path]::GetFullPath((Join-Path $RepoRoot $configuredBuildDir))
}
if ($Distribution -and [string]::Equals(
        [IO.Path]::GetFullPath($BuildDir).TrimEnd('\', '/'),
        [IO.Path]::GetFullPath((Join-Path $RepoRoot 'build')).TrimEnd('\', '/'),
        [StringComparison]::OrdinalIgnoreCase)) {
    throw ("MR_BUILD_DIR 指向开发构建目录 {0}；正式构建会把它配置成正式口味并留在那里。请取消 MR_BUILD_DIR（-Distribution 默认使用 build-distribution）或改用其他目录。" -f $BuildDir)
}
# Example default (see docs/build-and-package.md); override with MR_CTEST_EXE to
# test against another CMake installation.
$CTestExe = if ([string]::IsNullOrWhiteSpace($env:MR_CTEST_EXE)) {
    'D:/APPS/Qt/Tools/CMake_64/bin/ctest.exe'
} else { $env:MR_CTEST_EXE.Replace('\', '/') }
$ResultsRoot = Join-Path (Join-Path $RepoRoot 'artifacts\test-results') `
    ('run-{0}-{1}' -f [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssfff'), [Guid]::NewGuid().ToString('N'))
$ToolTestScript = Join-Path $PSScriptRoot 'run-python-tool-tests.ps1'

# Qt tests that must never report a skip. QtTest counts a QSKIP as a pass, so a
# skipped binary is indistinguishable from a green one unless the counts are read.
# The *Native_* entries (tests/Desktop.Tests/CMakeLists.txt, mr_desktop_native_test) run
# on Qt's windows platform the functions that skip under offscreen (review R5 H1).
$ForegroundCTests = @(
    'MentorRecorderRecordingWarningWindowNative_nativeWarningKeepsTheOtherWindowForeground'
    'MentorRecorderRecoveryUiNative_automaticNativeWindowDoesNotStealForeground'
)
$NoSkipCTests = $ForegroundCTests + @(
    'MentorRecorderIpcIntegration'
    'MentorRecorderNavigationTraditionalDpi'
    'MentorRecorderStatisticsOverlayNative_nativeInputStylesAndTrayRecovery'
    'MentorRecorderOverlayCaptureNative_nativeWindowAffinity'
    'MentorRecorderRecordWorkspaceNative_theResultPopupKeepsToTheWorkArea'
)

# The QtTest log of a CTest entry: <name>.txt for IpcIntegration (named LOG), and
# mr_desktop_suite_test's default <name>.qtlog.txt for every other entry.
function Get-QtTestLogPaths([string]$Name) {
    $directory = Join-Path $BuildDir 'tests\Desktop.Tests'
    return @((Join-Path $directory "$Name.txt"), (Join-Path $directory "$Name.qtlog.txt"))
}

function Write-Head([string]$Text) {
    Write-Host ''
    Write-Host "== $Text" -ForegroundColor Cyan
}

<#
.SYNOPSIS
    Reads the counters out of one TRX file.
.DESCRIPTION
    Cross-checks TRX counters against individual outcomes. VSTest may leave
    notExecuted=0 for skips; total-executed must still match the skipped results.
#>
function Read-TrxCounters([string]$Path) {
    [xml]$trx = Get-Content -LiteralPath $Path -Raw -Encoding UTF8
    $counters = $trx.TestRun.ResultSummary.Counters

    $get = {
        param($name)
        $value = $counters.GetAttribute($name)
        $parsed = 0
        if ([string]::IsNullOrWhiteSpace($value) -or
            -not [int]::TryParse($value, [ref]$parsed) -or $parsed -lt 0) {
            throw "TRX 缺少或包含无效计数 '$name': $Path"
        }
        return $parsed
    }

    $counts = [pscustomobject]@{
        Total    = & $get 'total'
        Executed = & $get 'executed'
        Passed   = & $get 'passed'
        Failed   = & $get 'failed'
        Errors   = & $get 'error'
        Timeout  = & $get 'timeout'
        Aborted  = & $get 'aborted'
        NotRun   = & $get 'notExecuted'
    }
    $results = @($trx.TestRun.SelectNodes("./*[local-name()='Results']/*[local-name()='UnitTestResult']"))
    $outcomes = @{ Passed = 0; Failed = 0; Error = 0; Timeout = 0; Aborted = 0; NotExecuted = 0 }
    $executions = [System.Collections.Generic.HashSet[string]]::new()
    foreach ($result in $results) {
        $outcome = $result.GetAttribute('outcome')
        $execution = $result.GetAttribute('executionId')
        if (-not $outcomes.ContainsKey($outcome) -or [string]::IsNullOrWhiteSpace($execution) -or
            -not $executions.Add($execution)) {
            throw "TRX 包含未知结果或缺失/重复执行身份: $Path"
        }
        $outcomes[$outcome]++
    }
    $skipped = $counts.Total - $counts.Executed
    if ($counts.Total -le 0 -or $counts.Executed -le 0 -or
        $results.Count -ne $counts.Total -or $skipped -ne $outcomes.NotExecuted -or
        $counts.Passed -ne $outcomes.Passed -or $counts.Failed -ne $outcomes.Failed -or
        $counts.Errors -ne $outcomes.Error -or $counts.Timeout -ne $outcomes.Timeout -or
        $counts.Aborted -ne $outcomes.Aborted -or $counts.NotRun -notin @(0, $skipped) -or
        $counts.Executed -ne ($counts.Passed + $counts.Failed + $counts.Errors + $counts.Timeout + $counts.Aborted)) {
        throw "TRX 未实际执行用例，或汇总计数与逐项结果不一致: $Path"
    }
    if ($trx.TestRun.ResultSummary.outcome -notin @('Completed', 'Failed') -or
        ($trx.TestRun.ResultSummary.outcome -eq 'Failed' -and
         ($counts.Failed + $counts.Errors + $counts.Timeout + $counts.Aborted) -eq 0)) {
        throw "TRX 汇总状态与逐项结果不一致: $Path"
    }
    return $counts
}

function Read-RequiredQtTestTotals([string]$Output) {
    $footers = [regex]::Matches($Output, '(?m)^\s*Totals:\s*(\d+)\s*passed,\s*(\d+)\s*failed,\s*(\d+)\s*skipped')
    if ($footers.Count -ne 1) {
        throw '缺少唯一的 QtTest 完成统计；不能凭 Collector 文件存在推断集成用例已执行。'
    }
    $passed = [int]$footers[0].Groups[1].Value
    $failed = [int]$footers[0].Groups[2].Value
    $skipped = [int]$footers[0].Groups[3].Value
    if ($passed -eq 0 -or $failed -gt 0 -or $skipped -gt 0) {
        throw "QtTest: $passed 通过 / $failed 失败 / $skipped 跳过。必要用例（集成或真实窗口）不能跳过。"
    }
    return [pscustomobject]@{ Passed = $passed; Failed = $failed; Skipped = $skipped }
}

# --------------------------------------------------------------------- build ------
if (-not $NoBuild -and (Test-Path -LiteralPath $DesktopTests)) {
    Write-Head '完整构建（.NET + Qt） / Full build'
    & (Join-Path $PSScriptRoot 'build.ps1') `
        -Configuration $Configuration `
        -NoRestore:$NoRestore `
        -Distribution:$Distribution
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$code = 0

# Shared-calibration kill switch (docs/privacy-boundary.md section 8.2): nothing a test run
# starts - the .NET suites, or the Collectors the Qt suites launch - may reach the network.
# Restored just before this script exits.
$previousSharedFetch = $env:MR_DISABLE_SHARED_FETCH
$env:MR_DISABLE_SHARED_FETCH = '1'
# Online-speech kill switch (docs/privacy-boundary.md section 8.3), set and restored the same way.
$previousOnlineSpeech = $env:MR_DISABLE_ONLINE_SPEECH
$env:MR_DISABLE_ONLINE_SPEECH = '1'
# Update-check kill switch (docs/privacy-boundary.md section 8.4), set and restored the same way.
$previousUpdateCheck = $env:MR_DISABLE_UPDATE_CHECK
$env:MR_DISABLE_UPDATE_CHECK = '1'
# Duty-community kill switch (docs/privacy-boundary.md section 8.7), set and restored the same way.
$previousDutyCommunity = $env:MR_DISABLE_DUTY_COMMUNITY
$env:MR_DISABLE_DUTY_COMMUNITY = '1'
$previousMentorPool = $env:MR_DISABLE_MENTOR_POOL
$env:MR_DISABLE_MENTOR_POOL = '1'

# An elevated (split-token) terminal: an elevated Collector uses only this account's own default data folder and
# refuses to start - exit code 3 - with any other (docs/privacy-boundary.md section 4.4). The test run points
# MR_DATA_DIR, --db and --log-dir at scratch folders, so every Collector the tests start would be refused. Warned,
# not failed: the failures that follow are real, and the warning names their cause.
function Test-SplitTokenElevated {
    try {
        if (-not ('MentorRecorderTests.TokenElevation' -as [type])) {
            Add-Type -Namespace MentorRecorderTests -Name TokenElevation -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("advapi32.dll", SetLastError = true)]
public static extern bool GetTokenInformation(System.IntPtr token, int informationClass, out int information, int length, out int returned);
'@
        }
        $identity = [System.Security.Principal.WindowsIdentity]::GetCurrent()
        try {
            $elevation = 0
            $returned = 0
            # TokenElevationType (18): 2 is TokenElevationTypeFull, the elevated half of a split token - the same
            # question the Collector asks (WindowsNpcapEnvironment.SplitTokenElevated).
            return [MentorRecorderTests.TokenElevation]::GetTokenInformation(
                $identity.Token, 18, [ref]$elevation, 4, [ref]$returned) -and $elevation -eq 2
        }
        finally { $identity.Dispose() }
    }
    catch { return $false }
}
if (Test-SplitTokenElevated) {
    Write-Host ''
    Write-Host '警告 / WARNING: 当前终端以管理员身份（提升权限）运行。' -ForegroundColor Yellow
    Write-Host '  提升权限的 Collector 只使用本账户默认位置的数据文件夹，测试指定的临时数据目录会被拒绝（退出码 3），' `
        -ForegroundColor Yellow
    Write-Host '  启动 Collector 的集成测试与 Qt 测试因此会失败。请在普通（未提升权限的）终端中运行测试。' -ForegroundColor Yellow
    Write-Host '  An elevated Collector refuses every data folder but the account''s own (exit code 3); run the tests' `
        -ForegroundColor Yellow
    Write-Host '  from an ordinary, non-elevated terminal (docs/privacy-boundary.md section 4.4).' -ForegroundColor Yellow
}

# -------------------------------------------------------------- Python tools ------
if ($Python) {
    Write-Head '工具自测 / Python tool self-tests'
    if (-not (Test-Path -LiteralPath $ToolTestScript)) {
        Write-Host ("  找不到工具自测脚本: {0}" -f $ToolTestScript) -ForegroundColor Red
        $code = 1
    }
    else {
        & $ToolTestScript
        if ($LASTEXITCODE -ne 0) { $code = 1 }
    }
}

# ---------------------------------------------------------------- .NET tests ------
Write-Head ("dotnet test ({0})" -f $Configuration)

$dotNetTestProjects = @(
    if (Test-Path -LiteralPath $TestsRoot) {
        Get-ChildItem -LiteralPath $TestsRoot -Recurse -File -Filter '*.csproj' |
            Where-Object {
                Select-String -LiteralPath $_.FullName `
                    -Pattern '<IsTestProject>\s*true\s*</IsTestProject>' `
                    -Quiet
            } |
            Sort-Object FullName
    }
)

$summaries = New-Object System.Collections.Generic.List[object]

if ($dotNetTestProjects.Count -eq 0) {
    Write-Host '未找到任何 .NET 测试项目，拒绝把空测试运行报告为成功。' -ForegroundColor Red
    $code = 1
}
else {
    New-Item -ItemType Directory -Path $ResultsRoot | Out-Null

    # The test projects run against a throw-away MR_DATA_DIR
    # (src/Collector/Storage/DatabasePaths.cs), created before the loop and removed once
    # every project has run; the previous value is restored in `finally`. Without it,
    # ProfileCatalog.LoadMerged / FindLocalRoot and anything else reading
    # DatabasePaths.RootDirectory resolves to the developer's real
    # %LOCALAPPDATA%\MentorRecorder.
    #
    # A bare `dotnet test` is covered too: both C# test projects compile
    # tests/Shared/TestDataDirectory.cs, a [ModuleInitializer] that sets MR_DATA_DIR to a
    # scratch folder of its own when it is unset, and leaves the value set here alone.
    $previousDataDir = $env:MR_DATA_DIR
    $testDataDir = Join-Path ([System.IO.Path]::GetTempPath()) `
        ("MentorRecorder.TestDataDir." + [Guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $testDataDir -Force | Out-Null
    $env:MR_DATA_DIR = $testDataDir
    try {
        foreach ($project in $dotNetTestProjects) {
            $name = [System.IO.Path]::GetFileNameWithoutExtension($project.FullName)
            $relativeProject = $project.FullName.Substring($RepoRoot.Length).TrimStart('\')
            Write-Host ''
            Write-Host ("-- {0}" -f $relativeProject) -ForegroundColor DarkCyan

            $trxName = "$name.trx"
            $trxPath = Join-Path $ResultsRoot $trxName

            $testArgs = @(
                $project.FullName
                '-c'; $Configuration
                # Directory.Build.props declares <Platforms>x64</Platforms> and build.ps1 writes
                # bin\x64\<Configuration>\...; `dotnet test <project.csproj>` without this
                # resolves the default platform and reads bin\<Configuration> instead. Both
                # trees exist on disk, so the mismatch is silent: -NoBuild after a build.ps1
                # would run whatever an older plain `dotnet test` left behind (review finding 5).
                '-p:Platform=x64'
                '--logger'; "trx;LogFileName=$trxName"
                '--logger'; 'console;verbosity=minimal'
                '--results-directory'; $ResultsRoot
            )
            if ($NoBuild) { $testArgs += '--no-build' }
            if ($NoRestore) {
                $testArgs += '--no-restore'
                $testArgs += '-p:NuGetAudit=false'
            }
            if ($Filter) { $testArgs += @('--filter', $Filter) }

            # -NoBuild trusts a build that happened earlier, possibly in another shell. The TRX
            # counters below prove the tests ran, never that they ran on current code, so the
            # one thing this script can still establish is that the assembly the run will load
            # exists under the platform-specific output tree pinned above. A gate must not be
            # able to report green over a tree nobody ever built (review finding 5). The file
            # name is the project name because every test project sets AssemblyName to it.
            if ($NoBuild) {
                $expectedRoot = Join-Path $project.DirectoryName ("bin\x64\{0}" -f $Configuration)
                $assembly = $null
                if (Test-Path -LiteralPath $expectedRoot) {
                    $assembly = Get-ChildItem -LiteralPath $expectedRoot -Recurse -File `
                        -Filter "$name.dll" | Select-Object -First 1
                }
                if (-not $assembly) {
                    Write-Host ("  找不到已构建的测试程序集: {0}\**\{1}.dll" -f $expectedRoot, $name) `
                        -ForegroundColor Red
                    Write-Host '  -NoBuild 要求先以同一配置完成构建；无法证明测试跑的是当前代码，按失败处理。' `
                        -ForegroundColor Red
                    $code = 1
                    continue
                }
            }

            & dotnet test @testArgs
            $runExit = $LASTEXITCODE

            if (-not (Test-Path -LiteralPath $trxPath)) {
                Write-Host ("  没有生成 TRX 结果文件: {0}" -f $trxPath) -ForegroundColor Red
                Write-Host '  无法证明测试真的跑过，按失败处理。' -ForegroundColor Red
                $code = 1
                continue
            }

            try {
                $counters = Read-TrxCounters $trxPath
            }
            catch {
                Write-Host ("  无法证明测试实际执行且结果一致: {0}" -f $_.Exception.Message) -ForegroundColor Red
                $code = 1
                continue
            }
            $summaries.Add([pscustomobject]@{
                Project  = $relativeProject
                Total    = $counters.Total
                Passed   = $counters.Passed
                Failed   = $counters.Failed + $counters.Errors + $counters.Timeout + $counters.Aborted
                # VSTest records skips as the gap between total and executed, not in
                # notExecuted; take the larger of the two so either shape is reported.
                Skipped  = [Math]::Max($counters.Total - $counters.Executed, $counters.NotRun)
                Trx      = $trxPath
            })

            if ($counters.Total -eq 0) {
                Write-Host '  该项目一个用例都没有运行；空测试不算成功。' -ForegroundColor Red
                $code = 1
            }
            elseif ($counters.Failed -gt 0 -or $counters.Errors -gt 0 -or
                    $counters.Timeout -gt 0 -or $counters.Aborted -gt 0) {
                $code = 1
            }
            elseif ($runExit -ne 0) {
                Write-Host ("  dotnet test 退出码 {0}，但 TRX 没有失败用例；按失败处理。" -f $runExit) `
                    -ForegroundColor Red
                $code = 1
            }
        }
    }
    finally {
        if ($null -eq $previousDataDir) {
            Remove-Item Env:\MR_DATA_DIR -ErrorAction SilentlyContinue
        }
        else {
            $env:MR_DATA_DIR = $previousDataDir
        }
        if (Test-Path -LiteralPath $testDataDir) {
            Remove-Item -LiteralPath $testDataDir -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

# ------------------------------------------------------------------- report -------
Write-Head '.NET 用例统计 / .NET case counts'

if ($summaries.Count -eq 0) {
    Write-Host '  （没有任何结果）' -ForegroundColor Red
}
else {
    $format = '  {0,-56} {1,7} {2,7} {3,7} {4,7}'
    Write-Host ($format -f '项目 / project', '总数', '通过', '失败', '跳过')
    foreach ($summary in $summaries) {
        $colour = if ($summary.Failed -gt 0 -or $summary.Total -eq 0) { 'Red' } else { 'Green' }
        Write-Host ($format -f
            $summary.Project, $summary.Total, $summary.Passed, $summary.Failed, $summary.Skipped) `
            -ForegroundColor $colour
    }

    $totals = [pscustomobject]@{
        Total   = ($summaries | Measure-Object -Property Total   -Sum).Sum
        Passed  = ($summaries | Measure-Object -Property Passed  -Sum).Sum
        Failed  = ($summaries | Measure-Object -Property Failed  -Sum).Sum
        Skipped = ($summaries | Measure-Object -Property Skipped -Sum).Sum
    }
    Write-Host ($format -f '合计 / total', $totals.Total, $totals.Passed, $totals.Failed, $totals.Skipped) `
        -ForegroundColor $(if ($totals.Failed -gt 0) { 'Red' } else { 'Green' })
    Write-Host ("  TRX: {0}" -f $ResultsRoot) -ForegroundColor DarkGray
}

# --------------------------------------------------------------- Qt / CTest -------
if (-not (Test-Path -LiteralPath $DesktopTests)) {
    Write-Host ''
    Write-Host '桌面端测试尚未引入。' -ForegroundColor Yellow
}
else {
    Write-Head 'Qt/C++ CTest'

    # Let the machine settle first: the .NET suite ends with a soak pushing tens of
    # thousands of messages a second, while several Qt tests assert on restart backoff and
    # screenshot timing and would fail for unrelated reasons under that load.
    $orphans = @(Get-Process -Name 'MentorRecorder*' -ErrorAction SilentlyContinue)
    if ($orphans.Count -gt 0) {
        Write-Host ('  等待 {0} 个 MentorRecorder 进程退出…' -f $orphans.Count) -ForegroundColor Yellow
        $deadline = (Get-Date).AddSeconds(30)
        while ((Get-Date) -lt $deadline -and
               @(Get-Process -Name 'MentorRecorder*' -ErrorAction SilentlyContinue).Count -gt 0) {
            Start-Sleep -Milliseconds 500
        }
    }
    Start-Sleep -Seconds $SettleSeconds

    if (-not (Test-Path -LiteralPath $CTestExe)) {
        Write-Host ("找不到 ctest: {0}" -f $CTestExe) -ForegroundColor Red
        $code = 1
    }
    elseif (-not (Test-Path -LiteralPath (Join-Path $BuildDir 'CTestTestfile.cmake'))) {
        Write-Host ("{0} 尚未配置；请移除 -NoBuild 或先运行 scripts/build.ps1。" -f $BuildDir) -ForegroundColor Red
        $code = 1
    }
    else {
        # --output-junit records every case's stdout, passing ones included. It is the
        # only way to see a QSKIP: ctest prints nothing for a test it considers passed,
        # and QtTest considers a fully skipped binary passed.
        $ctestJUnit = Join-Path $ResultsRoot 'ctest.junit.xml'
        foreach ($name in $NoSkipCTests) {
            foreach ($qtLog in (Get-QtTestLogPaths $name)) {
                if (Test-Path -LiteralPath $qtLog) { Remove-Item -LiteralPath $qtLog -Force }
            }
        }
        if (-not (Test-Path -LiteralPath $ResultsRoot)) {
            New-Item -ItemType Directory -Path $ResultsRoot -Force | Out-Null
        }
        # Check the generated plan, including stale -NoBuild trees. An unclassified entry
        # without an exclusive reservation makes the entire run serial.
        $planJson = & $CTestExe --test-dir $BuildDir -C $Configuration --show-only=json-v1
        if ($LASTEXITCODE -ne 0) { throw '无法读取 CTest 测试清单。' }
        $plan = ($planJson | ConvertFrom-Json).tests
        if (!$plan.Count) { throw 'CTest 清单为空。' }
        # A stale -NoBuild tree may still invoke the two foreground suites directly.
        $guard = Join-Path $RepoRoot 'tests/Desktop.Tests/support/run_foreground_test.cmake'
        foreach ($name in $ForegroundCTests) {
            $entry = @($plan | Where-Object name -eq $name)
            if ($entry.Count -ne 1 -or $entry[0].command.Count -lt 3 -or
                $entry[0].command[-2] -cne '-P' -or [IO.Path]::GetFullPath($entry[0].command[-1]) -ne $guard -or
                !($entry[0].properties | Where-Object { $_.name -eq 'RUN_SERIAL' -and $_.value })) {
                throw "前台测试未完成，旧 CTest 清单缺少独立测试机保护，请重新构建后验证。$name"
            }
        }
        $desktopJobs = [Math]::Min(4, [Environment]::ProcessorCount)
        if ($env:MR_TEST_SERIAL -eq '1') { $desktopJobs = 1 }
        foreach ($entry in $plan) {
            $properties = @{}
            foreach ($property in $entry.properties) { $properties[$property.name] = $property.value }
            if ($properties['RUN_SERIAL']) { continue }
            if ('mr-isolated' -notin $properties['LABELS'] -or $entry.name -in $NoSkipCTests -or
                $properties['ENVIRONMENT_MODIFICATION'] -contains 'QT_QPA_PLATFORM=set:windows') {
                $desktopJobs = 1
                break
            }
        }
        Write-Host "  CTest 并发上限 $desktopJobs，独占测试由 RUN_SERIAL 调度。"
        $ctestOutput = & $CTestExe --test-dir $BuildDir --output-on-failure `
            --output-junit $ctestJUnit -C $Configuration --parallel $desktopJobs 2>&1
        $ctestExit = $LASTEXITCODE
        $ctestOutput | ForEach-Object { Write-Host $_ }

        # ctest prints "N% tests passed, M tests failed out of K". Read those numbers
        # rather than trusting the exit code: a run with zero registered tests exits 0.
        $line = $ctestOutput |
            Where-Object { $_ -match 'tests passed,\s*(\d+)\s*tests failed out of\s*(\d+)' } |
            Select-Object -Last 1
        if ($line -and $line -match 'tests passed,\s*(\d+)\s*tests failed out of\s*(\d+)') {
            $ctestFailed = [int]$Matches[1]
            $ctestTotal = [int]$Matches[2]
            Write-Host ''
            Write-Host ("  Qt/C++ 用例: 总数 {0}，失败 {1}" -f $ctestTotal, $ctestFailed) `
                -ForegroundColor $(if ($ctestFailed -gt 0) { 'Red' } else { 'Green' })
            if ($ctestTotal -eq 0) {
                Write-Host '  ctest 没有注册任何用例；空测试不算成功。' -ForegroundColor Red
                $code = 1
            }
            if ($ctestFailed -gt 0) { $code = 1 }
        }
        else {
            Write-Host '  无法从 ctest 输出中读到用例统计；按失败处理。' -ForegroundColor Red
            $code = 1
        }

        if ($ctestExit -ne 0) { $code = 1 }

        # ------------------------------------------------- QSKIP is not a pass -------
        # IpcIntegrationTests QSKIPs its whole binary when MentorRecorder.Collector.exe
        # is not staged next to the test executable, or cannot be started. QtTest exits 0
        # either way, so a skipped run is indistinguishable from a green one. For the
        # desktop-to-real-Collector integration tests a skip is treated as a failure, and
        # so it is for the native-window entries, whose only purpose is not to skip.
        if (-not (Test-Path -LiteralPath $ctestJUnit)) {
            Write-Host ''
            Write-Host ("  ctest 没有写出 JUnit 结果: {0}" -f $ctestJUnit) -ForegroundColor Red
            Write-Host '  无法证明 QSKIP 没有发生，按失败处理。' -ForegroundColor Red
            $code = 1
        }
        else {
            [xml]$junit = Get-Content -LiteralPath $ctestJUnit -Raw -Encoding UTF8
            $cases = @($junit.testsuite.testcase)
            if (!$cases.Count -or (Compare-Object $plan.name $cases.name -CaseSensitive)) {
                Write-Host 'CTest 注册清单和 JUnit 实际用例不一致。' -ForegroundColor Red
                $code = 1
            }

            foreach ($name in $NoSkipCTests) {
                $case = $cases | Where-Object { $_.name -eq $name } | Select-Object -First 1
                if (-not $case) {
                    Write-Host ''
                    Write-Host ("  用例 {0} 根本没有注册。" -f $name) -ForegroundColor Red
                    Write-Host '  它不存在与它被跳过是同一种结果：它要验证的通路（桌面端↔真实 Collector' `
                        -ForegroundColor Red
                    Write-Host '  的集成，或真实窗口下的行为）没有被验证过。' -ForegroundColor Red
                    $code = 1
                    continue
                }

                if ($name -in $ForegroundCTests -and [string]$case.'system-out' -match 'FOREGROUND_TEST_INCOMPLETE') {
                    Write-Host "  未完成 $name，未取得匹配的独立 Windows 测试机结果。本机未启动此测试窗口。" -ForegroundColor Red
                    $code = 1
                    continue
                }

                # Preferred signal: QtTest's footer, "Totals: N passed, N failed, N
                # skipped, ...". It is only available when the binary reaches a console --
                # on MinGW these Qt targets link as GUI subsystem binaries, so ctest
                # captures nothing from them and this branch does not fire.
                $out = [string]$case.'system-out'
                $qtLog = Get-QtTestLogPaths $name |
                    Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
                if ($out -notmatch 'Totals:' -and $qtLog) {
                    $out += Get-Content -LiteralPath $qtLog -Raw
                }
                try {
                    $totals = Read-RequiredQtTestTotals $out
                    Write-Host ("  {0}: {1} 通过 / 0 跳过。" -f $name, $totals.Passed) -ForegroundColor Green
                }
                catch {
                    Write-Host ("  {0}: {1}" -f $name, $_.Exception.Message) -ForegroundColor Red
                    foreach ($line in ($out -split "`r?`n" | Where-Object { $_ -match 'SKIP' })) {
                        Write-Host ("    {0}" -f $line.Trim()) -ForegroundColor DarkRed
                    }
                    $code = 1
                }
            }
        }
    }
}

if ($null -eq $previousSharedFetch) {
    Remove-Item Env:\MR_DISABLE_SHARED_FETCH -ErrorAction SilentlyContinue
}
else {
    $env:MR_DISABLE_SHARED_FETCH = $previousSharedFetch
}

if ($null -eq $previousOnlineSpeech) {
    Remove-Item Env:\MR_DISABLE_ONLINE_SPEECH -ErrorAction SilentlyContinue
}
else {
    $env:MR_DISABLE_ONLINE_SPEECH = $previousOnlineSpeech
}

if ($null -eq $previousUpdateCheck) {
    Remove-Item Env:\MR_DISABLE_UPDATE_CHECK -ErrorAction SilentlyContinue
}
else {
    $env:MR_DISABLE_UPDATE_CHECK = $previousUpdateCheck
}

if ($null -eq $previousMentorPool) {
    Remove-Item Env:\MR_DISABLE_MENTOR_POOL -ErrorAction SilentlyContinue
}
else {
    $env:MR_DISABLE_MENTOR_POOL = $previousMentorPool
}

if ($null -eq $previousDutyCommunity) {
    Remove-Item Env:\MR_DISABLE_DUTY_COMMUNITY -ErrorAction SilentlyContinue
}
else {
    $env:MR_DISABLE_DUTY_COMMUNITY = $previousDutyCommunity
}

Write-Head '结论 / Result'
if ($code -eq 0) {
    Write-Host '  全部 .NET 与 Qt/C++ 测试通过。' -ForegroundColor Green
}
else {
    Write-Host '  测试失败。' -ForegroundColor Red
}

exit $code

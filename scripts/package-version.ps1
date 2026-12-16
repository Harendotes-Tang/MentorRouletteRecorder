#Requires -Version 7.0
<#
.SYNOPSIS
    版本号的纯函数 / Pure version helpers shared by the packaging scripts.

.DESCRIPTION
    这些函数没有任何副作用（除读取传入的文件与只读地询问 git 外；例外是 Add-ReleasedVersionLedgerEntry
    与 Add-LocalReleasedVersionLedgerEntry 追加已用版本号，Write-ReleaseUpdateAssets 写入独立发布附件），
    因此可以被点源引入并单独自测：
    tools/package-verification/test_package_version.py 会逐条验证（更新策略的函数见同目录的
    test_release_update_policy.py），scripts/run-python-tool-tests.ps1 与 scripts/verify.ps1 会运行该自测。

    版本号只有一个来源：Directory.Build.props 的 <VersionPrefix>（三段数字）与可选的
    <VersionSuffix>（先行版标签，如 beta.1）。二者合成的完整版本号是人看到的那一个；
    Windows 版本资源只能容纳数字，因此需要数字部分时取 <VersionPrefix>。
#>

Set-StrictMode -Version Latest

# A release number: three plain numbers, nothing else.
$script:MrVersionPrefixPattern = '^\d+\.\d+\.\d+$'

# A prerelease label as semantic versioning writes it after the dash: dot-separated
# identifiers of letters, digits and hyphens. `beta.1` is the one this project uses.
$script:MrVersionSuffixPattern = '^[0-9A-Za-z]+(?:[0-9A-Za-z-]*)(?:\.[0-9A-Za-z][0-9A-Za-z-]*)*$'

function Get-NormalizedVersion {
    <#
    .SYNOPSIS
        取版本号的数字部分 / The three numbers a Windows version resource can hold.
    .DESCRIPTION
        FileVersion 资源是四段（"1.4.0.0"），Directory.Build.props 是三段，完整版本号还可能
        带 "-beta.1" 后缀。统一取 major.minor.patch，使三种形状可以互相比较；读不出时返回 $null。
    #>
    param([AllowEmptyString()][AllowNull()][string]$Value)

    if ([string]::IsNullOrWhiteSpace($Value)) { return $null }
    $match = [regex]::Match($Value.Trim(), '^(\d+)\.(\d+)\.(\d+)(?:[.\-+]|$)')
    if (-not $match.Success) { return $null }
    return ('{0}.{1}.{2}' -f $match.Groups[1].Value, $match.Groups[2].Value, $match.Groups[3].Value)
}

function Get-FullVersion {
    <#
    .SYNOPSIS
        取完整版本号 / The full version, prerelease label included.
    .DESCRIPTION
        接受 "x.y.z"、"x.y.z-beta.1" 与 "x.y.z-beta.1+2f3a4b5"，返回前两种形状（构建元数据
        不参与版本比较，因此丢弃）。四段的 FileVersion 与其他任何形状返回 $null：
        这个函数用于核对 InformationalVersion / ProductVersion，不能把四段数字当成合法输入。
    #>
    param([AllowEmptyString()][AllowNull()][string]$Value)

    if ([string]::IsNullOrWhiteSpace($Value)) { return $null }
    $match = [regex]::Match(
        $Value.Trim(), '^(\d+\.\d+\.\d+)(-[0-9A-Za-z.-]+)?(\+[0-9A-Za-z.-]+)?$')
    if (-not $match.Success) { return $null }
    return $match.Groups[1].Value + $match.Groups[2].Value
}

function Read-ProductVersion {
    <#
    .SYNOPSIS
        读取唯一的版本号来源 / Read the one source of truth for the version.
    .DESCRIPTION
        返回 @{ Prefix; Suffix; Full; Prerelease }。格式不合法时抛出异常而不是静默降级：
        测试包丢掉后缀之后与正式版一模一样，必须在打包最开始就停下。
    #>
    param([Parameter(Mandatory = $true)][string]$PropsPath)

    if (-not (Test-Path -LiteralPath $PropsPath)) {
        throw ("找不到 Directory.Build.props: {0}" -f $PropsPath)
    }

    $properties = ([xml](Get-Content -LiteralPath $PropsPath -Raw)).Project.PropertyGroup
    $prefix = $properties | ForEach-Object { $_.VersionPrefix } |
        Where-Object { $_ } | Select-Object -First 1
    if (-not $prefix) { throw ("无法从 {0} 读取 <VersionPrefix>" -f $PropsPath) }
    $prefix = ([string]$prefix).Trim()
    if ($prefix -notmatch $script:MrVersionPrefixPattern) {
        throw ("Directory.Build.props 的 <VersionPrefix> 不是 x.y.z: {0}" -f $prefix)
    }

    # An absent element and an empty one mean the same thing: this is a release.
    $suffix = ''
    foreach ($group in $properties) {
        $node = $group.SelectSingleNode('VersionSuffix')
        if ($node) { $suffix = ([string]$node.InnerText).Trim(); break }
    }
    if ($suffix -and $suffix -notmatch $script:MrVersionSuffixPattern) {
        throw ("Directory.Build.props 的 <VersionSuffix> 不是先行版标签（如 beta.1）: {0}" -f $suffix)
    }

    return [ordered]@{
        Prefix     = $prefix
        Suffix     = $suffix
        Full       = if ($suffix) { "$prefix-$suffix" } else { $prefix }
        Prerelease = [bool]$suffix
    }
}

function Get-TopChangelogHeading {
    <#
    .SYNOPSIS
        读 CHANGELOG 最上方的段落标题 / The label of the first "## [...]" heading.
    .DESCRIPTION
        返回方括号里的原文（"Unreleased" 或 "1.4.0"），没有这样的标题时返回 $null。
        与只认数字标题的旧实现不同：先行版要求最上方是 [Unreleased]，因此必须能读到它。
    #>
    param([Parameter(Mandatory = $true)][string]$Path)

    if (-not (Test-Path -LiteralPath $Path)) { return $null }
    foreach ($line in Get-Content -LiteralPath $Path -Encoding UTF8) {
        $match = [regex]::Match($line, '^##\s*\[([^\]]+)\]')
        if ($match.Success) { return $match.Groups[1].Value.Trim() }
    }
    return $null
}

function Test-ChangelogTopIsCorrect {
    <#
    .SYNOPSIS
        CHANGELOG 顶部段落是否与当前版本相符 / Does the top section match this version?
    .DESCRIPTION
        正式版：最上方必须是 "## [x.y.z]"，且与版本号一致——这是 0.2.2 以来的规则。
        先行版（x.y.z-beta.N）：最上方必须是 "## [Unreleased]"。先行版的发布提交把条目移入它自己的
        "## [x.y.z-beta.N] - 日期" 段落，放在一个空的 [Unreleased] 之下（docs/release-checklist.md §9.3）；
        这里只核对最上方仍是 [Unreleased]，不核对其下的先行版段落。
    #>
    param(
        [AllowEmptyString()][AllowNull()][string]$Heading,
        [Parameter(Mandatory = $true)][string]$Version
    )

    if ([string]::IsNullOrWhiteSpace($Heading)) { return $false }
    if ($Version -match '-') { return $Heading -eq 'Unreleased' }
    return $Heading -eq $Version
}

function Get-ChangelogTopRefusal {
    <#
    .SYNOPSIS
        顶部段落不符时的说明 / Why the top CHANGELOG section was refused; $null when it is fine.
    #>
    param(
        [AllowEmptyString()][AllowNull()][string]$Heading,
        [Parameter(Mandatory = $true)][string]$Version
    )

    if (Test-ChangelogTopIsCorrect -Heading $Heading -Version $Version) { return $null }
    $observed = if ([string]::IsNullOrWhiteSpace($Heading)) { '(没有 ## [..] 标题)' } else { "[$Heading]" }
    if ($Version -match '-') {
        return ("CHANGELOG.md 最上方应为 ## [Unreleased]（当前版本 {0} 是先行版，其条目尚未发布），实际为 {1}" -f
            $Version, $observed)
    }
    return ("CHANGELOG.md 最上方应为 ## [{0}]，实际为 {1}" -f $Version, $observed)
}

function Get-ChangelogSection {
    <#
    .SYNOPSIS
        取出一个版本段落 / The "## [X.Y.Z] - date" section of one version.
    .DESCRIPTION
        返回 @{ Heading; Body }：Heading 是标题行原文（含日期），Body 是到下一个 "## " 标题为止的
        正文；没有该版本的标题时返回 $null。换行先统一为 LF：tag 中的文件由 git 以 LF 输出，
        工作区是 CRLF；PowerShell 读取 git 输出时把单独的 CR 也当作换行，这里同样处理。
    #>
    param(
        [AllowEmptyString()][AllowNull()][string]$Text,
        [Parameter(Mandatory = $true)][string]$Version
    )

    $heading = $null
    $body = New-Object System.Collections.Generic.List[string]
    foreach ($line in (([string]$Text) -replace "`r`n?", "`n") -split "`n") {
        if ($line -match '^##\s*\[([^\]]+)\]') {
            if ($null -ne $heading) { break }
            if ($Matches[1] -eq $Version) { $heading = $line.Trim() }
            continue
        }
        if ($null -ne $heading) { $body.Add($line.TrimEnd()) }
    }
    if ($null -eq $heading) { return $null }
    return [ordered]@{ Heading = $heading; Body = ($body -join "`n").Trim() }
}

function Get-ReleasedChangelogSectionChange {
    <#
    .SYNOPSIS
        已发布段落是否被改动 / How a released section differs from what its tag recorded.
    .DESCRIPTION
        $Tagged 是 vX.Y.Z（或 vX.Y.Z-beta.N）tag 中的 CHANGELOG.md，$Working 是工作区中的。tag 中没有这一段时返回
        $null（该版本发布时没有段落，无可保护）；否则工作区中的同名段落必须存在，标题行（含日期）
        与正文都与 tag 逐字一致，不一致时返回说明，一致时返回 $null。工作区中缺少该段落——被删除，
        或标题被改成了别的版本号——同样算作改动。
    #>
    param(
        [AllowEmptyString()][AllowNull()][string]$Tagged,
        [AllowEmptyString()][AllowNull()][string]$Working,
        [Parameter(Mandatory = $true)][string]$Version
    )

    $released = Get-ChangelogSection -Text $Tagged -Version $Version
    if ($null -eq $released) { return $null }
    $current = Get-ChangelogSection -Text $Working -Version $Version
    if ($null -eq $current) {
        return ("工作区中没有 ## [{0}] 段落（被删除或标题被改名）" -f $Version)
    }
    if ($current.Heading -cne $released.Heading) {
        return ("标题行由「{0}」改成了「{1}」" -f $released.Heading, $current.Heading)
    }
    if ($current.Body -cne $released.Body) {
        return ("## [{0}] 的正文与 tag 中的不一致" -f $Version)
    }
    return $null
}

function Get-ReleasedChangelogTagVersion {
    <#
    .SYNOPSIS
        tag 对应的已发布版本号 / The version a published tag protects; $null for any other tag.
    .DESCRIPTION
        正式版 tag（v1.9.0）与先行版 tag（v1.9.1-beta.1）都算：先行版现在以自己的
        "## [X.Y.Z-beta.N] - 日期" 段落发布在空的 [Unreleased] 之下，tag 与 GitHub 预发布都由这段文字生成，
        发布后同样不能再改（审计 2026-11-20 N2-3）。该 tag 中的 CHANGELOG 没有这一段时（旧流程的
        先行版，条目还在 [Unreleased] 下），Get-ReleasedChangelogSectionChange 返回 $null，无可保护。
    #>
    param([AllowEmptyString()][AllowNull()][string]$Tag)

    if ([string]::IsNullOrWhiteSpace($Tag)) { return $null }
    $match = [regex]::Match($Tag.Trim(), '^v(\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)$')
    if (-not $match.Success) { return $null }
    return $match.Groups[1].Value
}

function Read-CommittedFileText {
    <#
    .SYNOPSIS
        提交中一个文件的文字 / The text of one file as a commit holds it.
    .DESCRIPTION
        返回 @{ Text; Present; Problem }。提交中有这个文件时 Text 是其内容（各行以 LF 相连），Present 为 $true；
        没有这个文件时 Text 为空串、Present 为 $false，这不是错误。找不到 git 或命令失败时 Problem 说明原因。
        git 以 UTF-8 输出，而 PowerShell 按控制台代码页解码（中文 Windows 为 GBK），因此读取时临时改用 UTF-8。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$RepoRoot,
        [Parameter(Mandatory = $true)][string]$Commit,
        [Parameter(Mandatory = $true)][string]$Path
    )

    $result = [ordered]@{ Text = ''; Present = $false; Problem = $null }
    if (-not (Get-Command git -CommandType Application -ErrorAction SilentlyContinue)) {
        $result.Problem = '找不到 git'
        return $result
    }
    $listed = @(& git -C $RepoRoot ls-tree --name-only $Commit -- $Path 2>$null)
    if ($LASTEXITCODE -ne 0) {
        $result.Problem = ("git ls-tree {0} 失败（退出码 {1}）" -f $Commit, $LASTEXITCODE)
        return $result
    }
    if ($listed.Count -eq 0) { return $result }
    $previousEncoding = [Console]::OutputEncoding
    try {
        [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false
        $lines = @(& git -C $RepoRoot show ("{0}:{1}" -f $Commit, $Path) 2>$null)
        $exitCode = $LASTEXITCODE
    }
    finally { [Console]::OutputEncoding = $previousEncoding }
    if ($exitCode -ne 0) {
        $result.Problem = ("git show {0}:{1} 失败（退出码 {2}）" -f $Commit, $Path, $exitCode)
        return $result
    }
    $result.Text = $lines -join "`n"
    $result.Present = $true
    return $result
}

function Find-PreviousReleaseCommit {
    param([string]$Version, [string[]]$History)

    foreach ($line in $History) {
        $fields = $line.Split("`t", 2)
        if ($fields.Count -ne 2 -or $fields[1] -cne "chore(release): $Version") { continue }
        # 2026-12-16 确认两次候选均未分发。首个只在本机测试，第二个在完整验证中止。
        # 继续查找后续同号提交。标签、两份已用版本清单和完整验证仍照常检查。
        if ($Version -ceq '1.10.2-beta.1' -and $fields[0] -cin @(
            'd71cf2f982f7ae197303b8635bdcac509b8fe7aa',
            'b490450f09af3a225dc1b95827fda0740358f61e'
        )) {
            continue
        }
        return $fields[0]
    }
    return $null
}

function Get-ReleaseCommitState {
    <#
    .SYNOPSIS
        HEAD 是否为一个版本的发布提交 / What HEAD shows about being the release commit of a version.
    .DESCRIPTION
        返回 @{ Subject; ChangesSection; EarlierCommit; Problem }：
          Subject        HEAD 的标题；
          ChangesSection HEAD 相对于它的第一个父提交写入或改动了 CHANGELOG.md 中 "## [<版本>]" 段落
                         （比较 Get-ChangelogSectionFingerprint；没有父提交时与空文件比较）；
          EarlierCommit  HEAD 之前的历史中除已核实未分发的旧候选外，最早一个标题同为 "chore(release): <版本>" 的提交，没有时为 $null。
        找不到 git 或任一命令失败时 Problem 说明原因，其余字段不可信。
        只看标题不够：空提交 6d080bca 只因标题是 "chore(release): 1.10.1-beta.3" 就被当作发布提交，而真正写入
        这一段落、并已打过验证包的发布提交 1cbf77ea 就在它之下（审计 2026-12-06 M-1）。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$RepoRoot,
        [Parameter(Mandatory = $true)][string]$Version
    )

    $state = [ordered]@{ Subject = $null; ChangesSection = $false; EarlierCommit = $null; Problem = $null }
    if (-not (Get-Command git -CommandType Application -ErrorAction SilentlyContinue)) {
        $state.Problem = '找不到 git'
        return $state
    }
    $subject = @(& git -C $RepoRoot log -1 '--format=%s' 2>$null)
    $commits = @(& git -C $RepoRoot rev-list --parents -n 1 HEAD 2>$null)
    if ($LASTEXITCODE -ne 0 -or $subject.Count -ne 1 -or $commits.Count -ne 1) {
        $state.Problem = ("git 无法说出 HEAD 及其父提交（退出码 {0}）" -f $LASTEXITCODE)
        return $state
    }
    $state.Subject = [string]$subject[0]
    $parent = @(([string]$commits[0]).Split(' ', [StringSplitOptions]::RemoveEmptyEntries) | Select-Object -Skip 1 -First 1)

    $head = Read-CommittedFileText -RepoRoot $RepoRoot -Commit 'HEAD' -Path 'CHANGELOG.md'
    $before = if ($parent.Count -eq 1) {
        Read-CommittedFileText -RepoRoot $RepoRoot -Commit $parent[0] -Path 'CHANGELOG.md'
    } else { [ordered]@{ Text = ''; Present = $false; Problem = $null } }
    $problem = @($head.Problem, $before.Problem) | Where-Object { $_ } | Select-Object -First 1
    if ($problem) {
        $state.Problem = $problem
        return $state
    }
    $written = Get-ChangelogSectionFingerprint -Text $head.Text -Version $Version
    $previous = Get-ChangelogSectionFingerprint -Text $before.Text -Version $Version
    $state.ChangesSection = ($written -cne 'none') -and ($written -cne $previous)

    if ($parent.Count -eq 1) {
        $release = 'chore(release): {0}' -f $Version
        # --grep matches the whole message, so the subject is compared exactly below; --reverse names
        # the first commit that cut this number.
        $listed = @(& git -C $RepoRoot log --reverse '--format=%H%x09%s' --fixed-strings ("--grep={0}" -f $release) $parent[0] 2>$null)
        if ($LASTEXITCODE -ne 0) {
            $state.Problem = ("git log 找不到更早的发布提交（退出码 {0}）" -f $LASTEXITCODE)
            return $state
        }
        $state.EarlierCommit = Find-PreviousReleaseCommit -Version $Version -History $listed
    }
    return $state
}

function Get-ReleaseCommitProblem {
    <#
    .SYNOPSIS
        HEAD 为何不是这个版本的发布提交 / Why HEAD is not the release commit of a version; $null when it is.
    .DESCRIPTION
        $ReleaseCommit 是 Get-ReleaseCommitState 的结果。发布提交须同时满足三条：标题正是
        "chore(release): <版本>"；它写入或改动了这个版本的 CHANGELOG.md 段落（docs/release-checklist.md §9.3：
        发布提交把 [Unreleased] 的条目移入该段落），空提交或只改了别处的提交都不算；它之前的历史中没有另一个
        同标题的提交，一个号只切一次，CI 在发布提交之后失败时改用下一个号（审计 2026-12-06 M-1）。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$Version,
        [AllowNull()]$ReleaseCommit
    )

    $release = 'chore(release): {0}' -f $Version
    if ($null -eq $ReleaseCommit) { return ("无法确认 HEAD 是否为发布提交「{0}」：没有读取 HEAD" -f $release) }
    if ($ReleaseCommit.Problem) {
        return ("无法确认 HEAD 是否为发布提交「{0}」：{1}" -f $release, $ReleaseCommit.Problem)
    }
    if ($ReleaseCommit.Subject -cne $release) {
        $observed = if ([string]::IsNullOrWhiteSpace($ReleaseCommit.Subject)) { '（空）' } else { "「$($ReleaseCommit.Subject)」" }
        return ("HEAD 不是发布提交「{0}」，HEAD 的标题为{1}" -f $release, $observed)
    }
    if (-not $ReleaseCommit.ChangesSection) {
        return ("HEAD 的标题是「{0}」，但它没有写入或改动 CHANGELOG.md 的 ## [{1}] 段落（例如空提交），不是这个版本的发布提交" -f
            $release, $Version)
    }
    if ($ReleaseCommit.EarlierCommit) {
        $earlier = [string]$ReleaseCommit.EarlierCommit
        return ("HEAD 之前已有发布提交「{0}」（{1}）：这个号已经切过一次，不能在其后的提交上再切" -f
            $release, $earlier.Substring(0, [Math]::Min(12, $earlier.Length)))
    }
    return $null
}

function Get-UnsuffixedVersionRefusal {
    <#
    .SYNOPSIS
        正式版本号能否在这次打包中使用 / Why a version without a prerelease label may not be packaged here.
    .DESCRIPTION
        没有先行版后缀的版本号一经交到别人手里就被用掉了：之后真正发布的同号版本不会被当作更新提供
        （审计 2026-11-20 M-2：1.9.1 曾被七个按 -SkipVerify 打出的本地测试包用掉）。因此正式版本号只能在
        HEAD 正是它的发布提交（Get-ReleaseCommitProblem；$ReleaseCommit 是 Get-ReleaseCommitState 的结果）且没有
        -SkipVerify 时打包；其余情况返回拒绝的说明，由 package.ps1 在验证与构建之前停下，除非显式给出
        -AllowUnsuffixedVersion。先行版（带 "-" 后缀）与满足条件的正式版返回 $null。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$Version,
        [switch]$SkipVerify,
        [AllowNull()]$ReleaseCommit
    )

    if ($Version -match '-') { return $null }
    $advice = '测试包请在 Directory.Build.props 中加上 <VersionSuffix>（如 beta.1 或 dev.1）；确需以正式版本号打包时加 -AllowUnsuffixedVersion'
    if ($SkipVerify) {
        return ("版本 {0} 没有先行版后缀，不能与 -SkipVerify 一起打包：正式版本号只用于通过验证的发布构建。{1}" -f
            $Version, $advice)
    }
    $problem = Get-ReleaseCommitProblem -Version $Version -ReleaseCommit $ReleaseCommit
    if ($problem) {
        return ("版本 {0} 没有先行版后缀，只能在它的发布提交上打包：{1}。{2}" -f $Version, $problem, $advice)
    }
    return $null
}

function Get-VersionTagState {
    <#
    .SYNOPSIS
        版本 tag 与 HEAD 各指向哪个提交 / Which commit tag v<Version> and HEAD point at.
    .DESCRIPTION
        返回 @{ Tag; TagCommit; HeadCommit; Problem }。没有这个 tag 时 TagCommit 为 $null；
        找不到 git 或任一命令失败时 Problem 说明原因，两个提交都不可信。
        rev-list 取 tag 所指的提交，轻量 tag 与附注 tag 都一样。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$RepoRoot,
        [Parameter(Mandatory = $true)][string]$Version
    )

    $state = [ordered]@{ Tag = "v$Version"; TagCommit = $null; HeadCommit = $null; Problem = $null }
    if (-not (Get-Command git -CommandType Application -ErrorAction SilentlyContinue)) {
        $state.Problem = '找不到 git'
        return $state
    }

    $head = @(& git -C $RepoRoot rev-parse --verify HEAD 2>$null)
    if ($LASTEXITCODE -ne 0 -or $head.Count -ne 1 -or $head[0] -notmatch '^[0-9a-f]{40}$') {
        $state.Problem = ("git rev-parse HEAD 失败（退出码 {0}）" -f $LASTEXITCODE)
        return $state
    }
    $state.HeadCommit = [string]$head[0]

    $listed = @(& git -C $RepoRoot tag --list $state.Tag 2>$null)
    if ($LASTEXITCODE -ne 0) {
        $state.Problem = ("git tag --list 失败（退出码 {0}）" -f $LASTEXITCODE)
        return $state
    }
    if (@($listed | Where-Object { $_ -ceq $state.Tag }).Count -eq 0) { return $state }

    $tagged = @(& git -C $RepoRoot rev-list -n 1 ("refs/tags/{0}" -f $state.Tag) 2>$null)
    if ($LASTEXITCODE -ne 0 -or $tagged.Count -ne 1 -or $tagged[0] -notmatch '^[0-9a-f]{40}$') {
        $state.Problem = ("无法读取 tag {0} 指向的提交（退出码 {1}）" -f $state.Tag, $LASTEXITCODE)
        return $state
    }
    $state.TagCommit = [string]$tagged[0]
    return $state
}

function Get-ReusedVersionRefusal {
    <#
    .SYNOPSIS
        这个版本号是否已经发过另一份内容 / Why this version may not be packaged again; $null when it may.
    .DESCRIPTION
        一个发出去的版本号（先行版也一样）不再用于另一份内容：已安装旧包的人比较版本号时认为两者相同，
        永远不会被引到重打的包上（审计 2026-11-26 M-2：1.10.0-beta.2、1.9.1-beta.3/4 与 1.9.1 都曾以同一
        版本号重打）。tag v<Version> 已存在且不指向 HEAD 时返回拒绝的说明；git 无法回答时同样拒绝，
        因为无法确认这个号是否已被用掉。没有这个 tag，或 tag 正指向干净的 HEAD 时返回 $null。
        package.ps1 在验证与构建之前停下，除非显式给出 -AllowReusedVersion。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$Version,
        [AllowEmptyString()][AllowNull()][string]$TagCommit,
        [AllowEmptyString()][AllowNull()][string]$HeadCommit,
        [AllowEmptyString()][AllowNull()][string]$Problem,
        [bool]$Dirty = $false
    )

    $advice = '撤回的版本请改用下一个号（如 beta.N 之后用 beta.N+1）；确需以同一版本号重打时加 -AllowReusedVersion'
    if (-not [string]::IsNullOrWhiteSpace($Problem)) {
        return ("无法确认版本 {0} 的 tag v{0} 是否已存在：{1}。{2}" -f $Version, $Problem, $advice)
    }
    if ([string]::IsNullOrWhiteSpace($TagCommit)) { return $null }
    if ($TagCommit -ceq $HeadCommit) {
        if ($Dirty) { return ("版本 {0} 的 tag 已存在，工作区有未提交改动。{1}" -f $Version, $advice) }
        return $null
    }
    $short = { param($commit) if ([string]::IsNullOrWhiteSpace($commit)) { '（未知）' } else { $commit.Substring(0, [Math]::Min(12, $commit.Length)) } }
    return ("版本 {0} 已经发过：tag v{0} 指向 {1}，而 HEAD 是 {2}。同一个版本号不能再打出另一份内容。{3}" -f
        $Version, (& $short $TagCommit), (& $short $HeadCommit), $advice)
}

# A full version as Directory.Build.props writes it, as the first field of a line of
# scripts/released-versions.txt and scripts/released-changelog-sections.txt.
$script:MrTableVersionPattern = '(?<version>\d+\.\d+\.\d+(?:-[0-9A-Za-z][0-9A-Za-z-]*(?:\.[0-9A-Za-z][0-9A-Za-z-]*)*)?)'

# One line of scripts/released-versions.txt: the version, then the commit its package was built
# from - hex, hex with "+dirty", or "unknown" (see that file's header).
$script:MrLedgerLinePattern = '^' + $script:MrTableVersionPattern + '\s+(?<value>[0-9a-f]{7,40}(?:\+dirty)?|unknown)$'

# One line of scripts/released-changelog-sections.txt: the version, then the fingerprint of its
# CHANGELOG.md section (Get-ChangelogSectionFingerprint), or "none" when it had no section.
$script:MrSectionFingerprintLinePattern = '^' + $script:MrTableVersionPattern + '\s+(?<value>[0-9a-f]{64}|none)$'

function ConvertFrom-VersionTableLines {
    <#
    .SYNOPSIS
        解析「键 值」清单的各行 / Parse the lines of a "<key> <value>" table.
    .DESCRIPTION
        返回 @{ Path; Entries; Problem }，Path 即 $Source（文件路径或 "HEAD:<路径>"）。Entries 以每行的键（$Pattern 的
        version 组）为键、value 组为值，按行的顺序排列；空行与 "#" 开头的行跳过。某一行不合 $Pattern 或同一个键
        出现两次时 Problem 说明原因，Entries 不可信。
    #>
    param(
        [AllowEmptyCollection()][AllowNull()][string[]]$Lines,
        [Parameter(Mandatory = $true)][string]$Source,
        [Parameter(Mandatory = $true)][string]$Pattern,
        [Parameter(Mandatory = $true)][string]$Shape
    )

    $table = [ordered]@{ Path = $Source; Entries = [ordered]@{}; Problem = $null }
    $number = 0
    foreach ($raw in $Lines) {
        $number++
        $line = ([string]$raw).Trim()
        if (-not $line -or $line.StartsWith('#')) { continue }
        $match = [regex]::Match($line, $Pattern)
        if (-not $match.Success) {
            $table.Problem = ('{0} 第 {1} 行不是「{2}」：{3}' -f $Source, $number, $Shape, $line)
            return $table
        }
        $key = $match.Groups['version'].Value
        if ($table.Entries.Contains($key)) {
            $table.Problem = ('{0} 第 {1} 行重复登记了 {2}' -f $Source, $number, $key)
            return $table
        }
        $table.Entries[$key] = $match.Groups['value'].Value
    }
    return $table
}

function Read-VersionTable {
    <#
    .SYNOPSIS
        读取「版本号 值」清单 / Read a file of "<version> <value>" lines.
    .DESCRIPTION
        ConvertFrom-VersionTableLines 读取文件 $Path 的结果。文件不存在时 Problem 为 $Missing 填入路径，Entries 不可信。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$Pattern,
        [Parameter(Mandatory = $true)][string]$Shape,
        [Parameter(Mandatory = $true)][string]$Missing
    )

    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        return [ordered]@{ Path = $Path; Entries = [ordered]@{}; Problem = ($Missing -f $Path) }
    }
    return (ConvertFrom-VersionTableLines -Lines ([IO.File]::ReadAllLines($Path, [Text.Encoding]::UTF8)) `
        -Source $Path -Pattern $Pattern -Shape $Shape)
}

$script:MrPolicyRegion = '(?:CN|TC|GLOBAL)'
$script:MrPolicyLinePattern = '^' + $script:MrTableVersionPattern +
    "\s+(?<value>(?:ALL|$script:MrPolicyRegion(?:,$script:MrPolicyRegion)?)\s+(?:NORMAL|SECURITY)(?:\s+(?:UNPUBLISHED|WITHDRAWN))?)$"
$script:MrPolicyShape = '完整版本号 ALL或区服列表 NORMAL或SECURITY [UNPUBLISHED或WITHDRAWN]'
$script:MrLegacyRelease = '1.10.1'
$script:MrPolicyPath = 'scripts/release-update-policy.txt'

function Read-TaggedUpdatePolicies {
    <#
    .SYNOPSIS
        逐个核对正式标签（本次打包的版本除外）与已用版本号清单，从标签提交读取原始策略。只有打包记录不能证明已发布。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$RepoRoot,
        [Parameter(Mandatory = $true)]$Ledger,
        [Parameter(Mandatory = $true)][string]$Version
    )

    if ($Ledger.Problem) { throw $Ledger.Problem }
    # A clean package consumes its number even if its tag is absent locally.
    # Require an explicit historical decision without turning it into a download target.
    $policies = @{}
    foreach ($number in $Ledger.Entries.Keys) {
        if ($number -ne $Version -and $number -notmatch '-' -and
            [version]$number -gt [version]$script:MrLegacyRelease -and
            $Ledger.Entries[$number] -match '^[0-9a-f]{7,40}$') {
            $policies[$number] = $null
        }
    }
    $tags = @(& git -C $RepoRoot tag --list 'v*' 2>$null)
    if ($LASTEXITCODE -ne 0) { throw '无法读取正式版标签。' }
    $path = $script:MrPolicyPath
    foreach ($tag in $tags) {
        $number = Get-ReleasedChangelogTagVersion -Tag $tag
        if (-not $number -or $number -match '-' -or [version]$number -lt [version]$script:MrLegacyRelease) { continue }
        # The version being packaged is not history yet. Its tag may sit on the release commit before
        # the first package run, which is what appends its ledger row; whether the number may be
        # packaged here is Get-ReusedVersionRefusal's and Get-LedgerReuseRefusal's decision, and its
        # policy comes from the working file (review 2026-12-14, follow-up to item 16).
        if ($number -eq $Version) { continue }
        $state = Get-VersionTagState -RepoRoot $RepoRoot -Version $number
        if ($state.Problem -or -not $state.TagCommit) { throw "无法读取 $tag 指向的提交。$($state.Problem)" }
        # A missing line is not a different build: name the line that is missing (review 2026-12-14, item 16).
        if (-not $Ledger.Entries.Contains($number)) {
            throw ("已用版本号清单 {0} 没有登记正式版标签 {1}。确认 {1} 是从这个提交干净构建并发布的之后，把这一行加进清单并提交：{2}" -f
                $Ledger.Path, $tag, (Format-ReleasedVersionLedgerLine -Version $number -Commit $state.TagCommit))
        }
        $recorded = [string]$Ledger.Entries[$number]
        if ($recorded -notmatch '^[0-9a-f]{7,40}$' -or -not $state.TagCommit.StartsWith($recorded, [StringComparison]::Ordinal)) {
            throw "$tag 与已用版本号清单中的干净构建提交不一致：标签指向 $($state.TagCommit)，清单登记的是「$number $recorded」。"
        }
        if ($number -eq $script:MrLegacyRelease) { continue }
        $snapshot = Read-CommittedFileText -RepoRoot $RepoRoot -Commit $state.TagCommit -Path $path
        if ($snapshot.Problem -or -not $snapshot.Present) {
            throw "无法核对 $tag 中的 $path。$($snapshot.Problem)"
        }
        $table = ConvertFrom-VersionTableLines -Lines ($snapshot.Text -split "`n") -Source "${tag}:$path" `
            -Pattern $script:MrPolicyLinePattern -Shape $script:MrPolicyShape
        if ($table.Problem) { throw $table.Problem }
        if (-not $table.Entries.Contains($number) -or @($table.Entries.Keys)[-1] -cne $number) {
            throw "$tag 的更新策略末行没有声明正式版 $number。"
        }
        $policies[$number] = $table.Entries[$number]
    }
    return $policies
}

# The previous tag records the build decision. Only the actual published attachment
# can reveal a security designation supplemented after that build.
function Assert-PublishedUpdateContinuity {
    param(
        [Parameter(Mandatory)][string]$Previous,
        [Parameter(Mandatory)][string]$Commit,
        [Parameter(Mandatory)][System.Collections.IDictionary]$Policy,
        [string]$MetadataPath
    )

    if (-not $MetadataPath -or -not (Test-Path -LiteralPath $MetadataPath -PathType Leaf)) {
        throw "请通过 -PreviousUpdateMetadata 提供上次正式发布 v$Previous 的 UPDATE-METADATA.json 原件。"
    }
    $file = Get-Item -LiteralPath $MetadataPath
    if ($file.Length -gt 16KB) { throw '上一版更新清单过大。' }
    $raw = [IO.File]::ReadAllText($file.FullName, [Text.UTF8Encoding]::new($false, $true))
    $document = [System.Text.Json.JsonDocument]::Parse($raw)
    try {
        # ConvertFrom-Json silently keeps the last of duplicate properties.
        $root = $document.RootElement
        $targets = $root.GetProperty('update_policy')
        foreach ($element in $root, $targets) {
            $seen = @{}
            foreach ($field in $element.EnumerateObject()) {
                if ($seen.ContainsKey($field.Name)) { throw "上一版更新清单含重复字段 $($field.Name)。" }
                $seen[$field.Name] = $true
            }
        }
        if ($root.GetProperty('product').GetString() -cne 'MentorRecorder' -or
            $root.GetProperty('version').GetString() -cne $Previous -or
            $root.GetProperty('source_commit').GetString() -cne $Commit -or
            $root.GetProperty('prerelease').GetBoolean() -or
            $root.GetProperty('source_worktree_dirty').GetBoolean() -or
            -not $root.GetProperty('public_distribution_ready').GetBoolean()) {
            throw "上一版更新清单与 v$Previous 的正式发布来源不一致。"
        }
        $all = $targets.GetProperty('all').GetString()
        $latest = $false
        foreach ($key in 'all', 'CN', 'TC', 'GLOBAL', 'security') {
            $item = $targets.GetProperty($key)
            if ($key -eq 'security' -and $item.ValueKind -eq 'Null') { continue }
            $value = $item.GetString()
            if ($value -cnotmatch '^[0-9]{1,6}\.[0-9]{1,6}\.[0-9]{1,6}\z' -or
                [version]$value -gt [version]$Previous -or
                ($key -eq 'security' -and [version]$value -gt [version]$all) -or
                ($key -ne 'security' -and [version]$value -lt [version]$all)) {
                throw "上一版清单的 $key 目标不合法。"
            }
            if ($key -ne 'security' -and $value -ceq $Previous) { $latest = $true }
            if (-not $Policy[$key] -or [version]$Policy[$key] -lt [version]$value) {
                throw "不能降低已发布的 $key 目标 $value。安全补发须升版并声明 ALL SECURITY。"
            }
        }
        if (-not $latest) { throw "上一版更新清单未覆盖 v$Previous。" }
    } finally {
        $document.Dispose()
    }
}

# Create only the two standalone release assets. Never change the provenance
# document in the installer or zip. The legacy mirror skips a tag whose version differs.
function Write-ReleaseUpdateAssets {
    param([string]$BuildMetadataPath, [string]$Directory)

    if ((Get-Item -LiteralPath $BuildMetadataPath).Length -gt 16KB) { throw '更新清单超过客户端 16 KiB 上限。' }
    $build = Get-Content -LiteralPath $BuildMetadataPath -Raw -Encoding utf8 | ConvertFrom-Json
    if (-not $build.public_distribution_ready -or $build.prerelease -or -not $build.update_policy.all) {
        throw '仅允许为通过发布检查的正式版生成更新附件。'
    }
    New-Item -ItemType Directory -Path $Directory -ErrorAction Stop | Out-Null
    $current = Join-Path $Directory 'UPDATE-METADATA.json'
    $legacy = Join-Path $Directory 'BUILD-METADATA.json'
    [IO.File]::Copy($BuildMetadataPath, $current)
    if ($build.version -ceq $build.update_policy.all) {
        [IO.File]::Copy($current, $legacy)
    } else {
        $compat = @{ version = $build.update_policy.all } | ConvertTo-Json -Compress
        $stream = [IO.File]::Open($legacy, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
        try { $stream.Write([Text.Encoding]::UTF8.GetBytes($compat)) } finally { $stream.Dispose() }
    }
}

function Read-ReleaseUpdatePolicy {
    <#
    .SYNOPSIS
        按发布顺序累积各区正式版本。先行版必须声明范围及等级，但不推进正式目标。
        仅允许 -SkipVerify 的本地包缺少本版声明，此时返回 $null，不写入更新策略。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$Version,
        [System.Collections.IDictionary]$TaggedPolicies,
        [ref]$PreviousPublished,
        [switch]$SkipVerify
    )

    $table = Read-VersionTable -Path $Path -Pattern $script:MrPolicyLinePattern -Shape $script:MrPolicyShape `
        -Missing '找不到更新策略清单 {0}'
    if ($table.Problem) { throw $table.Problem }
    if ($Version -cnotin $table.Entries.Keys) {
        if ($SkipVerify) { return $null }
        throw "$Path 未为 $Version 明确指定更新范围和等级。"
    }

    $policy = [ordered]@{ all = $null; CN = $null; TC = $null; GLOBAL = $null; security = $null }
    $legacy = $script:MrLegacyRelease
    if ($null -ne $TaggedPolicies) {
        foreach ($number in $TaggedPolicies.Keys) {
            if ($null -eq $TaggedPolicies[$number]) {
                if (-not $table.Entries.Contains($number)) {
                    throw "$Path 缺少已打包正式版 $number 的历史策略。请同步标签并明确其发布状态。"
                }
                continue
            }
            if (($table.Entries[$number] -creplace '\s+WITHDRAWN$', '') -cne $TaggedPolicies[$number]) {
                throw "$Path 中正式版 $number 的策略与 v$number 标签不一致。"
            }
        }
    }
    $lastStable = $null
    $previous = $null
    $withdrawn = @{ security = $null }
    foreach ($number in $table.Entries.Keys) {
        $scope, $level, $status = $table.Entries[$number] -split '\s+'
        if (-not $lastStable -and ($number -cne $legacy -or $scope -cne 'ALL' -or $level -cne 'NORMAL')) {
            throw "$Path 必须保留旧版基线 $legacy ALL NORMAL。"
        }
        $regions = $scope.Split(',')
        if ($regions.Count -eq 2 -and $regions[0] -eq $regions[1]) {
            throw "$Path 中 $number 重复指定了同一区服。"
        }
        if ($level -eq 'SECURITY' -and $scope -ne 'ALL') {
            throw "$Path 中 $number 的 SECURITY 更新必须面向 ALL。"
        }
        # Match Collector UpdateVersion.StablePattern and compare numeric components, including 9 -> 10.
        $prefix = Get-NormalizedVersion $number
        if ($prefix -notmatch '^[0-9]{1,6}\.[0-9]{1,6}\.[0-9]{1,6}$' -or
            ($lastStable -and [version]$prefix -le [version]$lastStable)) {
            throw "$Path 中 $number 的版本号无效或未超过上个正式版 $lastStable。"
        }
        if ($number -eq $prefix -and $number -ne $Version -and $number -ne $legacy -and $status -ne 'UNPUBLISHED') {
            $previous = $number
        }
        if ($status) {
            if ($number -eq $Version -or $number -eq $legacy -or $number -ne $prefix) {
                throw "$Path 中只有历史正式版可标记为 $status。"
            }
            if ($status -eq 'WITHDRAWN') {
                foreach ($target in $regions) { $withdrawn[$target] = $number }
                if ($level -eq 'SECURITY') { $withdrawn.security = $number }
            }
            $lastStable = $number
            continue
        }
        if ($number -ne $prefix) { continue }
        if ($number -ne $Version -and $number -ne $legacy -and
            $null -ne $TaggedPolicies -and -not $TaggedPolicies[$number]) {
            throw "$Path 中正式版 $number 缺少 v$number 标签，不能作为更新目标。请同步标签或标明未发布、已撤回。"
        }
        if ($scope -eq 'ALL') {
            $policy.all = $number
            $regions = 'CN', 'TC', 'GLOBAL'
            if ($level -eq 'SECURITY') { $policy.security = $number }
        }
        foreach ($target in $regions) { $policy[$target] = $number }
        $lastStable = $number
    }
    if (@($table.Entries.Keys)[-1] -cne $Version) {
        throw "$Path 最后一行策略必须对应本次打包的 $Version。"
    }
    # Existing clients reject the entire response if even one target goes backwards.
    if ($withdrawn.security -and (-not $policy.security -or [version]$policy.security -le [version]$withdrawn.security)) {
        throw "安全版本 $($withdrawn.security) 已撤回，需要后续 ALL SECURITY 版本接替。"
    }
    foreach ($target in 'ALL', 'CN', 'TC', 'GLOBAL') {
        if ($withdrawn[$target] -and [version]$policy[$target] -le [version]$withdrawn[$target]) {
            throw "版本 $($withdrawn[$target]) 已撤回，需要后续覆盖 $target 的正式版接替。"
        }
    }
    if ($policy.all -eq $legacy -and ($policy.CN -ne $legacy -or $policy.TC -ne $legacy -or $policy.GLOBAL -ne $legacy)) {
        throw "$Path 中首个支持区服更新的可用正式版必须面向 ALL。"
    }
    if ($null -ne $PreviousPublished) { $PreviousPublished.Value = $previous }
    return $policy
}

function Get-UncommittedUpdatePolicyRefusal {
    <#
    .SYNOPSIS
        更新策略是否就是源码提交中的那一份 / Why the working policy is not the one $Commit holds; $null when it is.
    .DESCRIPTION
        BUILD-METADATA.json 把 update_policy 与 source_commit 写在一起，因此验证包只能采用 $Commit 中已提交的
        scripts/release-update-policy.txt：文件未提交（含未跟踪）或工作区内容与提交不同时返回拒绝的说明，
        $Commit 不是 40 位提交号或 git 无法回答时同样拒绝（审查 2026-12-14 第 17 项）。比较按行进行，不计换行方式与 BOM。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$RepoRoot,
        [AllowEmptyString()][AllowNull()][string]$Commit
    )

    $path = $script:MrPolicyPath
    $advice = '验证包只采用已提交的更新策略，BUILD-METADATA.json 的 update_policy 才能与 source_commit 对应。'
    if ($Commit -notmatch '^[0-9a-f]{40}$') { return "无法确定源码提交，不能确认 $path 已提交。$advice" }
    $short = $Commit.Substring(0, 12)
    $committed = Read-CommittedFileText -RepoRoot $RepoRoot -Commit $Commit -Path $path
    if ($committed.Problem) { return "无法读取源码提交 $short 中的 ${path}：$($committed.Problem)" }
    if (-not $committed.Present) { return "$path 没有提交到源码提交 $short。$advice 请先提交这份文件。" }
    $working = Join-Path $RepoRoot $path
    if (-not (Test-Path -LiteralPath $working -PathType Leaf)) {
        return "工作区中没有 $path，而源码提交 $short 中有它。$advice 请先还原这份文件。"
    }
    $text = [IO.File]::ReadAllLines($working, [Text.Encoding]::UTF8) -join "`n"
    if ($text -cne $committed.Text.TrimStart([char]0xFEFF)) {
        return "$path 有未提交的改动，与源码提交 $short 中的不同。$advice 请先提交或还原这份文件。"
    }
    return $null
}

function Get-ReleasedVersionLedgerPath {
    <#
    .SYNOPSIS
        已用版本号清单的位置 / Where the ledger of spent version numbers lives.
    #>
    param([Parameter(Mandatory = $true)][string]$RepoRoot)

    return (Join-Path $RepoRoot 'scripts/released-versions.txt')
}

function Read-ReleasedVersionLedger {
    <#
    .SYNOPSIS
        读取已用版本号清单 / Read scripts/released-versions.txt.
    .DESCRIPTION
        返回 @{ Path; Entries; Problem }。Entries 以版本号为键、记录的提交为值，按文件顺序排列。
        文件不存在、某一行格式不对或同一版本出现两次时 Problem 说明原因，Entries 不可信：
        本地 tag 可能缺失或被删（审计 2026-12-02 M-3），这份清单是判断一个号是否已用掉的另一来源，
        读不出时只能当作“无法确认”，绝不能当作“没有用过”。
    #>
    param([Parameter(Mandatory = $true)][string]$Path)

    return (Read-VersionTable -Path $Path -Pattern $script:MrLedgerLinePattern -Shape '版本号 提交' `
        -Missing '找不到已用版本号清单 {0}')
}

function Read-CommittedReleasedVersionLedger {
    <#
    .SYNOPSIS
        读取 HEAD 中的已用版本号清单 / Read scripts/released-versions.txt as HEAD holds it.
    .DESCRIPTION
        返回与 Read-ReleasedVersionLedger 相同形状的 @{ Path; Entries; Problem }，Path 为
        "HEAD:scripts/released-versions.txt"。HEAD 中没有这个文件时 Entries 为空（没有已提交的行需要保留）；
        git 无法回答或某一行格式不对时 Problem 说明原因。
    #>
    param([Parameter(Mandatory = $true)][string]$RepoRoot)

    $source = 'HEAD:scripts/released-versions.txt'
    $committed = Read-CommittedFileText -RepoRoot $RepoRoot -Commit 'HEAD' -Path 'scripts/released-versions.txt'
    if ($committed.Problem) {
        return [ordered]@{ Path = $source; Entries = [ordered]@{}; Problem = $committed.Problem }
    }
    return (ConvertFrom-VersionTableLines -Lines ($committed.Text -split "`n") -Source $source `
        -Pattern $script:MrLedgerLinePattern -Shape '版本号 提交')
}

function Get-LedgerRemovalRefusal {
    <#
    .SYNOPSIS
        已提交的清单行是否被删改 / Why the working ledger has lost a committed line; $null when it keeps them all.
    .DESCRIPTION
        $Ledger 是工作区的清单（Read-ReleasedVersionLedger），$Committed 是 HEAD 中的（Read-CommittedReleasedVersionLedger）。
        工作区对这份清单的改动不算未提交改动（Get-SourceTreeState），所以一行被删去或改掉时没有别的检查会察觉，
        那个号就能再打出另一份内容（审计 2026-12-06 M-1：1.10.1-beta.3 的一行在第二次打包前已不在）。因此 HEAD 中的
        每一行都必须原样留在工作区，工作区只能在其后追加。HEAD 中的清单读不出时同样拒绝；工作区的清单读不出时
        返回 $null，由 Get-LedgerReuseRefusal 报告。
    #>
    param(
        [AllowNull()]$Ledger,
        [AllowNull()]$Committed
    )

    $advice = '清单中的行一律不删除、不修改，请恢复 HEAD 中的这些行；确需在此状态下打包时加 -AllowReusedVersion'
    if ($null -eq $Committed -or $Committed.Problem) {
        $reason = if ($null -eq $Committed) { '没有读取' } else { $Committed.Problem }
        return ("无法核对已提交的已用版本号清单（HEAD:scripts/released-versions.txt）：{0}。{1}" -f $reason, $advice)
    }
    if ($null -eq $Ledger -or $Ledger.Problem) { return $null }
    $lost = @(foreach ($version in $Committed.Entries.Keys) {
        $recorded = [string]$Committed.Entries[$version]
        if (-not $Ledger.Entries.Contains($version)) { '{0} {1}（已删除）' -f $version, $recorded }
        elseif ([string]$Ledger.Entries[$version] -cne $recorded) {
            '{0} {1}（改成了 {2}）' -f $version, $recorded, $Ledger.Entries[$version]
        }
    })
    if ($lost.Count -eq 0) { return $null }
    return ("scripts/released-versions.txt 删去或改动了已提交的行：{0}。{1}" -f ($lost -join '；'), $advice)
}

# The clone's own record of verified packages, beside the repository's git files. A checkout, stash,
# reset or amend never touches it, so the line a verified package wrote survives when the uncommitted
# line in scripts/released-versions.txt is lost (audit 2026-12-06, RV-T1).
$script:MrLocalLedgerName = 'mentor-recorder-released-versions.txt'

function Read-LocalReleasedVersionLedger {
    <#
    .SYNOPSIS
        读取本机的已打包版本记录 / Read the clone's record of verified packages in its git directory.
    .DESCRIPTION
        文件位于 `git rev-parse --git-common-dir` 之下（各 worktree 共用同一份），名为
        mentor-recorder-released-versions.txt，格式与 scripts/released-versions.txt 相同。返回同形状的
        @{ Path; Entries; Problem }。scripts/released-versions.txt 中打包追加的那一行在提交之前可能被
        checkout、stash、reset 丢掉，发布提交随后可以被改写或重切，清单里就没有任何东西挡住同号的第二份内容
        （审计 2026-12-06 RV-T1）；这份记录不在工作区中，不受这些操作影响。文件不存在时 Entries 为空（本机
        还没有打过验证包），不是错误；git 说不出它的目录或某一行格式不对时 Problem 说明原因。
    #>
    param([Parameter(Mandatory = $true)][string]$RepoRoot)

    $placeholder = Join-Path '<git 目录>' $script:MrLocalLedgerName
    if (-not (Get-Command git -CommandType Application -ErrorAction SilentlyContinue)) {
        return [ordered]@{ Path = $placeholder; Entries = [ordered]@{}; Problem = '找不到 git，读不出本机的已打包版本记录' }
    }
    # git prints the path as UTF-8; PowerShell decodes with the console code page (GBK on a Chinese
    # Windows), and this repository's own path is not ASCII.
    $previousEncoding = [Console]::OutputEncoding
    try {
        [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false
        $directory = @(& git -C $RepoRoot rev-parse --git-common-dir 2>$null)
        $exitCode = $LASTEXITCODE
    }
    finally { [Console]::OutputEncoding = $previousEncoding }
    if ($exitCode -ne 0 -or $directory.Count -ne 1 -or [string]::IsNullOrWhiteSpace($directory[0])) {
        return [ordered]@{ Path = $placeholder; Entries = [ordered]@{}
            Problem = ("git rev-parse --git-common-dir 失败（退出码 {0}），读不出本机的已打包版本记录" -f $exitCode) }
    }
    $common = [string]$directory[0]
    if (-not [IO.Path]::IsPathRooted($common)) { $common = Join-Path $RepoRoot $common }
    $path = Join-Path ([IO.Path]::GetFullPath($common)) $script:MrLocalLedgerName
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        return [ordered]@{ Path = $path; Entries = [ordered]@{}; Problem = $null }
    }
    return (Read-VersionTable -Path $path -Pattern $script:MrLedgerLinePattern -Shape '版本号 提交' `
        -Missing '找不到本机的已打包版本记录 {0}')
}

function Add-LocalReleasedVersionLedgerEntry {
    <#
    .SYNOPSIS
        把一次验证打包记入本机记录 / Append "<version> <commit>" to the clone's record of verified packages.
    .DESCRIPTION
        与 Add-ReleasedVersionLedgerEntry 同一规则（只追加；同一版本以另一提交记有时不改写并返回说明），
        文件不存在时先建立并写入说明头。成功时返回 $null，否则返回原因。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$RepoRoot,
        [Parameter(Mandatory = $true)][string]$Version,
        [AllowEmptyString()][AllowNull()][string]$Commit,
        [bool]$Dirty = $false
    )

    $ledger = Read-LocalReleasedVersionLedger -RepoRoot $RepoRoot
    if ($ledger.Problem) { return $ledger.Problem }
    if (-not (Test-Path -LiteralPath $ledger.Path -PathType Leaf)) {
        $header = @(
            '# Mentor Recorder: version numbers this clone packaged with verification (scripts/package.ps1).',
            '# Same format as scripts/released-versions.txt. Kept in the git directory so that a lost,',
            '# uncommitted line of that file cannot erase the record (audit 2026-12-06, RV-T1).',
            '# Never delete or edit a line.') -join "`r`n"
        [IO.File]::WriteAllText($ledger.Path, $header + "`r`n", (New-Object System.Text.UTF8Encoding $false))
    }
    return (Add-ReleasedVersionLedgerEntry -Path $ledger.Path -Version $Version -Commit $Commit -Dirty $Dirty)
}

function Get-LocalLedgerLinesMissingFromWorkingLedger {
    <#
    .SYNOPSIS
        本机记录有而工作区清单没有的行 / Lines of the clone's record that scripts/released-versions.txt lacks.
    .DESCRIPTION
        $Local 是 Read-LocalReleasedVersionLedger 的结果，$Ledger 是工作区的清单。返回 "<版本号> <提交>" 形式的
        行（按本机记录的顺序）；任一方读不出时返回空：读不出的一方由各自的检查报告。这些行应当恢复到清单中并提交。
    #>
    param(
        [AllowNull()]$Local,
        [AllowNull()]$Ledger
    )

    if ($null -eq $Local -or $Local.Problem -or $null -eq $Ledger -or $Ledger.Problem) { return @() }
    return @(foreach ($version in $Local.Entries.Keys) {
        if (-not $Ledger.Entries.Contains($version)) { '{0} {1}' -f $version, $Local.Entries[$version] }
    })
}

function Get-RewrittenCommitMapPath {
    <#
    .SYNOPSIS
        改写前后提交对照表的位置 / Where the map of commits renamed by the 2026-12-04 history rewrite lives.
    #>
    param([Parameter(Mandatory = $true)][string]$RepoRoot)

    return (Join-Path $RepoRoot 'scripts/rewritten-commits.txt')
}

function Read-RewrittenCommitMap {
    <#
    .SYNOPSIS
        读取改写前后提交对照表 / Read scripts/rewritten-commits.txt.
    .DESCRIPTION
        返回 @{ Path; Entries; Problem }，Entries 以改写前的 40 位提交号为键、同一棵树的改写后提交为值。
        文件不存在、某一行格式不对或同一个旧提交出现两次时 Problem 说明原因，Entries 不可信。
    #>
    param([Parameter(Mandatory = $true)][string]$Path)

    return (Read-VersionTable -Path $Path -Pattern '^(?<version>[0-9a-f]{40})\s+(?<value>[0-9a-f]{40})$' `
        -Shape '改写前提交 改写后提交' -Missing '找不到改写前后提交对照表 {0}')
}

function Resolve-RewrittenCommit {
    <#
    .SYNOPSIS
        改写后的提交 / The commit that now holds the tree of a pre-rewrite commit; $null when the map does not name it.
    .DESCRIPTION
        $Commit 可以是 7 到 40 位的提交号前缀，须恰好对应 $Map 中的一个旧提交。$Map 为 $null 或读不出时返回 $null。
    #>
    param(
        [AllowEmptyString()][AllowNull()][string]$Commit,
        [AllowNull()]$Map
    )

    if ($null -eq $Map -or $Map.Problem -or $Commit -notmatch '^[0-9a-f]{7,40}$') { return $null }
    $found = @($Map.Entries.Keys | Where-Object { $_.StartsWith($Commit, [StringComparison]::Ordinal) })
    if ($found.Count -ne 1) { return $null }
    return [string]$Map.Entries[$found[0]]
}

function Get-ReleasedChangelogFingerprintPath {
    <#
    .SYNOPSIS
        已冻结段落指纹清单的位置 / Where the fingerprints of the frozen CHANGELOG sections live.
    #>
    param([Parameter(Mandatory = $true)][string]$RepoRoot)

    return (Join-Path $RepoRoot 'scripts/released-changelog-sections.txt')
}

function Read-ReleasedChangelogFingerprints {
    <#
    .SYNOPSIS
        读取已冻结段落的指纹 / Read scripts/released-changelog-sections.txt.
    .DESCRIPTION
        返回 @{ Path; Entries; Problem }，Entries 以版本号为键、段落指纹（或 "none"）为值。与已用版本号清单一样
        读不出即失败：这份清单记的是清单建立时（2026-12-03）各已发布段落的文字，那些段落许多在打包之后、
        有守卫之前改过，没有任何提交保存着这份文字（审计 2026-12-02 H-1）。
    #>
    param([Parameter(Mandatory = $true)][string]$Path)

    return (Read-VersionTable -Path $Path -Pattern $script:MrSectionFingerprintLinePattern -Shape '版本号 段落指纹' `
        -Missing '找不到已冻结段落的指纹清单 {0}')
}

function Get-ChangelogSectionFingerprint {
    <#
    .SYNOPSIS
        一个版本段落的指纹 / The SHA-256 of one version's CHANGELOG section; "none" without one.
    .DESCRIPTION
        对 Get-ChangelogSection 取出的标题行（含日期）与正文——换行已统一为 LF、行尾空白已去掉——以 LF 相连，
        取其 UTF-8 编码的 SHA-256，小写十六进制。因此工作区的 CRLF 与 git 输出的 LF 得到同一个指纹，
        而标题或正文的任何改动都会改变它。没有该版本的段落时返回 "none"。
    #>
    param(
        [AllowEmptyString()][AllowNull()][string]$Text,
        [Parameter(Mandatory = $true)][string]$Version
    )

    $section = Get-ChangelogSection -Text $Text -Version $Version
    if ($null -eq $section) { return 'none' }
    $bytes = [Text.Encoding]::UTF8.GetBytes($section.Heading + "`n" + $section.Body)
    return ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes))).ToLowerInvariant()
}

function Get-FrozenChangelogSectionChange {
    <#
    .SYNOPSIS
        已冻结的段落是否被改动 / How a section differs from the text frozen in scripts/released-changelog-sections.txt.
    .DESCRIPTION
        $Fingerprint 是清单中记的指纹。为 "none"（冻结时没有自己的段落）时无可保护，返回 $null；否则工作区中
        该版本的段落必须存在且指纹相同，不同时返回说明。
    #>
    param(
        [AllowEmptyString()][AllowNull()][string]$Working,
        [Parameter(Mandatory = $true)][string]$Version,
        [Parameter(Mandatory = $true)][string]$Fingerprint
    )

    if ($Fingerprint -ceq 'none') { return $null }
    $current = Get-ChangelogSectionFingerprint -Text $Working -Version $Version
    if ($current -ceq $Fingerprint) { return $null }
    if ($current -ceq 'none') {
        return ("工作区中没有 ## [{0}] 段落（被删除或标题被改名）" -f $Version)
    }
    return ("## [{0}] 的标题行或正文与冻结时的不一致" -f $Version)
}

function Get-LedgerReuseRefusal {
    <#
    .SYNOPSIS
        清单中的版本号能否再打包 / Why a version the ledger lists may not be packaged here; $null when it may.
    .DESCRIPTION
        与 Get-ReusedVersionRefusal 同一规则，但以 scripts/released-versions.txt 为据，不依赖本地 tag：
        交给他人的测试包和从未打 tag 的先行版同样会用掉版本号，而本地 tag 可能缺失或被删除
        （审计 2026-12-02 M-1、M-3）。清单中没有这个版本时返回 $null；记录为 "+dirty" 或 "unknown" 的版本
        无法从任何提交重现，一律拒绝；否则只有 HEAD 正是记录的提交且工作区干净时才放行。2026-12-04 的历史改写
        换掉了全部提交号而树不变，改写前写下的行仍记着旧提交：$Rewritten（Read-RewrittenCommitMap）把它对应到
        同一棵树的新提交，HEAD 是那个新提交时同样放行（审计 2026-12-06 M-3、P-2）。清单读不出、或 git 无法说出
        HEAD 时同样拒绝。package.ps1 在验证与构建之前停下，除非显式给出 -AllowReusedVersion。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$Version,
        [AllowNull()]$Ledger,
        [AllowEmptyString()][AllowNull()][string]$HeadCommit,
        [bool]$Dirty = $false,
        [AllowEmptyString()][AllowNull()][string]$Problem,
        [AllowNull()]$Rewritten
    )

    $advice = '撤回的版本请改用下一个号（如 beta.N 之后用 beta.N+1）；确需以同一版本号重打时加 -AllowReusedVersion'
    if ($null -eq $Ledger) {
        return ("无法确认版本 {0} 是否已经发过：没有读取已用版本号清单。{1}" -f $Version, $advice)
    }
    if ($Ledger.Problem) {
        return ("无法确认版本 {0} 是否已经发过：{1}。{2}" -f $Version, $Ledger.Problem, $advice)
    }
    if (-not $Ledger.Entries.Contains($Version)) { return $null }
    $recorded = [string]$Ledger.Entries[$Version]
    $source = Split-Path -Leaf $Ledger.Path
    if ($recorded -ceq 'unknown' -or $recorded.EndsWith('+dirty')) {
        return ("版本 {0} 已经发过（{1} 记为 {2}），那份内容不在任何提交中，这个号不能再用。{3}" -f
            $Version, $source, $recorded, $advice)
    }
    if (-not [string]::IsNullOrWhiteSpace($Problem) -or [string]::IsNullOrWhiteSpace($HeadCommit)) {
        $reason = if ([string]::IsNullOrWhiteSpace($Problem)) { 'git 没有说出 HEAD' } else { $Problem }
        return ("版本 {0} 已经从 {1} 发过（{2}），无法确认 HEAD 是否正是那个提交：{3}。{4}" -f
            $Version, $recorded, $source, $reason, $advice)
    }
    if (-not $HeadCommit.StartsWith($recorded, [StringComparison]::Ordinal) -and
        (Resolve-RewrittenCommit -Commit $recorded -Map $Rewritten) -cne $HeadCommit) {
        $mapNote = if ($null -ne $Rewritten -and $Rewritten.Problem) { '（改写前后提交对照表读不出：{0}）' -f $Rewritten.Problem } else { '' }
        return ("版本 {0} 已经发过：{1} 记为 {2}，而 HEAD 是 {3}{4}。同一个版本号不能再打出另一份内容。{5}" -f
            $Version, $source, $recorded, $HeadCommit.Substring(0, [Math]::Min(12, $HeadCommit.Length)), $mapNote, $advice)
    }
    if ($Dirty) {
        return ("版本 {0} 已经从 {1} 发过，工作区有未提交改动。{2}" -f $Version, $recorded, $advice)
    }
    return $null
}

function Get-PrereleaseSourceRefusal {
    <#
    .SYNOPSIS
        先行版能否在这次打包中使用 / Why a prerelease may not be packaged here; $null when it may.
    .DESCRIPTION
        通过验证的先行版包只从它自己的发布提交打出（Get-ReleaseCommitProblem；$ReleaseCommit 是
        Get-ReleaseCommitState 的结果）：那个提交是这个号对应内容的记录，打包成功后号码连同提交记入
        scripts/released-versions.txt（审计 2026-12-02 M-1）。标题相同的空提交或后补的第二个发布提交都不算
        （审计 2026-12-06 M-1）。-SkipVerify 的急用测试包不受此限（先打包给测试者的习惯照旧），但它用掉的号由
        package.ps1 在结束时醒目提示。正式版（无后缀）由 Get-UnsuffixedVersionRefusal 处理，这里返回 $null。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$Version,
        [switch]$SkipVerify,
        [AllowNull()]$ReleaseCommit
    )

    if ($Version -notmatch '-') { return $null }
    if ($SkipVerify) { return $null }
    $problem = Get-ReleaseCommitProblem -Version $Version -ReleaseCommit $ReleaseCommit
    if (-not $problem) { return $null }
    return (("先行版 {0} 的验证构建只能在它自己的发布提交上打包：{1}。" +
             "请先提交「chore(release): {0}」，只改版本号、CHANGELOG.md 与展示文件（docs/release-checklist.md §9.3）；" +
             "这个号已经切过时改用下一个号；只给测试者的急用包请加 -SkipVerify。") -f
        $Version, $problem)
}

function Format-ReleasedVersionLedgerLine {
    <#
    .SYNOPSIS
        已用版本号清单中的一行 / The ledger line for one package: "<version> <commit>[+dirty]".
    .DESCRIPTION
        提交不是 40 位提交号（git 没有回答）时记为 "unknown"。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$Version,
        [AllowEmptyString()][AllowNull()][string]$Commit,
        [bool]$Dirty = $false
    )

    if ($Commit -notmatch '^[0-9a-f]{40}$') { return ('{0} unknown' -f $Version) }
    return ('{0} {1}{2}' -f $Version, $Commit, $(if ($Dirty) { '+dirty' } else { '' }))
}

function Add-ReleasedVersionLedgerEntry {
    <#
    .SYNOPSIS
        把一次打包记入已用版本号清单 / Append "<version> <commit>" to scripts/released-versions.txt.
    .DESCRIPTION
        这是本文件中写文件的函数之一（另见 Add-LocalReleasedVersionLedgerEntry）。清单已经以同一提交记有这个版本时什么也不做；以另一提交记有时
        不改写（一个号只记它第一次发出的内容）并返回说明；清单读不出时返回其问题。成功时返回 $null。
        追加时沿用文件已有的换行（CRLF 或 LF），缺少末尾换行时先补上。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$Version,
        [AllowEmptyString()][AllowNull()][string]$Commit,
        [bool]$Dirty = $false
    )

    $ledger = Read-ReleasedVersionLedger -Path $Path
    if ($ledger.Problem) { return $ledger.Problem }
    $line = Format-ReleasedVersionLedgerLine -Version $Version -Commit $Commit -Dirty $Dirty
    $wanted = $line.Substring($Version.Length + 1)
    if ($ledger.Entries.Contains($Version)) {
        $recorded = [string]$ledger.Entries[$Version]
        $clean = { param($value) $value -cne 'unknown' -and -not $value.EndsWith('+dirty') }
        if ($recorded -ceq $wanted -or
            ((& $clean $recorded) -and (& $clean $wanted) -and $wanted.StartsWith($recorded, [StringComparison]::Ordinal))) {
            return $null
        }
        return ("{0} 已记有「{1} {2}」，没有改写为「{3}」：一个版本号只记它第一次发出的内容" -f
            $Path, $Version, $recorded, $line)
    }
    $text = [IO.File]::ReadAllText($Path, [Text.Encoding]::UTF8)
    $newline = if ($text.Length -eq 0 -or $text.Contains("`r`n")) { "`r`n" } else { "`n" }
    $lead = if ($text.Length -gt 0 -and -not $text.EndsWith("`n")) { $newline } else { '' }
    [IO.File]::AppendAllText($Path, $lead + $line + $newline, (New-Object System.Text.UTF8Encoding $false))
    return $null
}

function Get-LedgerChangelogBaseCommit {
    <#
    .SYNOPSIS
        清单中的版本应与哪个提交的 CHANGELOG 比较 / The commit whose CHANGELOG.md freezes a ledger version's section.
    .DESCRIPTION
        返回 @{ Commit; Problem }。记录的提交是干净的提交号且本地有这个提交时，就是它：包里的 CHANGELOG
        正是那个提交中的。记录为 "+dirty" 或 "unknown"，或本地没有那个提交时，包里的文字不在任何提交中，
        退而取最早写入 "## [<版本>]" 标题的提交（git log -S）：段落一旦进入历史就不再改写。两者都没有时
        Commit 为 $null（这个版本从未以自己的段落提交过，无可保护）。git 命令失败时 Problem 说明原因。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$RepoRoot,
        [Parameter(Mandatory = $true)][string]$Version,
        [Parameter(Mandatory = $true)][string]$Recorded
    )

    $result = [ordered]@{ Commit = $null; Problem = $null }
    if ($Recorded -match '^[0-9a-f]{7,40}$') {
        $resolved = @(& git -C $RepoRoot rev-parse --verify --quiet ("{0}^{{commit}}" -f $Recorded) 2>$null)
        if ($LASTEXITCODE -eq 0 -and $resolved.Count -eq 1 -and $resolved[0] -match '^[0-9a-f]{40}$') {
            $result.Commit = [string]$resolved[0]
            return $result
        }
    }
    $introduced = @(& git -C $RepoRoot log --reverse '--format=%H' ("-S## [{0}]" -f $Version) -- CHANGELOG.md 2>$null)
    if ($LASTEXITCODE -ne 0) {
        $result.Problem = ("git log 找不到写入 ## [{0}] 的提交（退出码 {1}）" -f $Version, $LASTEXITCODE)
        return $result
    }
    $first = @($introduced | Where-Object { $_ -match '^[0-9a-f]{40}$' } | Select-Object -First 1)
    if ($first.Count -eq 1) { $result.Commit = [string]$first[0] }
    return $result
}

function Get-SourceTreeState {
    <#
    .SYNOPSIS
        源码提交与工作区状态 / The commit a package is built from, and whether the tree is clean.
    .DESCRIPTION
        返回 @{ Commit; Dirty; Problem }。git 回答了两个问题时，Commit 是 40 位提交号，Dirty 表示
        工作区是否有未提交改动（含未跟踪文件），Problem 为 $null。找不到 git、目录不是仓库、git 因
        “dubious ownership” 拒绝该仓库，或任一命令失败时，Commit 与 Dirty 均为 $null，Problem 说明
        原因：这些情况下 `git status` 什么也不输出，绝不能被读成“工作区干净”。
        已用版本号清单 scripts/released-versions.txt 的改动不算：它不进安装包，而每次打包都会给它追加一行
        （或提示把一行加进去）。若它也算，同一提交在新行提交之前就不能再打包，先打的 -SkipVerify 测试包
        也会让同号、同提交的验证构建被当作“工作区有改动”拒绝（审计 2026-12-02 M-2）。删去或改掉已提交的行
        同样不算在这里，由版本预检的 Get-LedgerRemovalRefusal 拒绝（审计 2026-12-06 M-1）。
    #>
    param([Parameter(Mandatory = $true)][string]$RepoRoot)

    $state = [ordered]@{ Commit = $null; Dirty = $null; Problem = $null }
    if (-not (Get-Command git -CommandType Application -ErrorAction SilentlyContinue)) {
        $state.Problem = '找不到 git，无法确定源码提交与工作区状态'
        return $state
    }

    $commit = @(& git -C $RepoRoot rev-parse --verify HEAD 2>$null)
    $exitCode = $LASTEXITCODE
    if ($exitCode -ne 0 -or $commit.Count -ne 1 -or $commit[0] -notmatch '^[0-9a-f]{40}$') {
        $state.Problem = ("git rev-parse HEAD 失败（退出码 {0}）：目录可能不是 git 仓库，或 git 拒绝了该仓库（dubious ownership）" -f
            $exitCode)
        return $state
    }

    $changes = @(& git -C $RepoRoot status --porcelain --untracked-files=all -- . `
        ':(top,exclude)scripts/released-versions.txt' 2>$null)
    $exitCode = $LASTEXITCODE
    if ($exitCode -ne 0) {
        $state.Problem = ("git status 失败（退出码 {0}），无法确认源码工作区是否干净" -f $exitCode)
        return $state
    }

    $state.Commit = [string]$commit[0]
    $state.Dirty = $changes.Count -gt 0
    return $state
}

#Requires -Version 7.0
<#
.SYNOPSIS
    版本号的纯函数 / Pure version helpers shared by the packaging scripts.

.DESCRIPTION
    这些函数没有任何副作用（除读取传入的文件与只读地询问 git 外；唯一的例外是
    Add-ReleasedVersionLedgerEntry，它向传入的已用版本号清单追加一行），因此可以被点源引入并单独自测：
    tools/package-verification/test_package_version.py 会逐条验证，
    scripts/run-python-tool-tests.ps1 与 scripts/verify.ps1 会运行该自测。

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

function Get-HeadCommitSubject {
    <#
    .SYNOPSIS
        HEAD 的提交标题 / The subject line of HEAD; $null when git cannot answer.
    #>
    param([Parameter(Mandatory = $true)][string]$RepoRoot)

    if (-not (Get-Command git -CommandType Application -ErrorAction SilentlyContinue)) { return $null }
    $subject = @(& git -C $RepoRoot log -1 '--format=%s' 2>$null)
    if ($LASTEXITCODE -ne 0 -or $subject.Count -ne 1) { return $null }
    return [string]$subject[0]
}

function Get-UnsuffixedVersionRefusal {
    <#
    .SYNOPSIS
        正式版本号能否在这次打包中使用 / Why a version without a prerelease label may not be packaged here.
    .DESCRIPTION
        没有先行版后缀的版本号一经交到别人手里就被用掉了：之后真正发布的同号版本不会被当作更新提供
        （审计 2026-11-20 M-2：1.9.1 曾被七个按 -SkipVerify 打出的本地测试包用掉）。因此正式版本号只能在
        HEAD 正是它的发布提交（标题为 "chore(release): X.Y.Z"）且没有 -SkipVerify 时打包；其余情况返回
        拒绝的说明，由 package.ps1 在验证与构建之前停下，除非显式给出 -AllowUnsuffixedVersion。
        先行版（带 "-" 后缀）与满足条件的正式版返回 $null。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$Version,
        [switch]$SkipVerify,
        [AllowEmptyString()][AllowNull()][string]$HeadSubject
    )

    if ($Version -match '-') { return $null }
    $advice = '测试包请在 Directory.Build.props 中加上 <VersionSuffix>（如 beta.1 或 dev.1）；确需以正式版本号打包时加 -AllowUnsuffixedVersion'
    if ($SkipVerify) {
        return ("版本 {0} 没有先行版后缀，不能与 -SkipVerify 一起打包：正式版本号只用于通过验证的发布构建。{1}" -f
            $Version, $advice)
    }
    $release = 'chore(release): {0}' -f $Version
    if ($HeadSubject -cne $release) {
        $observed = if ([string]::IsNullOrWhiteSpace($HeadSubject)) { '无法读取（git 没有回答）' } else { "「$HeadSubject」" }
        return ("版本 {0} 没有先行版后缀，但 HEAD 不是它的发布提交「{1}」，HEAD 的标题为{2}。{3}" -f
            $Version, $release, $observed, $advice)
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

function Read-VersionTable {
    <#
    .SYNOPSIS
        读取「版本号 值」清单 / Read a file of "<version> <value>" lines.
    .DESCRIPTION
        返回 @{ Path; Entries; Problem }。Entries 以版本号为键、该行的值为值，按文件顺序排列；空行与 "#" 开头的行
        跳过。文件不存在（Problem 为 $Missing 填入路径）、某一行不合 $Pattern（其 version 与 value 两组）
        或同一版本出现两次时 Problem 说明原因，Entries 不可信。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$Pattern,
        [Parameter(Mandatory = $true)][string]$Shape,
        [Parameter(Mandatory = $true)][string]$Missing
    )

    $table = [ordered]@{ Path = $Path; Entries = [ordered]@{}; Problem = $null }
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        $table.Problem = ($Missing -f $Path)
        return $table
    }
    $number = 0
    foreach ($raw in [IO.File]::ReadAllLines($Path, [Text.Encoding]::UTF8)) {
        $number++
        $line = $raw.Trim()
        if (-not $line -or $line.StartsWith('#')) { continue }
        $match = [regex]::Match($line, $Pattern)
        if (-not $match.Success) {
            $table.Problem = ('{0} 第 {1} 行不是「{2}」：{3}' -f $Path, $number, $Shape, $line)
            return $table
        }
        $version = $match.Groups['version'].Value
        if ($table.Entries.Contains($version)) {
            $table.Problem = ('{0} 第 {1} 行重复登记了版本 {2}' -f $Path, $number, $version)
            return $table
        }
        $table.Entries[$version] = $match.Groups['value'].Value
    }
    return $table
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
        无法从任何提交重现，一律拒绝；否则只有 HEAD 正是记录的提交且工作区干净时才放行。清单读不出、
        或 git 无法说出 HEAD 时同样拒绝。package.ps1 在验证与构建之前停下，除非显式给出 -AllowReusedVersion。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$Version,
        [AllowNull()]$Ledger,
        [AllowEmptyString()][AllowNull()][string]$HeadCommit,
        [bool]$Dirty = $false,
        [AllowEmptyString()][AllowNull()][string]$Problem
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
    if (-not $HeadCommit.StartsWith($recorded, [StringComparison]::Ordinal)) {
        return ("版本 {0} 已经发过：{1} 记为 {2}，而 HEAD 是 {3}。同一个版本号不能再打出另一份内容。{4}" -f
            $Version, $source, $recorded, $HeadCommit.Substring(0, [Math]::Min(12, $HeadCommit.Length)), $advice)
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
        通过验证的先行版包只从它自己的发布提交（标题为 "chore(release): X.Y.Z-beta.N"）打出：那个提交是
        这个号对应内容的记录，打包成功后号码连同提交记入 scripts/released-versions.txt（审计 2026-12-02 M-1）。
        -SkipVerify 的急用测试包不受此限（先打包给测试者的习惯照旧），但它用掉的号由 package.ps1 在结束时
        醒目提示。正式版（无后缀）由 Get-UnsuffixedVersionRefusal 处理，这里返回 $null。
    #>
    param(
        [Parameter(Mandatory = $true)][string]$Version,
        [switch]$SkipVerify,
        [AllowEmptyString()][AllowNull()][string]$HeadSubject
    )

    if ($Version -notmatch '-') { return $null }
    if ($SkipVerify) { return $null }
    $release = 'chore(release): {0}' -f $Version
    if ($HeadSubject -ceq $release) { return $null }
    $observed = if ([string]::IsNullOrWhiteSpace($HeadSubject)) { '无法读取（git 没有回答）' } else { "「$HeadSubject」" }
    return (("先行版 {0} 的验证构建只能在它的发布提交「{1}」上打包，HEAD 的标题为{2}。" +
             "请先提交「{1}」（docs/release-checklist.md §9.3）；只给测试者的急用包请加 -SkipVerify。") -f
        $Version, $release, $observed)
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
        这是本文件中唯一写文件的函数。清单已经以同一提交记有这个版本时什么也不做；以另一提交记有时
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
        也会让同号、同提交的验证构建被当作“工作区有改动”拒绝（审计 2026-12-02 M-2）。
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

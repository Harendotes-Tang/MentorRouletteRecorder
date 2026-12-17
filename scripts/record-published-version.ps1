# Run at the release commit only after publication.
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'package-version.ps1')

$repoRoot = Split-Path $PSScriptRoot -Parent
$versionInfo = Read-ProductVersion -PropsPath (Join-Path $repoRoot 'Directory.Build.props')
$version = $versionInfo.Full
$tag = "v$version"
$commit = git -C $repoRoot rev-parse --verify HEAD
if ($LASTEXITCODE -ne 0 -or $commit -cnotmatch '^[0-9a-f]{40}$') { throw '无法确认当前发布提交。' }

# Check public visibility without credentials. Resolve the exact tag, never a same-named branch.
$api = 'https://api.github.com/repos/Harendotes-Tang/MentorRouletteRecorder'
$release = Invoke-RestMethod -Uri "$api/releases/tags/$tag" -TimeoutSec 30
if ($release.tag_name -cne $tag -or $release.draft -ne $false -or !$release.published_at -or
    $release.prerelease -ne $versionInfo.Prerelease) { throw "$tag 尚未公开发布或发布类型不符。" }
$target = (Invoke-RestMethod -Uri "$api/git/ref/tags/$tag" -TimeoutSec 30).object
if ($target.type -eq 'tag' -and $target.sha -cmatch '^[0-9a-f]{40}$') {
    $target = (Invoke-RestMethod -Uri "$api/git/tags/$($target.sha)" -TimeoutSec 30).object
}
if ($target.type -ne 'commit' -or $target.sha -cne $commit) { throw "公开标签 $tag 与 HEAD 不一致。" }

$path = Get-ReleasedVersionLedgerPath -RepoRoot $repoRoot
$ledger = Read-ReleasedVersionLedger -Path $path
$problem = Get-LedgerRemovalRefusal -Ledger $ledger -Committed (Read-CommittedReleasedVersionLedger -RepoRoot $repoRoot)
if ($problem) { throw $problem }
foreach ($record in $ledger, (Read-LocalReleasedVersionLedger -RepoRoot $repoRoot)) {
    $problem = Get-LedgerReuseRefusal -Version $version -Ledger $record -HeadCommit $commit
    if ($problem) { throw $problem }
}

# Protect the public version even if a checkout loses the working line.
$problem = Add-LocalReleasedVersionLedgerEntry -RepoRoot $repoRoot -Version $version -Commit $commit
if ($problem) { throw $problem }
$problem = Add-ReleasedVersionLedgerEntry -Path $path -Version $version -Commit $commit
if ($problem) { throw $problem }
Write-Host "已登记公开版本 $version $commit，请提交 scripts/released-versions.txt。"

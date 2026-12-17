#Requires -Version 7.0
# Run at the release commit only after publication.
[CmdletBinding()]
param([Parameter(Mandatory = $true)][string]$ReleaseJson)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'package-version.ps1')

$repoRoot = Split-Path $PSScriptRoot -Parent
$versionInfo = Read-ProductVersion -PropsPath (Join-Path $repoRoot 'Directory.Build.props')
$version = $versionInfo.Full
# Use a saved public release response and the fetched tag. Keep packaging and recording offline.
$release = Get-Content -LiteralPath $ReleaseJson -Raw -Encoding utf8 | ConvertFrom-Json
$tagState = Get-VersionTagState -RepoRoot $repoRoot -Version $version
$commit = $tagState.HeadCommit
$tag = $tagState.Tag
if ($tagState.Problem -or !$commit -or $tagState.TagCommit -cne $commit) {
    throw "请同步公开标签 $tag 并在对应提交登记。$($tagState.Problem)"
}
$expected = "https://github.com/Harendotes-Tang/MentorRouletteRecorder/releases/tag/$tag"
if ($release -is [array] -or $release.url -cne $expected -or $release.tagName -cne $tag -or
    $release.isDraft -isnot [bool] -or $release.isDraft -or !$release.publishedAt -or
    $release.isPrerelease -isnot [bool] -or $release.isPrerelease -ne $versionInfo.Prerelease -or
    $release.targetCommitish -cne $commit) {
    throw "$tag 发布记录的来源、状态、类型或提交不符。"
}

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

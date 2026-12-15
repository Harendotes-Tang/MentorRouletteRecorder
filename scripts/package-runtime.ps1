#Requires -Version 7.0

function ConvertTo-PackageProcessArgument([AllowEmptyString()][string]$Value) {
    # Written for Windows PowerShell 5.1, which lacked ProcessStartInfo.ArgumentList; kept as is.
    # Quote for the Windows argv parser, including quotes and trailing backslashes.
    $escaped = [regex]::Replace($Value, '(\\*)"', '$1$1\"')
    $escaped = [regex]::Replace($escaped, '(\\+)$', '$1$1')
    return '"' + $escaped + '"'
}

function New-IsolatedPackageStartInfo {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)][string]$Executable,
        [Parameter(Mandatory = $true)][string]$WorkingDirectory,
        [string[]]$Arguments = @(),
        [switch]$Offscreen
    )

    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $Executable
    $info.WorkingDirectory = $WorkingDirectory
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = New-Object System.Text.UTF8Encoding $false
    $info.StandardErrorEncoding = New-Object System.Text.UTF8Encoding $false
    $info.Arguments = (@($Arguments | ForEach-Object { ConvertTo-PackageProcessArgument $_ }) -join ' ')

    # Only the child environment changes, so build.ps1's MinGW PATH and developer
    # Qt/QML overrides cannot supply files that are absent from the package.
    try {
        $childEnvironment = $info.get_EnvironmentVariables()
    }
    catch [System.ArgumentException] {
        # A developer shell can export both Path and PATH. The first getter builds
        # the dictionary, then throws on the duplicate name; the second call returns
        # the dictionary it already created, which is then rebuilt below.
        $childEnvironment = $info.get_EnvironmentVariables()
    }
    $childEnvironment.Clear()
    $inherited = [Environment]::GetEnvironmentVariables('Process')
    foreach ($name in $inherited.Keys) { $childEnvironment[$name] = [string]$inherited[$name] }
    $childEnvironment['PATH'] = @(
        [Environment]::GetFolderPath([Environment+SpecialFolder]::System)
        [Environment]::GetFolderPath([Environment+SpecialFolder]::Windows)
    ) -join ';'
    foreach ($name in @($childEnvironment.Keys)) {
        if ($name -match '^(QT_|QML_|QML2_)' -or $name -in @('QTDIR', 'QT6DIR')) {
            $childEnvironment.Remove($name)
        }
    }
    if ($Offscreen) { $childEnvironment['QT_QPA_PLATFORM'] = 'offscreen' }
    return $info
}

function Start-PackageVerificationProcess {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)][System.Diagnostics.ProcessStartInfo]$StartInfo,
        [ValidateRange(1, 7200)][int]$TimeoutSeconds = 60
    )

    if (-not ('MentorRecorder.Packaging.VerificationJob' -as [type])) {
        Add-Type -Path (Join-Path $PSScriptRoot 'package-process-job.cs')
    }
    # Membership is established while the initial thread is suspended. A probe cannot
    # spawn an unowned descendant between Process.Start and AssignProcessToJobObject.
    return [MentorRecorder.Packaging.VerificationJob]::Start($StartInfo, $TimeoutSeconds)
}

function Invoke-PackageVerificationProcess {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)][System.Diagnostics.ProcessStartInfo]$StartInfo,
        [ValidateRange(1, 3600)][int]$TimeoutSeconds = 60
    )

    $operation = Start-PackageVerificationProcess -StartInfo $StartInfo -TimeoutSeconds $TimeoutSeconds
    try { $result = $operation.Wait() }
    finally { $operation.Dispose() }
    # Cut output is no result at all. Refused here, for every caller, without quoting it.
    if ($result.OutputTruncated) { throw (Get-PackageOutputLimitMessage -Executable $StartInfo.FileName) }
    return $result
}

function Get-PackageOutputLimitMessage([string]$Executable) {
    # The one wording for a probe stopped by the per-stream byte limit of package-process-job.cs.
    $mebibytes = [MentorRecorder.Packaging.VerificationJob]::MaxOutputBytesPerStream / 1MB
    return ("{0} 的输出超过每个流 {1} MiB 的上限，已终止它的整个进程树（退出码 {2}）；被截断的输出不能作为结果。" -f
        $Executable, $mebibytes, [MentorRecorder.Packaging.VerificationJob]::OutputLimitExitCode)
}

function Format-ProcessOutputExcerpt {
    <#
    .SYNOPSIS
        Process output shortened for an error message: its first and last characters, and how many were left out.
    .DESCRIPTION
        Output may run to megabytes; an exception message carries at most $MaxChars of it. The full
        text belongs in a log file the caller names.
    #>
    param(
        [AllowEmptyString()][AllowNull()][string]$Text,
        [ValidateRange(64, 1048576)][int]$MaxChars = 4000
    )

    $trimmed = ([string]$Text).Trim()
    if ($trimmed.Length -le $MaxChars) { return $trimmed }
    $half = [int][Math]::Floor($MaxChars / 2)
    return ("{0}`n…（中间省略 {1} 个字符）…`n{2}" -f $trimmed.Substring(0, $half),
        ($trimmed.Length - 2 * $half), $trimmed.Substring($trimmed.Length - $half))
}

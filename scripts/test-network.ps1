#Requires -Version 7.0
# Process-wide switches inherited by tests and Collector probes (docs/privacy-boundary.md §8).
# Each caller owns a snapshot so a nested test.ps1 restores verify.ps1's offline environment.
function Disable-CollectorNetworkForTests([hashtable]$Previous) {
    $names = @(
        'MR_DISABLE_SHARED_FETCH'
        'MR_DISABLE_DUTY_COMMUNITY'
        'MR_DISABLE_MENTOR_POOL'
        'MR_DISABLE_ONLINE_SPEECH'
        'MR_DISABLE_UPDATE_CHECK'
    )
    foreach ($name in $names) {
        $Previous[$name] = [Environment]::GetEnvironmentVariable($name)
        Set-Item -LiteralPath "Env:\$name" -Value '1'
    }
}

function Restore-CollectorNetworkSettings([hashtable]$Previous) {
    foreach ($name in $Previous.Keys) {
        # The Env: provider removes a variable when its value is $null.
        Set-Item -LiteralPath "Env:\$name" -Value $Previous[$name]
    }
}

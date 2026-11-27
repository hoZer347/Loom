<#
.SYNOPSIS
    Checks that TestRun.ps1's Invoke-TestSuite says when a suite ends before its summary.

.DESCRIPTION
    Runs stand-in suites through Invoke-TestSuite: one that ends mid-run with a
    code no test result gives, as a process ended from outside does, one that
    prints doctest's summary, and one that only lists its cases. Only the first
    is reported, naming its code and the last line of its progress log. Throws
    naming what failed.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File 'C:\Users\3hoze\Desktop\Loom 1\Loom Tests\test-run.ps1'
#>
$ErrorActionPreference = 'Stop'

. (Join-Path (Split-Path $PSScriptRoot) 'TestRun.ps1')

$Scratch = Join-Path ([IO.Path]::GetTempPath()) "loom-test-run-test-$PID"
$Shell = (Get-Process -Id $PID).Path
$TimeoutMinutes = 1
$EndedCode = 0x1234
$EndedHex = '0x00001234'
$LastCase = 'Piles / a pile falls asleep'
$Summary = '[doctest] Status: SUCCESS!'
$Listing = '[doctest] unskipped test cases passing the current filters: 3'

function Invoke-StandIn([string] $Name, [string] $Script, [string] $Progress)
{
    $file = Join-Path $Scratch "$Name.ps1"
    Set-Content -LiteralPath $file -Value $Script

    $ErrorActionPreference = 'Continue'
    $reported = @(Invoke-TestSuite $Shell @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $file) $TimeoutMinutes $Progress 2>&1 |
        Where-Object { $_ -is [Management.Automation.ErrorRecord] } | ForEach-Object { "$_" })

    [pscustomobject]@{ Code = $global:LASTEXITCODE; Reported = $reported }
}

try
{
    New-Item -ItemType Directory -Force -Path $Scratch | Out-Null
    $progress = Join-Path $Scratch 'Progress.log'
    Set-Content -LiteralPath $progress -Value $LastCase

    $ended = Invoke-StandIn 'Ended' "Write-Output 'running'; exit $EndedCode" $progress

    if ($ended.Code -ne $EndedCode) { throw "A suite ended mid-run gave exit code $($ended.Code), not $EndedCode." }
    if ($ended.Reported.Count -ne 1) { throw "A suite ended mid-run was reported $($ended.Reported.Count) times, not once." }
    if ($ended.Reported[0] -notlike "*$EndedHex*") { throw "The report of a suite ended mid-run does not name its code: $($ended.Reported[0])" }
    if ($ended.Reported[0] -notlike "*$LastCase*") { throw "The report of a suite ended mid-run does not name its last case: $($ended.Reported[0])" }

    $finished = Invoke-StandIn 'Finished' "Write-Output '$Summary'; exit 0" $progress

    if ($finished.Code -ne 0) { throw "A finished suite gave exit code $($finished.Code)." }
    if ($finished.Reported.Count -ne 0) { throw "A finished suite was reported: $($finished.Reported -join ' ')" }

    $listed = Invoke-StandIn 'Listed' "Write-Output '$Listing'; exit 0" $progress

    if ($listed.Reported.Count -ne 0) { throw "A run that only lists cases was reported: $($listed.Reported -join ' ')" }

    'test-run passed.'
}
finally
{
    Remove-Item -LiteralPath $Scratch -Recurse -Force -ErrorAction SilentlyContinue
}

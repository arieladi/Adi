# SPDX-License-Identifier: AGPL-3.0-or-later
# Run from a Visual Studio developer environment on a disposable Windows desktop.
[CmdletBinding(DefaultParameterSetName = 'Repeat')]
param(
    [Parameter(Mandatory, ParameterSetName = 'Preflight')]
    [switch]$Preflight,

    [Parameter(Mandatory, ParameterSetName = 'Repeat')]
    [string]$BuildDirectory,

    [string]$LogDirectory = 'sc313-windows-repeat-logs',

    [string]$DesktopHelper,

    [ValidateRange(10, 3600)]
    [int]$TestTimeoutSeconds = 900
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false

$phase = if ($Preflight) { 'preflight' } else { 'repeat' }
$stamp = [DateTime]::UtcNow.ToString("yyyyMMdd'T'HHmmssfff'Z'")
$logRoot = (New-Item -ItemType Directory -Path $LogDirectory -Force).FullName
$runDirectory = (New-Item -ItemType Directory -Path (Join-Path $logRoot "$phase-$stamp-$PID")).FullName
$summaryFile = Join-Path $runDirectory 'summary.csv'
Write-Host "SC-313 $phase logs at $runDirectory"
if ($DesktopHelper) {
    $helper = (Resolve-Path -LiteralPath $DesktopHelper).ProviderPath
} else {
    $helper = Join-Path $runDirectory 'sc313-windows-repeat.exe'
    $objectFile = Join-Path $runDirectory 'sc313-windows-repeat.obj'
    $source = Join-Path $PSScriptRoot 'sc313-windows-repeat.cpp'
    $compiler = (Get-Command cl.exe -CommandType Application -TotalCount 1).Source
    & $compiler /nologo /std:c++20 /EHsc /W4 /WX "/Fo$objectFile" "/Fe$helper" $source User32.lib 2>&1 |
        Tee-Object -FilePath (Join-Path $runDirectory 'compile.log')
    if ($LASTEXITCODE -ne 0) {
        throw "SC-313 helper compilation failed. See $runDirectory"
    }
}

$ctest = (Get-Command ctest.exe -CommandType Application -TotalCount 1).Source
if ($Preflight) {
    # Exercise the regular CTest process and desktop handoff before the long ADI build.
    $buildPath = $runDirectory
    $probe = $helper.Replace('\', '/')
    Set-Content -LiteralPath (Join-Path $buildPath 'CTestTestfile.cmake') -Value "add_test(adi_ui_shell_tests [=[$probe]=] --report-foreground)"
} else {
    $buildPath = (Resolve-Path -LiteralPath $BuildDirectory).ProviderPath
    if (-not (Test-Path -LiteralPath (Join-Path $buildPath 'CTestTestfile.cmake') -PathType Leaf)) {
        throw "No CTest configuration found in $buildPath"
    }
}

function Find-SingleMatch([string[]]$Lines, [string]$Pattern) {
    $matchesFound = [regex]::Matches(($Lines -join "`n"), $Pattern, 'Multiline')
    if ($matchesFound.Count -eq 1) {
        return $matchesFound[0]
    }
    return $null
}

$holderPattern = '^SC-313 harness mode=(none|other) holder_pid=(\d+) foreground_pid=(\d+)\s*$'
$testPattern = '^(?:\d+:\s*)?SC-313 foreground=(none|other|self) foreground_pid=(\d+) test_pid=(\d+)\s*$'
$previousTelemetry = [Environment]::GetEnvironmentVariable('ADI_TEST_SC313_FOREGROUND', 'Process')
$verified = @{ none = 0; other = 0 }
try {
    if (-not $Preflight) {
        [Environment]::SetEnvironmentVariable('ADI_TEST_SC313_FOREGROUND', '1', 'Process')
    }
    $total = if ($Preflight) { 2 } else { 30 }
    for ($trialIndex = 1; $trialIndex -le $total; ++$trialIndex) {
        $mode = if ($trialIndex % 2 -eq 1) { 'none' } else { 'other' }
        $trialName = '{0:D2}-{1}' -f $trialIndex, $mode
        $helperLog = Join-Path $runDirectory "$trialName-harness.log"
        $testLog = Join-Path $runDirectory "$trialName-ctest.log"
        $helperArguments = @($mode, $ctest, $buildPath, $testLog, "$TestTimeoutSeconds")

        Write-Host "SC-313 $phase $trialIndex/$total ($mode)"
        $helperLines = @(& $helper @helperArguments 2>&1 | Tee-Object -FilePath $helperLog)
        $helperExit = $LASTEXITCODE
        $holder = Find-SingleMatch $helperLines $holderPattern
        $observed = if (Test-Path -LiteralPath $testLog -PathType Leaf) {
            Find-SingleMatch (Get-Content -LiteralPath $testLog) $testPattern
        } else {
            $null
        }

        $holderProcess = if ($holder) { [uint32]$holder.Groups[2].Value } else { 0 }
        $expectedProcess = if ($mode -eq 'other') { $holderProcess } else { 0 }
        $testProcess = if ($observed) { [uint32]$observed.Groups[3].Value } else { 0 }
        $validHolder = $holder -and $holder.Groups[1].Value -eq $mode -and $holderProcess -gt 0 -and
            [uint32]$holder.Groups[3].Value -eq $expectedProcess
        $validTest = $observed -and $observed.Groups[1].Value -eq $mode -and $testProcess -gt 0 -and
            $testProcess -ne $holderProcess -and [uint32]$observed.Groups[2].Value -eq $expectedProcess
        $valid = $helperExit -eq 0 -and $validHolder -and $validTest
        [pscustomobject]@{
            trial = $trialIndex
            expected = $mode
            holder_pid = $holderProcess
            helper_exit = $helperExit
            observed = if ($observed) { $observed.Groups[1].Value } else { '' }
            foreground_pid = if ($observed) { $observed.Groups[2].Value } else { '' }
            test_pid = $testProcess
            verified = $valid
            harness_log = $helperLog
            ctest_log = $testLog
        } | Export-Csv -LiteralPath $summaryFile -NoTypeInformation -Append

        if (-not $valid) {
            $helperLines | ForEach-Object { Write-Host $_ }
            if (Test-Path -LiteralPath $testLog -PathType Leaf) {
                $testDiagnostics = Select-String -LiteralPath $testLog -Pattern 'SC-313|FAIL |tests failed|not be run'
                if ($testDiagnostics) {
                    $testDiagnostics | Select-Object -Last 25 | ForEach-Object { Write-Host $_.Line }
                } else {
                    Get-Content -LiteralPath $testLog -Tail 25 | ForEach-Object { Write-Host $_ }
                }
            }
            throw "SC-313 $phase trial $trialIndex ($mode) failed or had invalid foreground evidence. See $summaryFile"
        }
        ++$verified[$mode]
        Write-Host "SC-313 verified $phase $trialIndex/$total mode=$mode foreground_pid=$expectedProcess test_pid=$testProcess"
    }
} finally {
    if (-not $Preflight) {
        [Environment]::SetEnvironmentVariable('ADI_TEST_SC313_FOREGROUND', $previousTelemetry, 'Process')
    }
}

$expectedPerMode = if ($Preflight) { 1 } else { 15 }
if ($verified.none -ne $expectedPerMode -or $verified.other -ne $expectedPerMode) {
    throw "Incomplete SC-313 $phase results. See $summaryFile"
}
Write-Host "Verified $($verified.none) none and $($verified.other) other. Summary at $summaryFile"

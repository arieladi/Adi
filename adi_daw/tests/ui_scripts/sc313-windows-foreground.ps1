# SPDX-License-Identifier: AGPL-3.0-or-later
<#
.SYNOPSIS
Checks SC-313 on a dedicated, interactive Windows test desktop.
.DESCRIPTION
Build adi_sc313_foreground_probe explicitly with ADI_WITH_JUCE=ON and ADI_WERROR=ON.
The probe uses real mouse input and foreground windows. Run it only on a
disposable Windows desktop or VM with an unlocked input session. A desktop
that cannot deliver foreground input is a failed run.
.EXAMPLE
pwsh -File adi_daw/tests/ui_scripts/sc313-windows-foreground.ps1 -Probe C:\b\adi_sc313_foreground_probe.exe
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [string]$Probe
)

$ErrorActionPreference = 'Stop'
if ([Environment]::OSVersion.Platform -ne [PlatformID]::Win32NT -or -not [Environment]::UserInteractive) {
    throw 'SC-313 requires an interactive Windows desktop.'
}

$exe = (Resolve-Path -LiteralPath $Probe).ProviderPath
$scratch = Join-Path ([IO.Path]::GetTempPath()) ("adi-sc313-" + [Guid]::NewGuid())
$previousHome = $env:ADI_HOME
$probeOutput = Join-Path $scratch 'probe.stdout.log'
$probeErrors = Join-Path $scratch 'probe.stderr.log'
$cover = $null
$activeProbe = $null
New-Item -ItemType Directory -Path $scratch | Out-Null
try {
    $env:ADI_HOME = $scratch
    $cover = Start-Process -FilePath $exe -ArgumentList '--cover' -NoNewWindow -PassThru
    $activeProbe = Start-Process -FilePath $exe -ArgumentList '--cover-pid', "$($cover.Id)" -NoNewWindow -PassThru `
        -RedirectStandardOutput $probeOutput -RedirectStandardError $probeErrors
    if (-not $activeProbe.WaitForExit(60000)) {
        throw 'SC-313 did not complete in 60 seconds on the input desktop.'
    }
    $result = $activeProbe.ExitCode
} finally {
    foreach ($child in @($activeProbe, $cover)) {
        if ($null -ne $child) {
            if (-not $child.HasExited) {
                Stop-Process -InputObject $child -ErrorAction SilentlyContinue
                [void]$child.WaitForExit(5000)
            }
            $child.Dispose()
        }
    }
    foreach ($log in @($probeOutput, $probeErrors)) {
        if (Test-Path -LiteralPath $log) {
            Get-Content -LiteralPath $log | ForEach-Object { Write-Host $_ }
        }
    }
    $env:ADI_HOME = $previousHome
    Remove-Item -LiteralPath $scratch -Recurse -Force
}
exit $result

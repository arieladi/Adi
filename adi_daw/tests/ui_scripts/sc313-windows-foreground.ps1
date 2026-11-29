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
$cover = $null
New-Item -ItemType Directory -Path $scratch | Out-Null
try {
    $env:ADI_HOME = $scratch
    $cover = Start-Process -FilePath $exe -ArgumentList '--cover' -NoNewWindow -PassThru
    & $exe --cover-pid $cover.Id
    $result = $LASTEXITCODE
} finally {
    if ($null -ne $cover) {
        if (-not $cover.HasExited) {
            Stop-Process -InputObject $cover -ErrorAction SilentlyContinue
            [void]$cover.WaitForExit(5000)
        }
        $cover.Dispose()
    }
    $env:ADI_HOME = $previousHome
    Remove-Item -LiteralPath $scratch -Recurse -Force
}
exit $result

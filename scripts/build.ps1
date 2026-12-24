<#
.SYNOPSIS  Configures and builds FluidMotion, and optionally runs the tests.
.EXAMPLE   scripts\build.ps1 -Test
.EXAMPLE   scripts\build.ps1 -Preset debug
#>
param([ValidateSet('release', 'debug')][string]$Preset = 'release', [switch]$Test, [switch]$Clean)
. "$PSScriptRoot\common.ps1"
Enter-BuildEnvironment
Push-Location $RepoRoot
try {
    if ($Clean -and (Test-Path "build\$Preset")) { Remove-Item "build\$Preset" -Recurse -Force }
    Write-Step "Configuring ($Preset)"
    Invoke-Native cmake @('--preset', $Preset)
    Write-Step 'Building'
    Invoke-Native cmake @('--build', '--preset', $Preset)
    if ($Test) {
        Write-Step 'Testing'
        Invoke-Native ctest @('--test-dir', "build\$Preset", '--output-on-failure', '-j', '2')
    }
    Write-Ok "build\$Preset\bin\FluidMotion.exe"
} finally { Pop-Location }

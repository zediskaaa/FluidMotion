<#
.SYNOPSIS  Installs or checks everything needed to build FluidMotion.
.EXAMPLE   scripts\setup.ps1 -CheckOnly    # report only, install nothing
.EXAMPLE   scripts\setup.ps1               # install what is missing (Visual Studio asks for elevation)
#>
param([switch]$CheckOnly, [switch]$SkipLibraries)
. "$PSScriptRoot\common.ps1"

$missing = @()
function Install-WithWinget([string]$Id, [string[]]$Extra) {
    if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
        throw "winget is unavailable. Install 'App Installer' from the Microsoft Store, or install $Id by hand."
    }
    & winget install --id $Id --exact --accept-package-agreements --accept-source-agreements --disable-interactivity @Extra | Out-Host
    # 3010 = success, reboot recommended.
    if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 3010) { throw "Installing $Id failed (exit code $LASTEXITCODE)" }
}

Write-Step 'Git'
if (Get-Command git -ErrorAction SilentlyContinue) { Write-Ok (Get-Command git).Source }
elseif ($CheckOnly) { Write-Miss 'Git'; $missing += 'winget install --id Git.Git' }
else { Install-WithWinget 'Git.Git'; $env:Path += ";$env:ProgramFiles\Git\cmd" }

Write-Step 'MSVC C++ tools, CMake, Ninja, Windows SDK'
$vs = Find-VisualStudio; $sdk = Find-WindowsSdk
if ($vs -and $sdk) { Write-Ok "$vs (Windows SDK $sdk)" }
elseif ($CheckOnly) {
    Write-Miss 'Visual Studio 2022 Build Tools with "Desktop development with C++"'
    $missing += 'winget install --id Microsoft.VisualStudio.2022.BuildTools   (select "Desktop development with C++")'
}
else {
    Write-Host '    Installing Visual Studio 2022 Build Tools. Accept the Windows elevation prompt.'
    $components = '--quiet --wait --norestart --add Microsoft.VisualStudio.Workload.VCTools ' +
        '--add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 --add Microsoft.VisualStudio.Component.VC.CMake.Project ' +
        '--add Microsoft.VisualStudio.Component.Windows11SDK.22621'
    Install-WithWinget 'Microsoft.VisualStudio.2022.BuildTools' @('--override', $components)
    if (-not (Find-VisualStudio)) { throw 'The C++ tools are still missing after installation.' }
    Write-Ok (Find-VisualStudio)
}

Write-Step 'vcpkg'
$vcpkg = Get-VcpkgRoot
if (Test-Path "$vcpkg\vcpkg.exe") { Write-Ok $vcpkg }
elseif ($CheckOnly) { Write-Miss 'vcpkg'; $missing += "git clone https://github.com/microsoft/vcpkg $vcpkg; $vcpkg\bootstrap-vcpkg.bat" }
else {
    if (-not (Test-Path "$vcpkg\.git")) { Invoke-Native git @('clone', '--quiet', 'https://github.com/microsoft/vcpkg', $vcpkg) }
    Invoke-Native "$vcpkg\bootstrap-vcpkg.bat" @('-disableMetrics')
    Write-Ok $vcpkg
}

Write-Step 'Inno Setup 6 (installer packaging)'
$iscc = Find-InnoSetup
if ($iscc) { Write-Ok $iscc }
elseif ($CheckOnly) { Write-Miss 'Inno Setup 6'; $missing += 'winget install --id JRSoftware.InnoSetup' }
else { Install-WithWinget 'JRSoftware.InnoSetup' @('--scope', 'user'); Write-Ok (Find-InnoSetup) }

if ($CheckOnly) {
    if ($missing.Count) {
        Write-Host "`nMissing dependencies. Run scripts\setup.ps1, or install them by hand:" -ForegroundColor Yellow
        $missing | ForEach-Object { Write-Host "  $_" }
        exit 1
    }
    Write-Host "`nAll build dependencies are present." -ForegroundColor Green
    exit 0
}

if (-not $SkipLibraries) {
    Write-Step 'Qt, FFmpeg and OpenCV through vcpkg (the first run compiles them, which takes a while)'
    Enter-BuildEnvironment
    Push-Location $RepoRoot
    try {
        Invoke-Native "$vcpkg\vcpkg.exe" @('install', '--triplet', 'x64-windows-release', '--host-triplet', 'x64-windows-release',
            '--x-install-root=build\vcpkg_installed', '--clean-buildtrees-after-build', '--clean-packages-after-build', '--disable-metrics')
    } finally { Pop-Location }
}
Write-Host "`nSetup complete. Next: scripts\build.ps1" -ForegroundColor Green

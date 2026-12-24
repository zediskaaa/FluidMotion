# Shared helpers for the FluidMotion scripts (Windows PowerShell 5.1 and later).
$ErrorActionPreference = 'Stop'
$script:RepoRoot = Split-Path -Parent $PSScriptRoot

function Write-Step([string]$Text) { Write-Host "==> $Text" -ForegroundColor Magenta }
function Write-Ok([string]$Text)   { Write-Host "    [ok] $Text" -ForegroundColor Green }
function Write-Miss([string]$Text) { Write-Host "    [missing] $Text" -ForegroundColor Yellow }

function Find-VisualStudio {
    # Path of the newest Visual Studio / Build Tools that has the x64 C++ compiler.
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { return $null }
    $path = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($path) { return ($path | Select-Object -First 1) }
    return $null
}

function Find-WindowsSdk {
    $root = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\Include'
    if (-not (Test-Path $root)) { return $null }
    $sdk = Get-ChildItem $root -Directory | Where-Object { Test-Path (Join-Path $_.FullName 'um\Windows.h') } |
        Sort-Object Name | Select-Object -Last 1
    if ($sdk) { return $sdk.Name }
    return $null
}

function Find-InnoSetup {
    $candidates = @(
        (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe'),
        (Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe'),
        (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe')
    )
    foreach ($c in $candidates) { if (Test-Path $c) { return $c } }
    $cmd = Get-Command iscc -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    return $null
}

function Get-VcpkgRoot {
    if ($env:VCPKG_ROOT -and (Test-Path (Join-Path $env:VCPKG_ROOT '.vcpkg-root')) -and
        ($env:VCPKG_ROOT -notlike '*Microsoft Visual Studio*')) { return $env:VCPKG_ROOT }
    # Short on purpose: Qt's build tree exceeds MAX_PATH under long roots.
    return 'C:\vcpkg'
}

function Enter-BuildEnvironment {
    # Imports the MSVC x64 environment into this PowerShell process.
    $vs = Find-VisualStudio
    if (-not $vs) { throw "MSVC C++ tools not found. Run: scripts\setup.ps1" }
    $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
    $env:VSCMD_SKIP_SENDTELEMETRY = '1'
    cmd /c "`"$vcvars`" >nul 2>&1 && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($matches[1])" -Value $matches[2] }
    }
    $env:VCPKG_ROOT = Get-VcpkgRoot   # vcvars points this at the copy bundled with VS
    foreach ($t in 'cl', 'cmake', 'ninja') {
        if (-not (Get-Command $t -ErrorAction SilentlyContinue)) {
            throw "'$t' not found after loading $vcvars. Run: scripts\setup.ps1"
        }
    }
}

function Invoke-Native([string]$Exe, [string[]]$Arguments) {
    & $Exe @Arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "$Exe failed with exit code $LASTEXITCODE" }
}

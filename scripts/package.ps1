<#
.SYNOPSIS  Builds the release, collects a self-contained folder in dist\FluidMotion, and creates the installer and a portable zip.
#>
param([switch]$SkipBuild, [switch]$SkipInstaller)
. "$PSScriptRoot\common.ps1"
if (-not $SkipBuild) { & "$PSScriptRoot\build.ps1" -Preset release }
Enter-BuildEnvironment

$bin = Join-Path $RepoRoot 'build\release\bin'
$installed = Join-Path $RepoRoot 'build\vcpkg_installed\x64-windows-release'
$dist = Join-Path $RepoRoot 'dist'
$stage = Join-Path $dist 'FluidMotion'
$version = (Get-Content (Join-Path $RepoRoot 'vcpkg.json') -Raw | ConvertFrom-Json).version

Write-Step 'Collecting the files the application loads'
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force "$stage\platforms" | Out-Null
Copy-Item "$bin\FluidMotion.exe", "$bin\ffprobe.exe" $stage
Copy-Item "$bin\platforms\qwindows.dll" "$stage\platforms"

# Follow import tables so that only required DLLs ship.
$redist = Get-ChildItem (Join-Path (Find-VisualStudio) 'VC\Redist\MSVC') -Directory | Where-Object { Test-Path "$($_.FullName)\x64" } | Sort-Object Name | Select-Object -Last 1
$crt = Get-ChildItem "$($redist.FullName)\x64\Microsoft.VC*.CRT" -Directory | Select-Object -First 1
$queue = New-Object System.Collections.Queue
Get-ChildItem $stage -Recurse -File | ForEach-Object { $queue.Enqueue($_.FullName) }
$unresolved = @{}
while ($queue.Count) {
    $file = $queue.Dequeue()
    $names = & dumpbin /nologo /dependents $file | Where-Object { $_ -match '^\s+(\S+\.dll)\s*$' } | ForEach-Object { $_.Trim() }
    foreach ($name in $names) {
        if (Test-Path "$stage\$name") { continue }
        $source = @("$installed\bin\$name", "$($crt.FullName)\$name") | Where-Object { Test-Path $_ } | Select-Object -First 1
        if ($source) { Copy-Item $source $stage; $queue.Enqueue("$stage\$name") }
        elseif (-not (Test-Path "$env:SystemRoot\System32\$name") -and $name -notlike 'api-ms-*' -and $name -notlike 'ext-ms-*') { $unresolved[$name] = $file }
    }
}
if ($unresolved.Count) { throw "Unresolved DLLs: $($unresolved.Keys -join ', ')" }

New-Item -ItemType Directory -Force "$stage\licenses" | Out-Null
Get-ChildItem "$installed\share" -Directory | ForEach-Object {
    $c = Join-Path $_.FullName 'copyright'
    if (Test-Path $c) { Copy-Item $c "$stage\licenses\$($_.Name).txt" }
}
Copy-Item (Join-Path $RepoRoot 'README.md'), (Join-Path $RepoRoot 'LICENSE') $stage
$size = (Get-ChildItem $stage -Recurse -File | Measure-Object Length -Sum).Sum / 1MB
Write-Ok ("{0} ({1:N0} MB)" -f $stage, $size)

Write-Step 'Portable zip'
$zip = Join-Path $dist "FluidMotion-$version-portable.zip"
Compress-Archive -Path $stage -DestinationPath $zip -Force
Write-Ok $zip

if (-not $SkipInstaller) {
    Write-Step 'Installer'
    $iscc = Find-InnoSetup
    if (-not $iscc) { throw 'Inno Setup 6 not found. Run scripts\setup.ps1, or pass -SkipInstaller.' }
    Invoke-Native $iscc @('/Qp', "/DAppVersion=$version", (Join-Path $RepoRoot 'installer\FluidMotion.iss'))
    Write-Ok (Join-Path $dist "FluidMotion-$version-setup.exe")
}

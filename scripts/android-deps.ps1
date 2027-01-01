# Compiles FFmpeg, OpenCV, x264, x265 and dav1d for Android with vcpkg. Needed once, before the first Gradle build.
param([string[]]$Abi = @('arm64', 'x64'))
. "$PSScriptRoot\common.ps1"

$sdk = if ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { Join-Path $env:LOCALAPPDATA 'Android\Sdk' }
$ndk = Join-Path $sdk 'ndk\28.2.13676358'
if (-not (Test-Path $ndk)) { throw "NDK 28.2.13676358 was not found in $sdk. Install it with: sdkmanager `"ndk;28.2.13676358`"" }
$env:ANDROID_NDK_HOME = $ndk
$vcpkg = Get-VcpkgRoot
$native = Join-Path $RepoRoot 'android\native'
foreach ($a in $Abi) {
    Write-Step "Libraries for $a"
    Invoke-Native (Join-Path $vcpkg 'vcpkg.exe') @('install', "--x-manifest-root=$native", "--triplet=$a-fluidmotion",
        "--overlay-triplets=$native\triplets", "--overlay-ports=$native\overlay-ports", '--host-triplet=x64-windows-release',
        "--x-install-root=$RepoRoot\build\android-deps\$a", '--no-print-usage')
}

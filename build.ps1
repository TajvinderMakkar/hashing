<#
.SYNOPSIS
  Builds HashVault from source to a tested Windows installer.

.DESCRIPTION
  1. Checks the tools (Visual Studio C++ tools, CMake, vcpkg, Node.js; CUDA for the GPU build).
  2. Configures and builds the engine (vcpkg installs the C++ libraries on first run).
  3. Runs the engine tests (ctest).
  4. Installs the app's npm packages, type-checks, runs unit tests, builds the app
     and runs the Playwright end-to-end tests against the real engine.
  5. Stages the engine, its DLLs and licence notices (tools/stage_engine.ps1).
  6. Builds the NSIS installer (electron-builder) and hardens the Electron binary.
     Builds the LGPL source package and the licence terms (EULA, source offer) from
     release.json; signs HashVault's binaries when HV_SIGN_* is set (tools/sign.ps1).
  7. Installs it silently, smoke-tests the installed app, checks signatures, and uninstalls it.
  8. Writes release\SHA256SUMS.txt for the installer and the LGPL source package.
  Any failure stops the build with a non-zero exit code.

.PARAMETER Release
  A build for distribution. Stops before building anything unless release.json names the
  distributor and a signing certificate is configured, runs every test, and requires
  Windows to trust every signature. Without -Release the build is a development build:
  its licence terms say it must not be distributed. See docs/RELEASING.md.

.PARAMETER Preset
  cuda: include the optional GPU backend (needs CUDA Toolkit 13.5). cpu: without it.
  auto (default): cuda when CUDA 13.5 is installed, otherwise cpu. Both builds run on
  every Windows PC; the cuda build also uses an NVIDIA GPU when one is present.

.EXAMPLE
  .\build.ps1
  .\build.ps1 -Preset cpu -SkipE2E
#>
[CmdletBinding()]
param(
  [ValidateSet('auto', 'cuda', 'cpu')] [string] $Preset = 'auto',
  [switch] $SkipTests,          # engine ctest, app unit tests and E2E
  [switch] $SkipE2E,            # only the Playwright tests
  [switch] $SkipInstallerTest,  # the silent install / smoke test / uninstall cycle
  [switch] $NoNpmCi,            # reuse app\node_modules instead of a clean npm ci
  [switch] $Release             # distribution build: needs release.json and a certificate
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$engine = Join-Path $root 'engine'
$app = Join-Path $root 'app'
$started = Get-Date
$version = (Get-Content (Join-Path $app 'package.json') -Raw | ConvertFrom-Json).version
$signing = [bool] ($env:HV_SIGN_PFX -or $env:HV_SIGN_THUMBPRINT -or $env:HV_SIGN_DLIB)

function Write-Section([string] $Text) { Write-Host "`n=== $Text ===" -ForegroundColor Cyan }
# Runs a native command and stops the build when it fails.
function Invoke-Native([string] $What, [scriptblock] $Command) {
  & $Command
  if ($LASTEXITCODE -ne 0) { throw "$What failed (exit code $LASTEXITCODE)." }
}
function Test-Command([string] $Name) { [bool] (Get-Command $Name -ErrorAction SilentlyContinue) }

# ---- 1. tools ---------------------------------------------------------------
if ($Release) {
  Write-Section "Release build ${version}: checking distributor and signing"
  if ($SkipTests -or $SkipE2E -or $SkipInstallerTest) { throw 'A release build runs every test; remove the -Skip* switches.' }
  & (Join-Path $root 'tools\stage_legal.ps1') -Root $root -Validate
  if (-not $signing) { throw 'A release build must be signed. Set HV_SIGN_PFX, HV_SIGN_THUMBPRINT or HV_SIGN_DLIB (see docs/RELEASING.md).' }
  if ($env:HV_SIGN_TIMESTAMP -eq 'none') { throw 'A release build must be timestamped; unset HV_SIGN_TIMESTAMP=none.' }
}
Write-Section 'Checking tools'
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw 'Visual Studio (Build Tools) is not installed. Install it with the "Desktop development with C++" workload.' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio is installed without the C++ x64 tools ("Desktop development with C++").' }
Write-Host "Visual Studio: $vs"
if (-not (Test-Command cmake)) {
  $bundled = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
  if (Test-Path (Join-Path $bundled 'cmake.exe')) { $env:PATH = "$bundled;$env:PATH" } else { throw 'CMake 3.30 or newer is required.' }
}
Write-Host ((cmake --version | Select-Object -First 1))
$vcpkg = if ($env:VCPKG_ROOT) { $env:VCPKG_ROOT } else { 'C:\vcpkg' }
if (-not (Test-Path (Join-Path $vcpkg 'scripts\buildsystems\vcpkg.cmake'))) { throw "vcpkg not found at $vcpkg. Clone https://github.com/microsoft/vcpkg, run bootstrap-vcpkg.bat and set VCPKG_ROOT." }
Write-Host "vcpkg: $vcpkg"
if (-not (Test-Command node) -or -not (Test-Command npm)) { throw 'Node.js 22 or newer (with npm) is required.' }
Write-Host "Node.js $(node --version)"

# A shell opened before CUDA was installed lacks its variables; take them from the machine.
foreach ($n in 'CUDA_PATH', 'CUDA_PATH_V13_5') {
  $v = [Environment]::GetEnvironmentVariable($n, 'Machine')
  if ($v) { Set-Item "env:$n" $v }
}
$hasCuda = [bool] $env:CUDA_PATH_V13_5 -and (Test-Path (Join-Path $env:CUDA_PATH_V13_5 'bin\nvcc.exe'))
if ($Preset -eq 'auto') { $Preset = if ($hasCuda) { 'cuda' } else { 'cpu' } }
if ($Preset -eq 'cuda' -and -not $hasCuda) { throw 'The cuda preset needs CUDA Toolkit 13.5 (CUDA_PATH_V13_5). Use -Preset cpu to build without the GPU backend.' }
Write-Host "Engine preset: $Preset"

# ---- 2-3. engine --------------------------------------------------------------
Write-Section "Engine: configure and build ($Preset)"
Push-Location $engine
try {
  Invoke-Native 'CMake configure' { cmake --preset $Preset }
  Invoke-Native 'Engine build' { cmake --build --preset "$Preset-release" }
  if (-not $SkipTests) {
    Write-Section 'Engine tests'
    Invoke-Native 'Engine tests' { ctest --preset "$Preset-release" }
  }
} finally { Pop-Location }
$buildDir = Join-Path $engine "build\$Preset\Release"

# ---- 4. app -------------------------------------------------------------------
Write-Section 'App: install, check and build'
Push-Location $app
try {
  if ($NoNpmCi -and (Test-Path 'node_modules')) { Write-Host 'Reusing node_modules.' }
  else { Invoke-Native 'npm ci' { npm ci --no-audit --no-fund } }
  Invoke-Native 'Type check' { npm run typecheck }
  if (-not $SkipTests) { Invoke-Native 'App unit tests' { npm test } }
  Invoke-Native 'App build' { npm run build }
  if (-not $SkipTests -and -not $SkipE2E) {
    Write-Section 'End-to-end tests (Playwright, real engine)'
    Invoke-Native 'End-to-end tests' { npx playwright test }
  }
} finally { Pop-Location }

# ---- 5. stage -----------------------------------------------------------------
Write-Section 'Staging the engine and licence notices'
& (Join-Path $root 'tools\sign.ps1') -Status
$stage = Join-Path $root 'build\stage'
& (Join-Path $root 'tools\stage_engine.ps1') -BuildDir $buildDir -OutDir $stage -Root $root

Write-Section 'LGPL source package and licence terms'
$sourceZip = Join-Path $root "build\HashVault-$version-LGPL-sources.zip"
$lgplSummary = Join-Path $root 'build\lgpl-summary.json'
& (Join-Path $root 'tools\lgpl_sources.ps1') -Root $root -Version $version -OutFile $sourceZip -SummaryFile $lgplSummary
& (Join-Path $root 'tools\stage_legal.ps1') -Root $root -OutDir $stage -Version $version -LgplSummary $lgplSummary -SourcePackageName (Split-Path -Leaf $sourceZip)

# ---- 6. installer -------------------------------------------------------------
Write-Section 'Installer (electron-builder, NSIS)'
Push-Location $app
try {
  if (Test-Path 'release') { Remove-Item 'release' -Recurse -Force }
  Invoke-Native 'electron-builder' { npx electron-builder --config electron-builder.config.cjs --win nsis --x64 --publish never }
} finally { Pop-Location }
$installer = Get-ChildItem (Join-Path $app 'release') -Filter 'HashVault-Setup-*-x64.exe' | Select-Object -First 1
if (-not $installer) { throw 'electron-builder finished but no installer was found in app\release.' }
# The source package is published next to the installer (LGPL-2.1 section 6(d), LGPL-3.0 section 4(d)).
$sourceOut = Join-Path $installer.DirectoryName (Split-Path -Leaf $sourceZip)
Copy-Item $sourceZip $sourceOut -Force

# ---- 7. installer test --------------------------------------------------------
if (-not $SkipTests -and -not $SkipInstallerTest) {
  Write-Section 'Installer test: silent install, smoke test, uninstall'
  & (Join-Path $app 'scripts\test-installer.ps1') -Installer $installer.FullName -Signed:$signing -RequireTrusted:$Release
}

# ---- 8. checksums -------------------------------------------------------------
$hash = (Get-FileHash $installer.FullName -Algorithm SHA256).Hash.ToLower()
$sourceHash = (Get-FileHash $sourceOut -Algorithm SHA256).Hash.ToLower()
[IO.File]::WriteAllText((Join-Path $installer.DirectoryName 'SHA256SUMS.txt'),
  "$hash  $($installer.Name)`n$sourceHash  $(Split-Path -Leaf $sourceOut)`n", [Text.UTF8Encoding]::new($false))
$installerSig = Get-AuthenticodeSignature -LiteralPath $installer.FullName

Write-Section 'Done'
Write-Host ("Installer: {0} ({1:N1} MB)" -f $installer.FullName, ($installer.Length / 1MB))
Write-Host "SHA-256:   $hash"
Write-Host ("LGPL source package: {0} ({1:N1} MB)" -f $sourceOut, ((Get-Item $sourceOut).Length / 1MB))
Write-Host ("Signature: {0}" -f $(if ($installerSig.SignerCertificate) { "$($installerSig.SignerCertificate.Subject) ($($installerSig.Status))" } else { 'UNSIGNED' }))
if ($Release) { Write-Host "RELEASE build $version." -ForegroundColor Green }
else { Write-Warning 'DEVELOPMENT build: not for distribution (use -Release with release.json and a certificate).' }
Write-Host ("Preset {0}; took {1:mm\:ss}." -f $Preset, ((Get-Date) - $started))
if ($SkipTests) { Write-Warning 'Tests were skipped (-SkipTests).' }

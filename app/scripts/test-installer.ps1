<#
.SYNOPSIS
  Installs the NSIS installer silently for the current user, runs the smoke
  test against the installed HashVault.exe, then uninstalls and checks that
  the program files, shortcuts and uninstall entry are gone.

  This runs on the build machine, which already has developer tools. It does
  not replace the clean-machine checklist in docs/INSTALL_TESTING.md.

  -Signed checks that the installer, HashVault.exe, the uninstaller and the engine
  binaries carry Authenticode signatures from one certificate; -RequireTrusted also
  requires Windows to trust it (status Valid), as a release must.
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)] [string] $Installer,
  [switch] $Signed,
  [switch] $RequireTrusted
)
$ErrorActionPreference = 'Stop'
$Installer = (Resolve-Path $Installer).Path
$appDir = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$target = Join-Path ([IO.Path]::GetTempPath()) ("HashVault-install-test-" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$uninstallKeys = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*'
$startMenu = Join-Path ([Environment]::GetFolderPath('Programs')) 'HashVault.lnk'
$desktop = Join-Path ([Environment]::GetFolderPath('Desktop')) 'HashVault.lnk'
$failures = @()
function Test-Step([string] $Name, [bool] $Ok) {
  Write-Host ("{0}  {1}" -f ($(if ($Ok) { 'PASS' } else { 'FAIL' })), $Name)
  if (-not $Ok) { $script:failures += $Name }
}
function Get-UninstallEntry { Get-ItemProperty $uninstallKeys -ErrorAction SilentlyContinue | Where-Object { $_.DisplayName -eq 'HashVault' } }

if (Get-UninstallEntry) { throw 'HashVault is already installed for this user; uninstall it first so this test does not touch it.' }

# NSIS: /S silent, /D=<dir> must be the last argument and unquoted.
$p = Start-Process $Installer -ArgumentList '/S', "/D=$target" -Wait -PassThru
Test-Step 'installer exits with code 0' ($p.ExitCode -eq 0)
$exe = Join-Path $target 'HashVault.exe'
Test-Step 'HashVault.exe installed' (Test-Path $exe)
Test-Step 'engine installed under resources\engine' (Test-Path (Join-Path $target 'resources\engine\hashvault_engine.exe'))
Test-Step 'licence notices installed' ((Get-ChildItem (Join-Path $target 'resources\licenses') -Recurse -File -ErrorAction SilentlyContinue).Count -gt 30)
foreach ($f in 'licenses\EULA.txt', 'licenses\SOURCE_OFFER.txt', 'release-info.json') {
  Test-Step "$f installed" (Test-Path (Join-Path $target "resources\$f"))
}
Test-Step 'Start menu shortcut created' (Test-Path $startMenu)
Test-Step 'desktop shortcut created' (Test-Path $desktop)
$entry = Get-UninstallEntry
Test-Step 'uninstall entry registered (current user)' ($null -ne $entry)

# Signatures on HashVault's own binaries.
$own = @($Installer, $exe, (Join-Path $target 'resources\engine\hashvault_engine.exe'), (Join-Path $target 'resources\engine\hashvault_cuda.dll')) +
  @(Get-ChildItem $target -Filter 'Uninstall*.exe' -File -ErrorAction SilentlyContinue | ForEach-Object FullName) | Where-Object { Test-Path $_ }
$sigs = $own | ForEach-Object { [pscustomobject]@{ File = (Split-Path -Leaf $_); Sig = Get-AuthenticodeSignature -LiteralPath $_ } }
if ($Signed) {
  $thumbs = @($sigs | ForEach-Object { if ($_.Sig.SignerCertificate) { $_.Sig.SignerCertificate.Thumbprint } else { 'none' } } | Select-Object -Unique)
  foreach ($s in $sigs) { Test-Step "$($s.File) is signed ($($s.Sig.Status))" ($null -ne $s.Sig.SignerCertificate) }
  Test-Step "all signed by one certificate ($($thumbs -join ', '))" ($thumbs.Count -eq 1 -and $thumbs[0] -ne 'none')
  if ($RequireTrusted) { foreach ($s in $sigs) { Test-Step "$($s.File) signature trusted by Windows" ($s.Sig.Status -eq 'Valid') } }
} else {
  Write-Host ("UNSIGNED: {0}" -f (($sigs | Where-Object { -not $_.Sig.SignerCertificate } | ForEach-Object File) -join ', '))
}

# Every installed engine file must match the manifest written when it was staged.
$manifest = Get-Content (Join-Path $target 'resources\engine-manifest.json') -Raw | ConvertFrom-Json
$bad = @($manifest | Where-Object { (Get-FileHash (Join-Path $target "resources\engine\$($_.name)") -Algorithm SHA256).Hash.ToLower() -ne $_.sha256 })
Test-Step "installed engine files match the staging manifest ($(@($manifest).Count) files)" ($bad.Count -eq 0)

if (Test-Path $exe) {
  Push-Location $appDir
  try { node scripts/smoke-packaged.mjs $exe; Test-Step 'smoke test against the installed app' ($LASTEXITCODE -eq 0) } finally { Pop-Location }
}

if ($entry) {
  $uninstaller = ($entry.UninstallString -replace '^"([^"]+)".*$', '$1')
  $u = Start-Process $uninstaller -ArgumentList '/S' -Wait -PassThru
  # The NSIS uninstaller copies itself to %TEMP% and returns at once; wait for the files to go.
  for ($i = 0; $i -lt 60 -and (Test-Path $exe); $i++) { Start-Sleep -Milliseconds 500 }
  Test-Step 'uninstaller exits with code 0' ($u.ExitCode -eq 0)
  Test-Step 'program files removed' (-not (Test-Path $exe))
  Test-Step 'shortcuts removed' (-not (Test-Path $startMenu) -and -not (Test-Path $desktop))
  Test-Step 'uninstall entry removed' ($null -eq (Get-UninstallEntry))
}
if (Test-Path $target) { Remove-Item $target -Recurse -Force -ErrorAction SilentlyContinue }

if ($failures.Count) { throw "Installer test failed: $($failures -join '; ')" }
Write-Host 'Installer test passed.'

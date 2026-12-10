<#
.SYNOPSIS
  Authenticode-signs HashVault's own binaries, or reports that signing is not configured.

.DESCRIPTION
  Signing is configured only through environment variables, so no certificate, password
  or account name is ever stored in the repository. Set exactly one of:

    HV_SIGN_PFX           Path to a .pfx file. Its password goes in HV_SIGN_PFX_PASSWORD.
    HV_SIGN_THUMBPRINT    SHA-1 thumbprint of a certificate in the Windows certificate store
                          (CurrentUser\My or LocalMachine\My); also for EV certificates on a
                          hardware token.
    HV_SIGN_DLIB          Path to a signtool dlib (for example Azure Trusted Signing's
                          Azure.CodeSigning.Dlib.dll). Its metadata JSON goes in HV_SIGN_DLIB_METADATA.

  Optional:
    HV_SIGN_TIMESTAMP     RFC 3161 timestamp server. Default http://timestamp.digicert.com.
                          "none" signs without a timestamp (test certificates only: an
                          untimestamped signature stops being valid when the certificate expires).
    HV_SIGNTOOL           Path to signtool.exe. Default: the newest x64 one in the Windows SDK.

  Exit code 0 when every file was signed and verified, or when signing is not configured
  (the script then prints "UNSIGNED" and changes nothing). Any signing error exits 1.

.EXAMPLE
  .\tools\sign.ps1 -Path build\stage\engine\hashvault_engine.exe
  .\tools\sign.ps1 -Status
#>
[CmdletBinding()]
param(
  [string[]] $Path,
  [switch] $Status   # print the configured method and exit
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function Get-SignConfig {
  $set = @('HV_SIGN_PFX', 'HV_SIGN_THUMBPRINT', 'HV_SIGN_DLIB') | Where-Object { [Environment]::GetEnvironmentVariable($_) }
  if (@($set).Count -gt 1) { throw "Set only one of HV_SIGN_PFX, HV_SIGN_THUMBPRINT and HV_SIGN_DLIB (found: $($set -join ', '))." }
  if (@($set).Count -eq 0) { return $null }
  $method = @($set)[0]
  $signArgs = @('sign', '/fd', 'sha256')
  switch ($method) {
    'HV_SIGN_PFX' {
      if (-not (Test-Path $env:HV_SIGN_PFX)) { throw "HV_SIGN_PFX points to a file that does not exist: $env:HV_SIGN_PFX" }
      $signArgs += @('/f', $env:HV_SIGN_PFX)
      if ($env:HV_SIGN_PFX_PASSWORD) { $signArgs += @('/p', $env:HV_SIGN_PFX_PASSWORD) }
      $desc = "certificate file $(Split-Path -Leaf $env:HV_SIGN_PFX)"
    }
    'HV_SIGN_THUMBPRINT' {
      $tp = ($env:HV_SIGN_THUMBPRINT -replace '\s', '').ToUpper()
      if ($tp -notmatch '^[0-9A-F]{40}$') { throw 'HV_SIGN_THUMBPRINT must be the 40-hex-digit SHA-1 thumbprint of the certificate.' }
      $signArgs += @('/sha1', $tp)
      $desc = "certificate store, thumbprint $tp"
    }
    'HV_SIGN_DLIB' {
      if (-not (Test-Path $env:HV_SIGN_DLIB)) { throw "HV_SIGN_DLIB points to a file that does not exist: $env:HV_SIGN_DLIB" }
      if (-not $env:HV_SIGN_DLIB_METADATA -or -not (Test-Path $env:HV_SIGN_DLIB_METADATA)) { throw 'HV_SIGN_DLIB needs HV_SIGN_DLIB_METADATA (the signing service metadata JSON).' }
      $signArgs += @('/dlib', $env:HV_SIGN_DLIB, '/dmdf', $env:HV_SIGN_DLIB_METADATA)
      $desc = "signing service via $(Split-Path -Leaf $env:HV_SIGN_DLIB)"
    }
  }
  $ts = if ($env:HV_SIGN_TIMESTAMP) { $env:HV_SIGN_TIMESTAMP } else { 'http://timestamp.digicert.com' }
  if ($ts -ne 'none') { $signArgs += @('/tr', $ts, '/td', 'sha256') }
  $tool = $env:HV_SIGNTOOL
  if (-not $tool) {
    $tool = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\signtool.exe" -ErrorAction SilentlyContinue |
      Sort-Object { [version]$_.Directory.Parent.Name } -Descending | Select-Object -First 1 -ExpandProperty FullName
  }
  if (-not $tool -or -not (Test-Path $tool)) { throw 'signtool.exe was not found. Install the Windows SDK "Signing Tools" or set HV_SIGNTOOL.' }
  [pscustomobject]@{ Tool = $tool; Args = $signArgs; Description = $desc; Timestamp = $ts }
}

$cfg = Get-SignConfig
if ($Status) {
  if ($cfg) { Write-Host "Signing: $($cfg.Description); timestamp $($cfg.Timestamp)" } else { Write-Host 'Signing: UNSIGNED (no HV_SIGN_* variable set)' }
  exit 0
}
if (-not $Path) { throw 'Give -Path with the files to sign, or -Status.' }
if (-not $cfg) {
  foreach ($p in $Path) { Write-Host "  UNSIGNED  $p" }
  exit 0
}
foreach ($p in $Path) {
  if (-not (Test-Path $p)) { throw "Cannot sign a file that does not exist: $p" }
  # Timestamp servers fail now and then; retry before giving up.
  $ok = $false
  for ($try = 1; $try -le 3 -and -not $ok; $try++) {
    $out = & $cfg.Tool @($cfg.Args + $p) 2>&1
    $ok = $LASTEXITCODE -eq 0
    if (-not $ok -and $try -lt 3) { Start-Sleep -Seconds (5 * $try) }
  }
  # The password is never printed: signtool's output does not include the command line.
  if (-not $ok) { throw "Signing failed for ${p}:`n$($out -join "`n")" }
  $sig = Get-AuthenticodeSignature -LiteralPath $p
  if (-not $sig.SignerCertificate) { throw "signtool reported success but $p has no signature." }
  Write-Host "  SIGNED    $p ($($sig.SignerCertificate.Subject); status $($sig.Status))"
}

<#
.SYNOPSIS
  Writes the licence terms shown by the installer and the app: EULA.txt, SOURCE_OFFER.txt
  and release-info.json, from legal\*.template.txt and release.json.

.DESCRIPTION
  release.json (at the repository root) names the distributor:

    {
      "distributor": {
        "name": "Legal name of the person or company distributing HashVault",
        "address": "Postal address (optional if email is given)",
        "email": "Contact email (optional if address is given)"
      },
      "governingLaw": "the laws of <country/state>, ..."
    }

  Without release.json the texts are still written, marked as a development build that
  must not be distributed. -Validate only checks release.json and exits (used by
  build.ps1 -Release before anything is built).
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)] [string] $Root,
  [string] $OutDir,              # the staging folder (build\stage)
  [string] $Version,
  [string] $LgplSummary,         # JSON written by lgpl_sources.ps1 -SummaryFile
  [string] $SourcePackageName,   # file name of the LGPL source zip
  [switch] $Validate
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$utf8 = New-Object Text.UTF8Encoding $false

# Returns the distributor details, or $null for a development build; throws on an invalid file.
function Read-ReleaseInfo([string] $RootDir) {
  $file = Join-Path $RootDir 'release.json'
  if (-not (Test-Path $file)) { return $null }
  $j = Get-Content $file -Raw -Encoding UTF8 | ConvertFrom-Json
  $problems = @()
  $d = if ($j.PSObject.Properties['distributor']) { $j.distributor } else { $null }
  $get = { param($o, $n) if ($o -and $o.PSObject.Properties[$n] -and "$($o.$n)".Trim()) { "$($o.$n)".Trim() } else { '' } }
  $name = & $get $d 'name'; $address = & $get $d 'address'; $email = & $get $d 'email'
  $law = & $get $j 'governingLaw'
  if (-not $name) { $problems += 'distributor.name is empty' }
  if (-not $address -and -not $email) { $problems += 'give distributor.address or distributor.email (people must be able to request the LGPL source)' }
  if ($email -and $email -notmatch '^[^@\s]+@[^@\s]+\.[^@\s]+$') { $problems += "distributor.email is not an email address: $email" }
  if (-not $law) { $problems += 'governingLaw is empty' }
  foreach ($s in @($name, $address, $email, $law)) {
    if ($s -match '[^\x20-\x7E\r\n]') { $problems += "use plain ASCII in release.json (the installer's licence page is plain text): $s" }
  }
  if ($problems) { throw "release.json is not complete:`n  - " + ($problems -join "`n  - ") }
  $contact = (@($address, $email) | Where-Object { $_ }) -join "`r`n"
  [pscustomobject]@{ Name = $name; Address = $address; Email = $email; Contact = $contact; Law = $law }
}

$rel = Read-ReleaseInfo $Root
if ($Validate) {
  if (-not $rel) { throw 'release.json is missing. A release build needs the distributor''s details; see docs/RELEASING.md.' }
  Write-Host "Distributor: $($rel.Name)"
  exit 0
}
foreach ($n in 'OutDir', 'Version', 'LgplSummary', 'SourcePackageName') {
  if (-not (Get-Variable $n -ValueOnly)) { throw "-$n is required." }
}

# Display names and licences of the LGPL libraries (versions come from the source package).
$known = @{
  ffmpeg   = @{ Name = 'FFmpeg'; Note = ' (libavcodec, libavformat, libavutil, libswscale)'; Licence = 'LGPL-2.1-or-later' }
  libheif  = @{ Name = 'libheif'; Note = ' (with its dav1d decoder plugin)'; Licence = 'LGPL-3.0' }
  libde265 = @{ Name = 'libde265'; Note = ''; Licence = 'LGPL-3.0' }
}
$lgpl = Get-Content $LgplSummary -Raw | ConvertFrom-Json
$list = ($lgpl | ForEach-Object {
    if (-not $known.ContainsKey($_.port)) { throw "No display name for LGPL port $($_.port)." }
    "  - $($known[$_.port].Name) $($_.version)$($known[$_.port].Note), $($known[$_.port].Licence)"
  }) -join "`r`n"
$list += "`r`n"  # blank line before the text that follows the list

$dev = if ($rel) { '' } else {
  "*** DEVELOPMENT BUILD - NOT FOR DISTRIBUTION ***`r`n" +
  "The distributor's details (release.json) were not set when this copy was built,`r`n" +
  "so the terms below are incomplete. This copy must not be given to anyone else.`r`n`r`n"
}
$tokens = [ordered]@{
  '{{DEVELOPMENT_NOTICE}}' = $dev
  '{{NAME}}'               = if ($rel) { $rel.Name } else { 'the distributor (not set in this development build)' }
  '{{CONTACT}}'            = if ($rel) { $rel.Contact } else { '(contact details not set in this development build)' }
  '{{LAW}}'                = if ($rel) { $rel.Law } else { 'the law named by the distributor (not set in this development build)' }
  '{{VERSION}}'            = $Version
  '{{YEAR}}'               = (Get-Date).Year
  '{{LGPL_LIST}}'          = $list
  '{{SOURCE_PACKAGE}}'     = $SourcePackageName
}
function Expand-Template([string] $Template) {
  $t = [IO.File]::ReadAllText($Template).Replace("`r`n", "`n").Replace("`n", "`r`n")
  foreach ($k in $tokens.Keys) { $t = $t.Replace($k, [string]$tokens[$k]) }
  if ($t -match '\{\{[A-Z_]+\}\}') { throw "Unfilled token $($Matches[0]) in $Template." }
  if ($t -match '[^\x09\x0A\x0D\x20-\x7E]') { throw "$Template produced non-ASCII text; the installer shows it as plain text." }
  $t
}
$lic = Join-Path $OutDir 'licenses'
New-Item -ItemType Directory -Force $lic | Out-Null
[IO.File]::WriteAllText((Join-Path $lic 'EULA.txt'), (Expand-Template (Join-Path $Root 'legal\EULA.template.txt')), $utf8)
[IO.File]::WriteAllText((Join-Path $lic 'SOURCE_OFFER.txt'), (Expand-Template (Join-Path $Root 'legal\SOURCE_OFFER.template.txt')), $utf8)

$info = [ordered]@{
  version       = $Version
  development   = -not $rel
  distributor   = if ($rel) { [ordered]@{ name = $rel.Name; contact = $rel.Contact } } else { $null }
  sourcePackage = $SourcePackageName
}
[IO.File]::WriteAllText((Join-Path $OutDir 'release-info.json'), (ConvertTo-Json $info -Depth 3), $utf8)
if ($rel) { Write-Host "Licence terms written for distributor: $($rel.Name)" }
else { Write-Warning 'release.json not found: EULA and source offer are marked DEVELOPMENT BUILD - NOT FOR DISTRIBUTION.' }

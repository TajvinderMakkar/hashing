<#
.SYNOPSIS
  Builds the LGPL source package that accompanies a HashVault installer.

.DESCRIPTION
  For each LGPL library the engine ships (FFmpeg, libheif, libde265) it collects:
    - the upstream source archive that vcpkg downloaded, checked against the SHA-512
      in the port's portfile;
    - the exact vcpkg port (portfile, patches, manifest) that built the installed
      library, taken from vcpkg's git history by the versions database, and checked
      file by file against the hashes vcpkg recorded for that build (vcpkg_abi_info.txt);
    - the features it was built with.
  It adds the custom triplet, the engine's vcpkg manifest and REBUILD.txt, and writes
  everything to one zip. Any mismatch stops the script: the package must be the
  source that produced the shipped DLLs.

.EXAMPLE
  .\tools\lgpl_sources.ps1 -Root . -Version 0.1.0 -OutFile app\release\HashVault-0.1.0-LGPL-sources.zip
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)] [string] $Root,
  [Parameter(Mandatory)] [string] $Version,
  [Parameter(Mandatory)] [string] $OutFile,
  [string] $Triplet = 'x64-windows-hv',
  [string] $SummaryFile   # optional: JSON list of { port, version, tag } for the licence texts
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Root = (Resolve-Path $Root).Path
$vcpkg = if ($env:VCPKG_ROOT) { $env:VCPKG_ROOT } else { 'C:\vcpkg' }
$installed = Join-Path $Root 'engine\vcpkg_installed'
$utf8 = New-Object Text.UTF8Encoding $false
$ports = @('ffmpeg', 'libheif', 'libde265')

# ---- what vcpkg installed -------------------------------------------------------
$status = [IO.File]::ReadAllText((Join-Path $installed 'vcpkg\status')) -split "\r?\n\r?\n"
function Get-Field([string] $Para, [string] $Name) {
  $m = [regex]::Match($Para, "(?m)^${Name}: (.*)$"); if ($m.Success) { $m.Groups[1].Value.Trim() } else { '' }
}
$info = @{}
foreach ($para in $status) {
  $pkg = Get-Field $para 'Package'
  if ($ports -notcontains $pkg -or (Get-Field $para 'Architecture') -ne $Triplet -or (Get-Field $para 'Status') -ne 'install ok installed') { continue }
  if (-not $info.ContainsKey($pkg)) { $info[$pkg] = [ordered]@{ version = ''; portVersion = 0; features = @('core') } }
  $feature = Get-Field $para 'Feature'
  if ($feature) { $info[$pkg].features += $feature }
  else {
    $info[$pkg].version = Get-Field $para 'Version'
    $pv = Get-Field $para 'Port-Version'; $info[$pkg].portVersion = if ($pv) { [int]$pv } else { 0 }
  }
}
foreach ($p in $ports) { if (-not $info.ContainsKey($p) -or -not $info[$p].version) { throw "$p is not installed for $Triplet; build the engine first." } }

$work = Join-Path ([IO.Path]::GetTempPath()) ("hv-lgpl-" + [guid]::NewGuid().ToString('N'))
$pkgRoot = Join-Path $work "HashVault-$Version-LGPL-sources"
New-Item -ItemType Directory -Force $pkgRoot | Out-Null
$summary = @()
try {
  foreach ($p in $ports) {
    $v = $info[$p]
    $dir = Join-Path $pkgRoot $p
    $portDir = Join-Path $dir "port\$p"
    New-Item -ItemType Directory -Force $portDir | Out-Null

    # Exact port files: the git tree that the versions database names for this version.
    $db = Get-Content (Join-Path $vcpkg "versions\$($p[0])-\$p.json") -Raw | ConvertFrom-Json
    $entry = $db.versions | Where-Object {
      $e = $_
      $vers = @('version', 'version-semver', 'version-string', 'version-date' | Where-Object { $e.PSObject.Properties[$_] } | ForEach-Object { $e.$_ })
      $pv = if ($e.PSObject.Properties['port-version']) { [int]$e.'port-version' } else { 0 }
      ($vers -contains $v.version) -and $pv -eq $v.portVersion
    } | Select-Object -First 1
    if (-not $entry) { throw "No entry for $p $($v.version)#$($v.portVersion) in vcpkg's versions database." }
    $zip = Join-Path $work "$p-port.zip"
    # No line-ending conversion: the files must be byte-identical to the ones vcpkg built from.
    & git -C $vcpkg -c core.autocrlf=false archive --format=zip -o $zip $entry.'git-tree'
    if ($LASTEXITCODE -ne 0) { throw "git archive failed for $p ($($entry.'git-tree'))." }
    Expand-Archive $zip $portDir
    Remove-Item $zip

    # Check every port file against the hashes vcpkg recorded when it built this library.
    $abi = @{}
    foreach ($line in Get-Content (Join-Path $installed "$Triplet\share\$p\vcpkg_abi_info.txt")) {
      $parts = $line -split ' ', 2
      if ($parts.Count -eq 2) { $abi[$parts[0]] = $parts[1] }
    }
    $checked = 0
    foreach ($f in Get-ChildItem $portDir -File -Recurse) {
      $rel = $f.FullName.Substring($portDir.Length + 1).Replace('\', '/')
      if (-not $abi.ContainsKey($rel)) { continue }
      $h = (Get-FileHash $f.FullName -Algorithm SHA256).Hash.ToLower()
      if ($h -ne $abi[$rel]) { throw "$p port file $rel does not match the build record (vcpkg_abi_info.txt)." }
      $checked++
    }
    foreach ($must in 'portfile.cmake', 'vcpkg.json') {
      if (-not $abi.ContainsKey($must)) { throw "vcpkg_abi_info.txt of $p does not list $must." }
    }
    $patches = @(Get-ChildItem $portDir -File | Where-Object { $_.Extension -in '.patch', '.diff' })
    foreach ($pt in $patches) { if (-not $abi.ContainsKey($pt.Name)) { throw "$p patch $($pt.Name) is not in the build record." } }

    # Upstream source archive: vcpkg_from_github REPO/REF/SHA512 from the portfile.
    $portfile = [IO.File]::ReadAllText((Join-Path $portDir 'portfile.cmake'))
    $m = [regex]::Match($portfile, 'vcpkg_from_github\s*\((?<body>[^)]*)\)', 'Singleline')
    if (-not $m.Success) { throw "$p portfile has no vcpkg_from_github call." }
    $body = $m.Groups['body'].Value
    $repo = [regex]::Match($body, '\bREPO\s+(\S+)').Groups[1].Value
    $ref = [regex]::Match($body, '\bREF\s+"?([^"\s]+)"?').Groups[1].Value.Replace('${VERSION}', $v.version)
    $sha512 = [regex]::Match($body, '\bSHA512\s+([0-9a-fA-F]{128})').Groups[1].Value.ToLower()
    if (-not $repo -or -not $ref -or -not $sha512) { throw "Could not read REPO/REF/SHA512 from the $p portfile." }
    $archiveName = ($repo -replace '/', '-') + "-$ref.tar.gz"
    $archive = Get-ChildItem (Join-Path $vcpkg 'downloads') -File | Where-Object { $_.Name -ieq $archiveName } | Select-Object -First 1
    if (-not $archive) { throw "The source archive $archiveName is not in $vcpkg\downloads." }
    $actual = (Get-FileHash $archive.FullName -Algorithm SHA512).Hash.ToLower()
    if ($actual -ne $sha512) { throw "$($archive.Name) does not match the SHA-512 in the $p portfile." }
    Copy-Item $archive.FullName (Join-Path $dir $archiveName.ToLower())

    $features = ($v.features | Select-Object -Unique) -join ','
    $text = @"
$p $($v.version) (vcpkg port version $($v.portVersion))
Upstream:        https://github.com/$repo, tag $ref
Source archive:  $($archiveName.ToLower())
SHA-512:         $sha512
vcpkg port tree: $($entry.'git-tree') (port\$p; $checked files checked against the build record)
Patches applied: $(if ($patches) { ($patches.Name -join ', ') } else { 'none' })
Features:        $features
"@
    [IO.File]::WriteAllText((Join-Path $dir 'ABOUT.txt'), $text.Replace("`r`n", "`n").Replace("`n", "`r`n"), $utf8)
    $summary += [pscustomobject]@{ Port = $p; Version = $v.version; Features = $features; Patches = @($patches).Count; Checked = $checked; Tag = $ref }
  }

  # Build settings shared by all three.
  Copy-Item (Join-Path $Root "engine\triplets\$Triplet.cmake") $pkgRoot
  Copy-Item (Join-Path $Root 'engine\vcpkg.json') (Join-Path $pkgRoot 'hashvault-vcpkg.json')
  $baseline = (Get-Content (Join-Path $Root 'engine\vcpkg.json') -Raw | ConvertFrom-Json).'builtin-baseline'
  $installLines = ($summary | ForEach-Object { "  vcpkg install `"$($_.Port)[$($_.Features)]:$Triplet`" --overlay-ports=port-overlays --overlay-triplets=." }) -join "`n"
  $rebuild = @"
REBUILDING THE LGPL LIBRARIES OF HASHVAULT $Version

HashVault's engine loads these libraries as DLL files from the "resources\engine"
folder of its installation. You may replace them with your own builds of a
compatible version.

Contents
  ffmpeg\, libheif\, libde265\   one folder per library: the upstream source
                                 archive, the vcpkg port that built it (build
                                 script and patches) and ABOUT.txt
  $Triplet.cmake            the vcpkg triplet (x64, MSVC, release-only DLLs)
  hashvault-vcpkg.json           HashVault's vcpkg manifest (all dependencies)

Tools: Visual Studio 2022 or newer with the C++ workload, Git, and vcpkg.

1. Get vcpkg at the baseline HashVault used:
     git clone https://github.com/microsoft/vcpkg
     cd vcpkg
     git checkout $baseline
     bootstrap-vcpkg.bat
2. Copy each library's port folder (for example ffmpeg\port\ffmpeg) into a folder
   named port-overlays, and copy $Triplet.cmake next to it. The ports are
   identical to vcpkg's at that baseline; using them as overlays guarantees it.
3. Optionally put each source archive into vcpkg's "downloads" folder to build
   without network access, then build:
$installLines
4. The DLLs are in installed\$Triplet\bin. Close HashVault and copy the ones you
   rebuilt over those in "<HashVault folder>\resources\engine":
     FFmpeg:   avcodec-*.dll, avformat-*.dll, avutil-*.dll, swscale-*.dll
               (and swresample-*.dll if your build produces it)
     libheif:  heif.dll, heif-dav1d.dll
     libde265: libde265.dll
   To change the source, edit it through the port (add a patch to the port
   folder and list it in portfile.cmake) and build again.

HashVault checks FFmpeg's licence at run time and refuses a GPL or non-free
FFmpeg build. Its installer test compares the engine files with
engine-manifest.json; after replacing libraries that comparison reports the
change, which is expected.
"@
  [IO.File]::WriteAllText((Join-Path $pkgRoot 'REBUILD.txt'), $rebuild.Replace("`r`n", "`n").Replace("`n", "`r`n"), $utf8)

  $outDir = Split-Path -Parent ([IO.Path]::GetFullPath($OutFile))
  New-Item -ItemType Directory -Force $outDir | Out-Null
  if (Test-Path $OutFile) { Remove-Item $OutFile -Force }
  Compress-Archive -Path $pkgRoot -DestinationPath $OutFile -CompressionLevel Optimal
} finally {
  Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
}
if ($SummaryFile) {
  [IO.File]::WriteAllText($SummaryFile, (ConvertTo-Json @($summary | ForEach-Object { [ordered]@{ port = $_.Port; version = $_.Version; tag = $_.Tag } })), $utf8)
}
$summary | ForEach-Object { Write-Host ("  {0} {1} (tag {2}): {3} patches; {4} port files match the build record" -f $_.Port, $_.Version, $_.Tag, $_.Patches, $_.Checked) }
Write-Host ("LGPL source package: {0} ({1:N1} MB)" -f $OutFile, ((Get-Item $OutFile).Length / 1MB))

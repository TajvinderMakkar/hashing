<#
.SYNOPSIS
  Collects exactly what the installer ships next to the Electron app:
  the engine, the DLLs it loads, and the licence notices for all of it.

.DESCRIPTION
  Starting from hashvault_engine.exe and the DLLs the engine loads at run time
  (hashvault_cuda.dll, libheif's heif-dav1d.dll plugin), the script follows
  import tables with dumpbin. Each import must resolve to:
    - a DLL in the engine build folder (shipped, and followed in turn),
    - the Visual C++ runtime (shipped app-local from the VS redist folder), or
    - a Windows system DLL (not shipped).
  Anything else stops the build. Test and benchmark DLLs are never reached,
  so they are never shipped.

  Licence notices come from vcpkg: every shipped DLL is traced to the port
  that installed it, and that port's copyright file is copied. Statically
  linked and header-only ports are listed explicitly. npm runtime packages
  bundled into the renderer get their licence files too.

  Output (under -OutDir):
    engine\     files for resources\engine
    licenses\   files for resources\licenses
    engine-manifest.json   name, size and SHA-256 of every engine file
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)] [string] $BuildDir,
  [Parameter(Mandatory)] [string] $OutDir,
  [string] $Root
)
$ErrorActionPreference = 'Stop'
if (-not $Root) { $Root = (Resolve-Path (Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) '..')).Path }
Set-StrictMode -Version Latest

$utf8 = [Text.UTF8Encoding]::new($false)
function Write-Text([string] $Path, [string] $Text) { [IO.File]::WriteAllText($Path, $Text, $utf8) }

$BuildDir = (Resolve-Path $BuildDir).Path
$vcpkgInstalled = Join-Path $Root 'engine\vcpkg_installed'
$triplet = 'x64-windows-hv'

# ---- tools ------------------------------------------------------------------
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw 'vswhere.exe not found: install Visual Studio Build Tools.' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'No Visual Studio installation with the C++ x64 tools was found.' }
$dumpbin = Get-ChildItem "$vs\VC\Tools\MSVC\*\bin\Hostx64\x64\dumpbin.exe" | Sort-Object FullName -Descending | Select-Object -First 1
if (-not $dumpbin) { throw 'dumpbin.exe not found.' }
$crtDir = Get-ChildItem "$vs\VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT" -Directory | Sort-Object FullName -Descending | Select-Object -First 1
if (-not $crtDir) { throw 'Visual C++ runtime redist folder not found (VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT).' }
$system32 = [Environment]::GetFolderPath('System')

function Get-Imports([string] $File) {
  $out = & $dumpbin.FullName /nologo /dependents $File
  if ($LASTEXITCODE -ne 0) { throw "dumpbin failed on $File" }
  $out | ForEach-Object { if ($_ -match '^\s+([A-Za-z0-9_.\-]+\.dll)\s*$') { $Matches[1] } }
}

# ---- engine files: follow imports -------------------------------------------
$engineOut = Join-Path $OutDir 'engine'
$licOut = Join-Path $OutDir 'licenses'
if (Test-Path $OutDir) { Remove-Item $OutDir -Recurse -Force }
New-Item -ItemType Directory -Force $engineOut, $licOut | Out-Null

$roots = @('hashvault_engine.exe')
foreach ($opt in 'hashvault_cuda.dll', 'heif-dav1d.dll') {
  if (Test-Path (Join-Path $BuildDir $opt)) { $roots += $opt }
}
if (-not (Test-Path (Join-Path $BuildDir 'hashvault_engine.exe'))) { throw "hashvault_engine.exe not found in $BuildDir" }
if ($roots -notcontains 'heif-dav1d.dll') { throw 'heif-dav1d.dll (AVIF decoding) is missing from the build folder.' }

$ship = [ordered]@{}        # lower-case name -> source path
$crt = [ordered]@{}
$queue = [Collections.Generic.Queue[string]]::new()
foreach ($r in $roots) { $ship[$r.ToLower()] = Join-Path $BuildDir $r; $queue.Enqueue($ship[$r.ToLower()]) }

while ($queue.Count) {
  $file = $queue.Dequeue()
  foreach ($dll in Get-Imports $file) {
    $key = $dll.ToLower()
    if ($ship.Contains($key) -or $crt.Contains($key)) { continue }
    $local = Join-Path $BuildDir $dll
    $redist = Join-Path $crtDir.FullName $dll
    if (Test-Path $local) {
      $ship[$key] = $local
      $queue.Enqueue($local)
    } elseif (Test-Path $redist) {
      $crt[$key] = $redist
      $queue.Enqueue($redist)
    } elseif ($key -like 'api-ms-win-*' -or $key -like 'ext-ms-*' -or (Test-Path (Join-Path $system32 $dll))) {
      # Part of Windows 10/11 (the Universal CRT included).
    } else {
      throw "$(Split-Path $file -Leaf) imports $dll, which is neither in the build folder, the VC++ runtime nor Windows."
    }
  }
}

foreach ($n in $ship.Keys) {
  if ($n -match 'gtest|gmock|benchmark') { throw "Test library $n would be shipped." }
  if ($n -match '^(cudart|nvcuda|nvcuvid|nvml)') { throw "NVIDIA library $n would be shipped; the driver provides it." }
}
foreach ($src in @($ship.Values) + @($crt.Values)) { Copy-Item $src $engineOut }

# ---- vcpkg port of each shipped DLL -----------------------------------------
$owner = @{}
foreach ($list in Get-ChildItem "$vcpkgInstalled\vcpkg\info\*_$triplet.list") {
  $port = ($list.BaseName -split '_')[0]
  foreach ($line in [IO.File]::ReadAllLines($list.FullName)) {
    if ($line -match '\.dll$') { $owner[(Split-Path $line -Leaf).ToLower()] = $port }
  }
}
$ours = @('hashvault_engine.exe', 'hashvault_cuda.dll')
$ports = [Collections.Generic.SortedSet[string]]::new()
foreach ($n in $ship.Keys) {
  if ($ours -contains $n) { continue }
  if (-not $owner.ContainsKey($n)) { throw "No vcpkg port owns $n, so its licence is unknown." }
  [void] $ports.Add($owner[$n])
}
# Linked statically or used as headers; their notices must ship too.
foreach ($p in 'crc32c', 'cli11', 'nlohmann-json', 'ffnvcodec') { [void] $ports.Add($p) }

# THIRD_PARTY_LICENSES.md must name every port (port name -> name used in the document).
$alias = @{ 'sqlite3' = 'SQLite'; 'zstd' = 'Zstandard'; 'tbb' = 'oneTBB'; 'tiff' = 'libtiff'; 'nlohmann-json' = 'nlohmann/json';
            'ffnvcodec' = 'nv-codec-headers'; 'libjpeg-turbo' = 'libjpeg-turbo'; 'zlib-ng' = 'zlib-ng' }
$doc = [IO.File]::ReadAllText((Join-Path $Root 'THIRD_PARTY_LICENSES.md'))
$missing = @($ports | Where-Object { $name = if ($alias.ContainsKey($_)) { $alias[$_] } else { $_ }; $doc.IndexOf($name, [StringComparison]::OrdinalIgnoreCase) -lt 0 })
if ($missing.Count) { throw "THIRD_PARTY_LICENSES.md does not mention: $($missing -join ', ')" }

$vcpkgLic = Join-Path $licOut 'native'
New-Item -ItemType Directory -Force $vcpkgLic | Out-Null
foreach ($p in $ports) {
  $c = "$vcpkgInstalled\$triplet\share\$p\copyright"
  if (-not (Test-Path $c)) { throw "Licence file missing for port ${p}: $c" }
  Copy-Item $c (Join-Path $vcpkgLic "$p.txt")
}
Copy-Item (Join-Path $Root 'engine\third_party\pdq\LICENSE') (Join-Path $vcpkgLic 'pdq.txt')
# TLSH: the licence choice (BSD option used) followed by the upstream NOTICE.
$tlsh = Join-Path $Root 'engine\third_party\tlsh'
[IO.File]::WriteAllText((Join-Path $vcpkgLic 'tlsh.txt'),
  [IO.File]::ReadAllText((Join-Path $tlsh 'LICENSE')) + "`r`n`r`n" + [IO.File]::ReadAllText((Join-Path $tlsh 'NOTICE.txt')))
if ($ship.Contains('hashvault_cuda.dll')) {
  $cudaRoot = $env:CUDA_PATH
  if (-not $cudaRoot) { $cudaRoot = [Environment]::GetEnvironmentVariable('CUDA_PATH', 'Machine') }
  $eula = if ($cudaRoot) { Join-Path $cudaRoot 'EULA.txt' } else { $null }
  if (-not $eula -or -not (Test-Path $eula)) { throw 'hashvault_cuda.dll ships, but the CUDA Toolkit EULA.txt was not found (CUDA_PATH).' }
  Copy-Item $eula (Join-Path $vcpkgLic 'nvidia-cuda-runtime.txt')
}

# ---- npm packages bundled into the renderer ---------------------------------
$npmLic = Join-Path $licOut 'npm'
New-Item -ItemType Directory -Force $npmLic | Out-Null
$appDir = Join-Path $Root 'app'
Push-Location $appDir
try { $pkgDirs = @(npm ls --omit=dev --all --parseable 2>$null | Select-Object -Skip 1 | Sort-Object -Unique) } finally { Pop-Location }
if (-not $pkgDirs.Count) { throw 'npm ls returned no runtime packages (run npm ci in app first).' }
$mit = @'
Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
'@
foreach ($d in $pkgDirs) {
  $pkg = Get-Content (Join-Path $d 'package.json') -Raw -Encoding UTF8 | ConvertFrom-Json
  $file = Join-Path $npmLic (($pkg.name -replace '[\\/@]', '_').Trim('_') + "-$($pkg.version).txt")
  $lic = Get-ChildItem $d -File | Where-Object Name -match '^(LICEN[CS]E|COPYING|OFL)' | Select-Object -First 1
  if ($lic) {
    Copy-Item $lic.FullName $file
  } elseif ($pkg.license -eq 'MIT') {
    # No licence file in the package: use the copyright line from its source and the MIT text.
    $line = Get-ChildItem $d -Recurse -File -Include *.js | Select-String -Pattern 'Copyright \(c\)' | Select-Object -First 1
    if (-not $line) { throw "$($pkg.name) has no licence file and no copyright line." }
    Write-Text $file ("$($pkg.name) $($pkg.version) (MIT)`n`n" + ($line.Line -replace '^\s*//\s*', '') + "`n`n" + $mit)
  } else {
    throw "$($pkg.name) has no licence file (licence field: $($pkg.license))."
  }
}

# Electron and Chromium notices are added by electron-builder (LICENSE.electron.txt, LICENSES.chromium.html).
Copy-Item (Join-Path $Root 'THIRD_PARTY_LICENSES.md') $licOut

# ---- signing ----------------------------------------------------------------
# HashVault's own binaries are signed here, before the manifest records their hashes
# (third-party DLLs keep their publishers' signatures, if any). With no certificate
# configured, sign.ps1 reports UNSIGNED and changes nothing.
$own = @('hashvault_engine.exe', 'hashvault_cuda.dll') | ForEach-Object { Join-Path $engineOut $_ } | Where-Object { Test-Path $_ }
& (Join-Path $Root 'tools\sign.ps1') -Path $own
if ($LASTEXITCODE -ne 0) { throw 'Signing the engine failed.' }

# ---- manifest ---------------------------------------------------------------
$entries = foreach ($f in Get-ChildItem $engineOut -File | Sort-Object Name) {
  [ordered]@{ name = $f.Name; size = $f.Length; sha256 = (Get-FileHash $f.FullName -Algorithm SHA256).Hash.ToLower() }
}
Write-Text (Join-Path $OutDir 'engine-manifest.json') (ConvertTo-Json @($entries) -Depth 3)

$total = (Get-ChildItem $engineOut -File | Measure-Object Length -Sum).Sum
Write-Host ("Staged {0} engine files ({1:N1} MB): {2} from the build, {3} VC++ runtime. Licences: {4} native, {5} npm." -f `
    (Get-ChildItem $engineOut -File).Count, ($total / 1MB), $ship.Count, $crt.Count, (Get-ChildItem $vcpkgLic -File).Count, $pkgDirs.Count)

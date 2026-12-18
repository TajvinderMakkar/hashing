# Builds app/native/hv_hwid.node using MSVC (x64) and pure N-API headers.
# Works in Node.js, Electron dev, and packaged HashVault.exe via delay-loading.
[CmdletBinding()]
param(
  [string] $NodeHeaders = '',
  [string] $NodeLib = ''
)
$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$nativeDir = Split-Path -Parent $here
$outNode = Join-Path $nativeDir 'hv_hwid.node'
$src = Join-Path $here 'hwid.cpp'

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw 'Visual Studio Build Tools not found.' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio C++ x64 tools not found.' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'

$nodeVer = (node -v).TrimStart('v')
if (-not $NodeHeaders) {
  $cacheBase = Join-Path $env:LOCALAPPDATA "node-gyp\Cache\$nodeVer"
  if (Test-Path (Join-Path $cacheBase 'include\node\node_api.h')) {
    $NodeHeaders = Join-Path $cacheBase 'include\node'
    $NodeLib = Join-Path $cacheBase 'x64\node.lib'
  }
}
if (-not $NodeHeaders -or -not (Test-Path (Join-Path $NodeHeaders 'node_api.h'))) {
  throw "node_api.h not found. Set -NodeHeaders and -NodeLib (e.g. from node-gyp cache for v$nodeVer)."
}
if (-not $NodeLib -or -not (Test-Path $NodeLib)) {
  throw "node.lib not found at $NodeLib."
}

$objDir = Join-Path $env:TEMP ('hv_hwid_build_' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force $objDir | Out-Null
try {
  $cmd = "`"$vcvars`" && cl /nologo /LD /std:c++17 /EHsc /O2 /W4 /WX /guard:cf /sdl /I`"$NodeHeaders`" /Fo`"$objDir\\`" `"$src`" `"$NodeLib`" delayimp.lib /link /DELAYLOAD:node.exe /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /IMPLIB:`"$objDir\hv_hwid.lib`" /OUT:`"$outNode`""
  cmd /c $cmd
  if ($LASTEXITCODE -ne 0) { throw "cl.exe failed with exit code $LASTEXITCODE" }
  Write-Host "Built $outNode"
} finally {
  Remove-Item $objDir -Recurse -Force -ErrorAction SilentlyContinue
}

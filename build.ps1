# Builds dist\one-button-sync.dll. Needs Visual Studio 2022 (C++), an installed OBS Studio,
# and the OBS source tree of the same version.
param(
    [Parameter(Mandatory)][string]$ObsSource,
    [string]$ObsDir = "$env:ProgramFiles\obs-studio",
    [string]$VcVars = "$env:ProgramFiles\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
New-Item -ItemType Directory -Force build, dist | Out-Null

function Invoke-Vc([string]$Command) {
    cmd /c "`"$VcVars`" >nul 2>nul && $Command"
    if ($LASTEXITCODE) { throw "failed: $Command" }
}

# Import library for the installed obs.dll, so OBS itself does not have to be built.
$exports = Invoke-Vc "dumpbin /nologo /exports `"$ObsDir\bin\64bit\obs.dll`""
$names = foreach ($line in $exports) {
    if ($line -match '^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]{8}\s+(\w+)') { $Matches[1] }
}
@('LIBRARY obs.dll', 'EXPORTS') + $names | Set-Content -Encoding ascii build\obs.def
Invoke-Vc "lib /nologo /machine:x64 /def:build\obs.def /out:build\obs.lib"

# obs-config.h may ask for the generated obsconfig.h; the plugin needs nothing from it.
'#pragma once' | Set-Content -Encoding ascii build\obsconfig.h

Invoke-Vc "cl /nologo /utf-8 /std:c++17 /O2 /EHsc /MD /W3 /LD /I`"$ObsSource\libobs`" /Ibuild /Fobuild\ /Fedist\one-button-sync.dll src\plugin.cpp build\obs.lib /link /IMPLIB:build\one-button-sync.lib"
Remove-Item dist\one-button-sync.exp -ErrorAction SilentlyContinue
"built: dist\one-button-sync.dll"

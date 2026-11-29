<#
.SYNOPSIS
  Builds the project on Windows with devkitPro, even if the project path
  contains spaces (make cannot handle those).

.DESCRIPTION
  Maps the project folder to a free drive letter for the duration of the build
  (subst), runs make in the devkitPro MSYS2 shell, and removes the mapping.

.EXAMPLE
  .\tools\build.ps1          # build
  .\tools\build.ps1 clean    # clean
#>
param([string]$Target = '')

$project = Split-Path -Parent $PSScriptRoot
$bash = 'C:\devkitPro\msys2\usr\bin\bash.exe'
if (-not (Test-Path $bash)) { throw "devkitPro not found ($bash). Install it from https://devkitpro.org/wiki/Getting_Started" }

$letter = ('W','V','U','T','S','R','Q','O','N','M') | Where-Object { -not (Test-Path "$($_):\") } | Select-Object -First 1
if (-not $letter) { throw "No free drive letter for subst." }

subst "$($letter):" $project
try {
  $env:MSYSTEM = 'MSYS'
  $drive = $letter.ToLower()
  & $bash -lc "export DEVKITPRO=/opt/devkitpro DEVKITARM=/opt/devkitpro/devkitARM; export PATH=/opt/devkitpro/tools/bin:`$PATH; cd /$drive && make $Target"
  $code = $LASTEXITCODE
} finally {
  subst "$($letter):" /D
}
exit $code

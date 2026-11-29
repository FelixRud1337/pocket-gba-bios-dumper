<#
.SYNOPSIS
  Prints the diagnostic log that the host ROM writes into its .sav file.

.EXAMPLE
  .\tools\read-log.ps1 -SavPath "D:\Saves\gba\common\Pocket GBA BIOS Dumper.sav"

  The log only reaches the SD card after the core was quit on the Pocket
  (Analogue button -> Quit). Starting the ROM again clears the previous log.
#>
param(
  [Parameter(Mandatory = $true)][string]$SavPath,
  [string]$OutPath
)

$LogOffset = 0x4100
$LogEnd = 0x7FF0

$bytes = [IO.File]::ReadAllBytes((Resolve-Path $SavPath))
"Save file: $SavPath ($($bytes.Length) bytes)"
if ($bytes.Length -lt $LogEnd) { throw "Save file too small - the core may not have given the ROM 32 KiB SRAM." }

$len = 0
while ($LogOffset + $len -lt $LogEnd -and $bytes[$LogOffset + $len] -ne 0) { $len++ }
if ($len -eq 0) { "No log found (empty)."; exit 1 }

$text = [Text.Encoding]::ASCII.GetString($bytes, $LogOffset, $len)
"--- log ($len bytes) ---"
$text
if ($OutPath) { [IO.File]::WriteAllText($OutPath, $text); "Saved to $OutPath" }

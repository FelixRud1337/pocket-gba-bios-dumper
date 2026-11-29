<#
.SYNOPSIS
  Extracts and verifies the GBA BIOS from the .sav written by the host ROM.

.EXAMPLE
  .\tools\verify-dump.ps1 -SavPath "D:\Saves\gba\common\pocket-gba-bios-dumper.sav" -OutPath ".\gba_bios.bin"

  Never commit or share the resulting gba_bios.bin - it is Nintendo's code.
#>
param(
  [Parameter(Mandatory = $true)][string]$SavPath,
  [string]$OutPath = ".\gba_bios.bin"
)

$KnownMd5 = 'A860E8C0B6D573D191E4EC7DB1B1E4F6'
$BiosSize = 16384

$bytes = [IO.File]::ReadAllBytes((Resolve-Path $SavPath))
if ($bytes.Length -lt 0x4009) { throw "Save file too small ($($bytes.Length) bytes) - did the host ROM finish?" }

$magic = [Text.Encoding]::ASCII.GetString($bytes, 0x4000, 4)
$crcStored = [BitConverter]::ToUInt32($bytes, 0x4004)
$status = $bytes[0x4008]
"Marker: '$magic'   status: $status (1 = CRC OK on Pocket, 2 = mismatch)"
"CRC32 stored: {0:X8}" -f $crcStored
if ($magic -ne 'PGBD') { Write-Warning "Marker 'PGBD' not found - this .sav may not come from the dumper." }

$bios = New-Object byte[] $BiosSize
[Array]::Copy($bytes, 0, $bios, 0, $BiosSize)

$md5 = [Security.Cryptography.MD5]::Create()
$hash = ([BitConverter]::ToString($md5.ComputeHash($bios)) -replace '-', '')
"MD5: $hash"

if ($hash -eq $KnownMd5) {
  [IO.File]::WriteAllBytes($OutPath, $bios)
  "OK - matches the known GBA BIOS. Written to $OutPath"
} else {
  Write-Warning "MD5 does not match the known GBA BIOS ($KnownMd5). Not writing $OutPath."
  exit 1
}

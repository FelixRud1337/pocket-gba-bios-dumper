<#
.SYNOPSIS
  Prepares a game save so the save dumper can WRITE it to a cartridge.

.DESCRIPTION
  The save dumper (pocket-gba-save-dumper.gba) writes the save that is in its
  own save file, Saves/gba/common/pocket-gba-save-dumper.sav, to the cartridge.
  That file is always 128 KiB. This script makes it from a normal game save:

  - Save of 64 KiB or less (EEPROM 512 B / 8 KiB, SRAM 32 KiB, Flash 64 KiB):
    the save at the start, then at 0x10000 a small block with the marker
    "PGSW", the size and the CRC32, so the Pocket can check that the file is
    complete and that its size matches the cartridge.
  - Save of 128 KiB (e.g. Pokemon Emerald / Ruby / Sapphire): copied as it is
    (no room for a marker). The Pocket uses the cartridge's save size.

  The original save file is not changed. The output is not overwritten if it
  already exists (use -Force to replace it, e.g. on the SD card).

  Before writing, the save dumper first reads the save that is on the
  cartridge and keeps it: after the run, pocket-gba-save-dumper.sav holds the
  cartridge's OLD save. Copy it away (tools/extract-save.ps1).

.EXAMPLE
  .\tools\prepare-write.ps1 -SavPath ".\Pokemon Emerald.sav" -OutPath "F:\Saves\gba\common\pocket-gba-save-dumper.sav" -Force
#>
param(
  [Parameter(Mandatory = $true)][string]$SavPath,
  [Parameter(Mandatory = $true)][string]$OutPath,
  [switch]$Force
)

$FlashSize = 0x20000
$MarkerOffset = 0x10000

function Get-Crc32([byte[]]$data, [int]$length) {
  # Decimal constants: PowerShell reads 0xEDB88320 / 0xFFFFFFFF as negative Int32
  [uint32]$poly = 3988292384   # 0xEDB88320
  [uint32]$all = [uint32]::MaxValue
  $table = New-Object 'uint32[]' 256
  for ($n = 0; $n -lt 256; $n++) {
    [uint32]$c = $n
    for ($k = 0; $k -lt 8; $k++) {
      if ($c -band 1) { $c = [uint32]($poly -bxor ($c -shr 1)) } else { $c = [uint32]($c -shr 1) }
    }
    $table[$n] = $c
  }
  [uint32]$crc = $all
  for ($i = 0; $i -lt $length; $i++) {
    $crc = [uint32]($table[($crc -bxor $data[$i]) -band 0xFF] -bxor ($crc -shr 8))
  }
  return [uint32]($crc -bxor $all)
}

$save = [IO.File]::ReadAllBytes((Resolve-Path $SavPath))
$size = $save.Length
"Save file: $SavPath ($size bytes)"

# Some emulators add 16 bytes of clock data (RTC) at the end. Drop them.
# (In PowerShell the comma binds tighter than +, so every sum needs brackets.)
if (@((0x200 + 16), (0x2000 + 16), (0x8000 + 16), (0x10000 + 16), (0x20000 + 16)) -contains $size) {
  $size -= 16
  Write-Warning "The last 16 bytes (emulator clock data) are left out."
}
$known = @{ 0x200 = 'EEPROM 512 B'; 0x2000 = 'EEPROM 8 KB'; 0x8000 = 'SRAM 32 KB'; 0x10000 = 'Flash 64 KB (or SRAM 64 KB)'; 0x20000 = 'Flash 128 KB' }
if (-not $known.ContainsKey($size)) {
  throw "Unexpected size $size bytes. Expected 512, 8192, 32768, 65536 or 131072 bytes."
}
$crc = Get-Crc32 $save $size
"Type:  $($known[$size])"
"CRC32: {0:X8}  <- the Pocket shows this as 'New save'" -f $crc

$out = New-Object byte[] $FlashSize
for ($i = 0; $i -lt $FlashSize; $i++) { $out[$i] = 0xFF }
[Array]::Copy($save, 0, $out, 0, $size)
if ($size -lt $FlashSize) {
  $marker = [Text.Encoding]::ASCII.GetBytes('PGSW')
  [Array]::Copy($marker, 0, $out, $MarkerOffset, 4)
  $out[$MarkerOffset + 4] = 1   # format version
  $out[$MarkerOffset + 5] = 0
  $out[$MarkerOffset + 6] = 0
  $out[$MarkerOffset + 7] = 0
  [Array]::Copy([BitConverter]::GetBytes([uint32]$size), 0, $out, $MarkerOffset + 8, 4)
  [Array]::Copy([BitConverter]::GetBytes([uint32]$crc), 0, $out, $MarkerOffset + 12, 4)
}

if ((Test-Path $OutPath) -and -not $Force) {
  throw "$OutPath already exists - not overwriting. Copy it away first (it may hold a backup), or use -Force."
}
[IO.File]::WriteAllBytes($OutPath, $out)
"Written: $OutPath ($FlashSize bytes)"
"Next: put the SD card back, start pocket-gba-save-dumper and press R."

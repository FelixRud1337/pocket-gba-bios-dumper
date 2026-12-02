<#
.SYNOPSIS
  Takes the cartridge save out of the .sav file written by the save dumper
  (pocket-gba-save-dumper.gba), checks it and writes it as a normal .sav.

.DESCRIPTION
  The save dumper's own save file is always 128 KiB:
  - Save of 64 KiB or less: the save is at the start, and at 0x10000 there is
    a block with the marker "PGSD", the result, CRC32 values and the log.
    This script cuts the save to its real size and checks the CRC32.
  - Save of 128 KiB (e.g. Pokemon Emerald): the whole file is the save, there
    is no room for the marker and the log. This script prints the CRC32; it
    must be the same as "CRC32 Pocket" on the Pocket's screen.
  - Error: only the marker block and the log are there (status 2-5).

.EXAMPLE
  .\tools\extract-save.ps1 -SavPath "F:\Saves\gba\common\pocket-gba-save-dumper.sav" -OutPath ".\Pokemon Emerald.sav"

.EXAMPLE
  .\tools\extract-save.ps1 -SavPath "F:\Saves\gba\common\pocket-gba-save-dumper.sav" -ShowLog
#>
param(
  [Parameter(Mandatory = $true)][string]$SavPath,
  [string]$OutPath,
  [switch]$ShowLog
)

$MetaOffset = 0x10000
$LogOffset = 0x10100
$FlashSize = 0x20000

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

$typeNames = @{ 0 = 'none'; 1 = 'SRAM 32 KB'; 2 = 'Flash 64 KB'; 3 = 'Flash 128 KB'; 4 = 'EEPROM 512 B'; 5 = 'EEPROM 8 KB'; 6 = 'SRAM 64 KB (reproduction cartridge)' }
$writeNames = @{ 0xF1 = 'written and checked: OK'; 0xF2 = 'refused (data did not arrive intact), cartridge unchanged'; 0xF3 = 'Flash erase FAILED'; 0xF4 = 'write FAILED'; 0xF5 = 'check FAILED: cartridge save differs'; 0xF6 = 'save memory not writable, cartridge unchanged'; 0xFF = 'no answer from the GBA during the write' }
$statusNames = @{ 1 = 'OK'; 2 = 'CRC mismatch'; 3 = 'the GBA read different data twice (contacts?)'; 4 = 'no save memory found'; 5 = 'failed (see log)' }

$bytes = [IO.File]::ReadAllBytes((Resolve-Path $SavPath))
"Save file: $SavPath ($($bytes.Length) bytes)"
if ($bytes.Length -lt $FlashSize) { throw "File too small - expected 128 KiB. Did the core give the ROM its Flash save?" }

$magic = [Text.Encoding]::ASCII.GetString($bytes, $MetaOffset, 4)
if ($magic -eq 'PGSD') {
  $status = $bytes[$MetaOffset + 4]
  $type = $bytes[$MetaOffset + 5]
  $size = [BitConverter]::ToUInt32($bytes, $MetaOffset + 8)
  $crcPocket = [BitConverter]::ToUInt32($bytes, $MetaOffset + 12)
  $crcGba = [BitConverter]::ToUInt32($bytes, $MetaOffset + 16)
  $title = [Text.Encoding]::ASCII.GetString($bytes, $MetaOffset + 0x40 + 20, 12).TrimEnd([char]0, ' ')
  $code = [Text.Encoding]::ASCII.GetString($bytes, $MetaOffset + 0x40 + 32, 4)
  "Game:   $title ($code)"
  "Save:   $($typeNames[[int]$type]), $size bytes"
  "Result: $status = $($statusNames[[int]$status])"
  if ($status -eq 1 -or $status -eq 2) { "CRC32:  GBA {0:X8}, Pocket {1:X8}" -f $crcGba, $crcPocket }
  $writeState = $bytes[$MetaOffset + 6]
  if ($writeState -ne 0) {
    $written = [BitConverter]::ToUInt32($bytes, $MetaOffset + 20)
    "Write:  $($writeNames[[int]$writeState]) (new save CRC32 {0:X8})" -f $written
    "        This file holds the cartridge's OLD save (the backup taken before writing)."
  }

  if ($ShowLog -or $status -ne 1) {
    $len = 0
    while ($LogOffset + $len -lt $FlashSize -and $bytes[$LogOffset + $len] -ne 0 -and $bytes[$LogOffset + $len] -ne 0xFF) { $len++ }
    "--- log ($len bytes) ---"
    [Text.Encoding]::ASCII.GetString($bytes, $LogOffset, $len)
    "--- end of log ---"
  }
  if ($status -ne 1) { Write-Warning "No usable save in this file."; exit 1 }

  $crcFile = Get-Crc32 $bytes $size
  "CRC32 of the extracted save: {0:X8}" -f $crcFile
  if ($crcFile -ne $crcGba) { Write-Warning "CRC32 does not match the GBA's value - not writing."; exit 1 }
  $save = New-Object byte[] $size
  [Array]::Copy($bytes, 0, $save, 0, $size)
} else {
  "No 'PGSD' marker: this is a 128 KiB save (Flash 1M) without log."
  $crcFile = Get-Crc32 $bytes $FlashSize
  "CRC32: {0:X8}  <- must be the same as 'CRC32 Pocket' on the Pocket's screen" -f $crcFile
  $save = New-Object byte[] $FlashSize
  [Array]::Copy($bytes, 0, $save, 0, $FlashSize)
}

if ($OutPath) {
  if (Test-Path $OutPath) { throw "$OutPath already exists - not overwriting. Choose another name." }
  [IO.File]::WriteAllBytes($OutPath, $save)
  "Written: $OutPath ($($save.Length) bytes)"
}

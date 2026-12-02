<#
.SYNOPSIS
  Shows the results of the GBC boot ROM test (research experiment) from the
  .sav file of pocket-gbc-boot-test.gba, and the log.

.EXAMPLE
  .\tools\gbc-test-report.ps1 -SavPath "D:\Saves\gba\common\pocket-gbc-boot-test.sav"

  With -OutDir, every result is also written as files (memory 0x0000-0x08FF
  and I/O 0xFF00-0xFF7F). If a test bit setting ever shows real boot ROM
  data, that file is Nintendo code from your own device: keep it private,
  never upload or share it.
#>
param(
  [Parameter(Mandatory = $true)][string]$SavPath,
  [string]$OutDir
)

$SlotSize = 0xC00
$Meta = 0xB00
$OfsRegs = 1; $OfsMem = 11; $MemLen = 0x900; $OfsIo = $OfsMem + $MemLen; $IoLen = 0x80
$LogOffset = 0x6000; $LogEnd = 0x7FF0
$StatusText = @{ 1 = 'OK'; 2 = 'DIFFERENT FRAMES'; 3 = 'FEW FRAMES'; 4 = 'NO DATA' }

$bytes = [IO.File]::ReadAllBytes((Resolve-Path $SavPath))
"Save file: $SavPath ($($bytes.Length) bytes)"
if ($bytes.Length -lt 0x8000) { throw "Save file too small - the core may not have given the ROM 32 KiB SRAM." }

function U32($o) { [BitConverter]::ToUInt32($bytes, $o) }
function U16($o) { [BitConverter]::ToUInt16($bytes, $o) }

if ($OutDir) { New-Item -ItemType Directory -Force -Path $OutDir | Out-Null }

""
"Bits  Register    Result            Frames ok/bad  Non-zero  CRC32     Start registers"
for ($v = 0; $v -lt 8; $v++) {
  $base = $v * $SlotSize
  $m = $base + $Meta
  $bits = [Convert]::ToString($v, 2).PadLeft(3, '0')
  $magic = [Text.Encoding]::ASCII.GetString($bytes, $m, 4)
  if ($magic -ne 'GBCT') { "{0}   (not run yet)" -f $bits; continue }
  $status = $bytes[$m + 4]
  $value = U32 ($m + 8)
  $good = U16 ($m + 0x0C); $bad = U16 ($m + 0x0E)
  $nonZero = U32 ($m + 0x14); $crc = U32 ($m + 0x18)
  $regs = ''
  if ($good -gt 0) {
    $r = $bytes[($base + $OfsRegs)..($base + $OfsRegs + 9)]
    $regs = "A={0:X2} F={1:X2} BC={2:X2}{3:X2} DE={4:X2}{5:X2} HL={6:X2}{7:X2} SP={9:X2}{8:X2}" -f `
      $r[0], $r[1], $r[2], $r[3], $r[4], $r[5], $r[6], $r[7], $r[8], $r[9]
  } else {
    $last = ($bytes[($m + 0x20)..($m + 0x2F)] | ForEach-Object { '{0:X2}' -f $_ }) -join ' '
    $regs = "last bytes: $last"
  }
  "{0}   0x{1:X8}  {2,-16}  {3,5}/{4,-5}  {5,8}  {6:X8}  {7}" -f $bits, $value, $StatusText[[int]$status], $good, $bad, $nonZero, $crc, $regs
  if ($good -gt 0 -and $OutDir) {
    [IO.File]::WriteAllBytes((Join-Path $OutDir "bits-$bits-mem-0000-08FF.bin"), $bytes[($base + $OfsMem)..($base + $OfsMem + $MemLen - 1)])
    [IO.File]::WriteAllBytes((Join-Path $OutDir "bits-$bits-io-FF00-FF7F.bin"), $bytes[($base + $OfsIo)..($base + $OfsIo + $IoLen - 1)])
  }
  if ($good -gt 0) {
    $io = $base + $OfsIo
    "      I/O: LCDC={0:X2} KEY1={1:X2} FF50={2:X2} FF6C={3:X2} SVBK={4:X2}" -f `
      $bytes[$io + 0x40], $bytes[$io + 0x4D], $bytes[$io + 0x50], $bytes[$io + 0x6C], $bytes[$io + 0x70]
  }
}
""
"Non-zero = bytes in GB memory 0x0000-0x08FF that are not 00. With no"
"cartridge this area reads 00, so 0 means 'nothing visible'. Anything else"
"is worth a closer look."
if ($OutDir) { "Files written to $OutDir (keep them private)." }

$len = 0
while ($LogOffset + $len -lt $LogEnd -and $bytes[$LogOffset + $len] -ne 0) { $len++ }
if ($len -gt 0) {
  ""
  "--- log ($len bytes) ---"
  [Text.Encoding]::ASCII.GetString($bytes, $LogOffset, $len)
}

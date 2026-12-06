# Pocket GBA BIOS Dumper

Dump the BIOS of **your own** Game Boy Advance, using only an **Analogue Pocket**
and a **GBA link cable**. No flash cart, no PC link adapter.
It can also back up the **save of a game cartridge** (SRAM, Flash 64/128 KiB, EEPROM).

**Download:** see [Releases](../../releases). ·
**Step-by-step guide with photos:** [docs/GUIDE.md](docs/GUIDE.md)

![A GBA SP and an Analogue Pocket connected by a link cable, both showing BIOS CRC32 81977335](docs/images/bios-dump-gba-sp-and-pocket.jpg)

*First real run (2026-12-01): the GBA SP (left) sent its BIOS to the Pocket
(right). Both show the same CRC32, `81977335`.*

> **Status: tested on real hardware.** On 2026-12-01, v0.3.1 dumped the BIOS of a
> real **GBA SP** on the first try, with an original Nintendo link cable (AGB-005).
>
> Result of that run (Analogue Pocket, firmware 2.7):
> - Multiboot: payload of 12080 bytes sent in about 3 seconds, result SUCCESS.
> - Transfer: all 16388 bytes with 0 retries, in about 15 seconds.
> - CRC32 `81977335` on both the GBA and the Pocket.
> - MD5 of the dumped BIOS on the PC: `a860e8c0b6d573d191e4ec7db1b1e4f6`,
>   which is the known GBA BIOS. The openFPGA GBA core boots with it and shows
>   the original start screen.
>
> Also verified earlier:
> - In mGBA 0.10.5 (two linked windows, host in **test mode**): the transfer
>   and the CRC check.
> - In mGBA (headless link test, host in **normal mode**, button A): the full
>   multiboot and transfer, with a stand-in for the BIOS multiboot code written
>   from GBATEK. See [test/mgba-link](test/mgba-link/README.md).
>
> Tested so far on a GBA SP. Reports from an original GBA or a Game Boy Micro
> are welcome.
>
> **Test mode:** press **L** instead of A on the start screen to skip multiboot.
> Use this in an emulator: load `payload_mb.gba` directly as player 2.

## Experimental: GBC boot ROM test (research)

`pocket-gbc-boot-test.gba` is a research experiment, not a dumper. It tests
whether undocumented bits of the GBA register `0x04000800` (believed to be the
test pins of the built-in GBC CPU) can leave the GBC boot ROM visible after
switching a GBA SP into GBC mode. The result is shown on the GBA SP screen. Details:
[docs/GBC-BOOT-TEST.md](docs/GBC-BOOT-TEST.md).

## Save dumper (v0.6.0, tested on real hardware)

A second ROM, `pocket-gba-save-dumper.gba`, backs up the **save of a game
cartridge** inserted in the real GBA, over the same cable. It supports SRAM,
Flash 64 KiB, **Flash 128 KiB** (e.g. Pokémon Emerald, which the Pocket's
cartridge tools cannot back up) and EEPROM. Backing up never changes the
cartridge. Since v0.5.0 it can also write a save back (see below).

1. Insert the game into the GBA (switched off). Connect the cable as below.
2. Start `pocket-gba-save-dumper` on the Pocket and press **A**.
3. Hold **START + SELECT** on the GBA and switch it on. The GBA skips the
   game and receives the payload, which shows the game and the save type.
4. **Fast mode (v0.6.0, about 1 second instead of 1 minute; tested on
   real hardware with Flash 128 KiB):** both screens
   ask you to turn the cable around (small plug into the GBA, both stay
   on), then press **A on the GBA**. Or press **B on the Pocket** to keep
   the normal way without turning the cable. See
   [docs/SAVE-DUMPER.md](docs/SAVE-DUMPER.md#fast-mode-v060-turn-the-cable-around).
5. Wait for **CRC OK** and **Saved**, then quit the core.
   For a 128 KiB save, note the CRC32 shown on the Pocket.
   After the fast mode, turn the cable back for the next time.
6. On the PC:
   ```powershell
   .\tools\extract-save.ps1 -SavPath "<SD>\Saves\gba\common\pocket-gba-save-dumper.sav" -OutPath ".\My Game.sav"
   ```

Tested in the mGBA link test with all save types, and on a real **GBA SP**
(2026-12-01/02, AGB-005 cable, START + SELECT boot with the cartridge inserted):

| Cartridge | Save | Result |
|---|---|---|
| Rayman Raving Rabbids (BQ3P) | EEPROM 512 B | CRC `326E684E` on GBA and Pocket, 0 retries |
| NES Classic: The Legend of Zelda (FZLE) | EEPROM 8 KiB | CRC `64EBBCB6`, 0 retries, 4.2 s, **byte-identical** to the save dumped by CartTools in the Pocket's cartridge slot |
| Pokémon Emerald | **Flash 128 KiB** | CRC `AFB8B2FF` on GBA, Pocket and in the `.sav` on the SD card; 30 of 32 sectors carry the game's save signature; transfer took about 1 minute the normal way, about 1 second with fast mode (v0.6.0, 2026-12-04: same CRC, `.sav` byte-identical) |

<p>
<img src="docs/images/save-dump-gba-sp-payload.jpg" width="48%" alt="GBA SP screen: Save Dumper v0.4.1, Pokemon Emerald, Flash 128 KB, CRC32 AFB8B2FF, both reads identical">
<img src="docs/images/save-dump-pocket-crc-ok.jpg" width="48%" alt="Pocket screen: CRC32 GBA and Pocket both AFB8B2FF, CRC OK, Saved">
</p>

*Pokémon Emerald, Flash 128 KiB: the GBA SP reads the save twice
(left), the Pocket receives it and checks the CRC32 (right).*

SRAM and Flash 64 KiB are only emulator tested so far.
Details: [docs/SAVE-DUMPER.md](docs/SAVE-DUMPER.md)

### Writing a save to the cartridge (v0.5.0)

> **Tested on real hardware with three cartridges so far** (EEPROM 512 B,
> EEPROM 8 KiB and Flash 128 KiB, see below). SRAM and Flash 64 KiB writing
> are emulator tested only. Keep a copy of every save you care about before
> you try it on a real cartridge.

The save dumper can also put a save **onto** a cartridge, for example a save
from the Pocket's own GBA core. It works like a swap: the save in
`pocket-gba-save-dumper.sav` goes onto the cartridge, and the cartridge's old
save ends up in that file.

1. On the PC, prepare the file (the original save is not changed):
   ```powershell
   .\tools\prepare-write.ps1 -SavPath ".\My Game.sav" -OutPath "<SD>\Saves\gba\common\pocket-gba-save-dumper.sav" -Force
   ```
   (Copy away any backup that is still in that file first.)
2. Start `pocket-gba-save-dumper`, press **R**, then **A**. Start the GBA with
   **START + SELECT** as for a backup.
3. The GBA first **reads the old save** (the backup). The Pocket then shows
   both CRC32 values. **Hold SELECT and press A** to write, or **B** to cancel
   (nothing changes).
4. The Pocket stores the backup, the GBA writes the new save and reads it
   back to check it. Then quit the core. Running the write again puts the old
   save back.

Supports SRAM, EEPROM, Flash 64 KiB and 128 KiB (the known chips from
Macronix, Sanyo, Panasonic, SST and Atmel). It recognises **reproduction
cartridges** that have SRAM instead of Flash, and does not send Flash
commands to them. (v0.4.x changed 3 bytes of the save on such a cartridge
while reading; fixed in v0.5.0.) A 128 KiB save does not fit a repro with
64 KiB SRAM; the tool refuses it.

Real hardware tests (GBA SP, original link cable). Each time a backup was
written back over a newer save, read back and checked OK, and the game showed
the old save again:

| Game | Save | Backup written | Over newer save |
|---|---|---|---|
| Rayman Raving Rabbids (2026-12-02) | EEPROM 512 B | `326E684E` | `2F042FB8` |
| NES Classic: The Legend of Zelda (2026-12-03) | EEPROM 8 KiB | `64EBBCB6` | `D663A49D` |
| Pokémon Emerald (2026-12-03) | Flash 128 KiB | `AFB8B2FF` | `FED7E82A` |

SRAM and Flash 64 KiB writing are still emulator tested only.

### Converting saves on the PC (new, emulator tested)

`tools/save-convert.py` (Python, no extra packages) changes a save so it fits
somewhere else, for example a Pokémon Emerald/Ruby/Sapphire/FireRed/LeafGreen
save for a **reproduction cartridge with a 64 KiB chip** and back, the EEPROM
byte order some emulators use, or a plain size change. It never changes the
input file. Details and test results: `docs/SAVE-CONVERTER.md`.

```
python tools/save-convert.py info "Pokemon Emerald.sav"
python tools/save-convert.py pokemon-to-64k "Pokemon Emerald.sav" "Emerald 64k.sav"
```

## Why

The openFPGA GBA core for the Pocket needs `gba_bios.bin`. That file is
Nintendo's copyrighted code, so you have to dump it from a console you own.
The existing link cable dumper ([FIX94](https://github.com/FIX94/gba-link-cable-dumper))
needs a GameCube or Wii. This project uses the Pocket itself as the host.

## How it works (short)

1. The Pocket runs the openFPGA GBA core with the free
   [Cult-of-GBA BIOS](https://github.com/Cult-of-GBA/BIOS) and this host ROM.
2. The host sends a small payload to the real GBA by **multiboot**, using a
   software implementation, because the free BIOS has no `MultiBoot` SWI.
3. The payload reads the GBA's BIOS and sends it back over the cable.
4. The host writes it into SRAM. The Pocket stores that as a `.sav` file.
5. `tools/verify-dump.ps1` extracts `gba_bios.bin` and checks its MD5.

Details: [docs/PROTOCOL.md](docs/PROTOCOL.md)

## What you need

- Analogue Pocket with the openFPGA **Spiritualized GBA** core
- Cult-of-GBA `bios.bin` as `Assets/gba/common/gba_bios.bin` (temporarily)
- A GBA, GBA SP or Game Boy Micro (the DS and DS Lite have no link port).
  Remove the cartridge.
- An original-style **GBA link cable** (AGB-005). GBC cables don't work in this mode.
  - small **purple** plug -> **Pocket**
  - large **grey** plug -> **GBA**

## Usage

A longer guide with photos and a troubleshooting table is in
[docs/GUIDE.md](docs/GUIDE.md).

1. Copy `pocket-gba-bios-dumper.gba` to `Assets/gba/common/` on the Pocket's SD card.
2. Connect the cable, with no cartridge in the GBA.
3. Start the ROM on the Pocket (openFPGA -> Game Boy Advance) and press **A**.
4. Switch the GBA on. It should show the payload screen and a CRC32.
5. Wait until the Pocket shows **CRC OK** and **Saved to SRAM** (photo at the top).
6. **Quit the core** (Analogue button -> Quit), so the Pocket writes the `.sav`.
7. On the PC:
   ```powershell
   .\tools\verify-dump.ps1 -SavPath "<SD>\Saves\gba\common\pocket-gba-bios-dumper.sav"
   ```
8. If the MD5 matches, replace `Assets/gba/common/gba_bios.bin` with the dumped file.

The `.sav` file is named after the ROM file. If you renamed the `.gba`, use
that name.

### When something goes wrong

The ROM writes a diagnostic log into its `.sav`. Quit the core first, even if
the ROM seems stuck, then run:

```powershell
.\tools\read-log.ps1 -SavPath "<SD>\Saves\gba\common\pocket-gba-bios-dumper.sav"
```

If the start screen shows **SRAM: MISSING**, the core gave the ROM no save
memory. Then neither the dump nor the log can be stored.

## Building

Requires [devkitPro](https://devkitpro.org/wiki/Getting_Started) (devkitARM + libtonc).

On Windows, from PowerShell. This also works if the path contains spaces:

```powershell
.\tools\build.ps1
```

Or in the devkitPro MSYS2 shell, or on Linux/macOS (path without spaces):

```sh
make
```

Output: `host/pocket-gba-bios-dumper.gba` and `save-host/pocket-gba-save-dumper.gba`

### Emulator link test (optional, Linux)

Runs the host in normal mode against a second emulated GBA in mGBA, including
the real multiboot. `run-save-test.sh` does the same for the save dumper with
every save type. See [test/mgba-link/README.md](test/mgba-link/README.md).

Every push is also built by GitHub Actions (`devkitpro/devkitarm` container).
The ROM can be downloaded from the run's artifacts.

### Making a release

Actions → **Release** → *Run workflow* (enter the tag, e.g. `v0.4.1`), or push
a tag `v*`. The workflow builds both ROMs, packs them with the tools, guides and
licences into `pocket-gba-dumper-<tag>.zip`, and creates a **draft** release.
Nothing is published until you open the draft and press *Publish release*.

## Legal

This repository contains **no** Nintendo code and must never contain a BIOS dump.
Dump only hardware you own. Don't share the resulting `gba_bios.bin`.

## Credits

See [NOTICE.md](NOTICE.md).

## License

MIT. See [LICENSE](LICENSE).

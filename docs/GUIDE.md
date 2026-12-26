# Step-by-step guide

This guide shows, step by step, how to use an **Analogue Pocket** and a
**GBA link cable** to back up the **BIOS** of your own Game Boy Advance, and to
back up a GBA cartridge's **save** or put a save **onto** a cartridge
(including 128 KB Flash saves like Pokémon Emerald).

You don't need a PC link adapter, a flash cart or a GameCube.

## Which part do I need?

The download has **two programs**. Each one does its own job and keeps its own
file on the SD card, so they never overwrite each other.

| I want to… | Program on the Pocket | Cartridge in the GBA? | Go to |
|---|---|---|---|
| get the BIOS of my GBA (usually once) | `pocket-gba-bios-dumper` | **no** | [Part 1](#part-1-back-up-the-bios) |
| back up the save of a game | `pocket-gba-save-dumper`, button **A** | yes | [Part 2](#part-2-back-up-a-cartridge-save) |
| put a save onto a game (e.g. from the Pocket's GBA core) | `pocket-gba-save-dumper`, button **R** | yes | [Part 3](#part-3-put-a-save-onto-a-cartridge) |

Do the [Setup](#setup-once) first. The parts don't depend on each other: you can
go straight to Part 2 without doing Part 1.

[README](../README.md)

![A GBA SP and an Analogue Pocket after the first BIOS dump, both showing CRC32 81977335](images/bios-dump-gba-sp-and-pocket.jpg)

*First test on 1 December 2026: GBA SP on the left, Pocket on the right. Both
show the same checksum (CRC32 `81977335`), so the BIOS arrived without errors.*

---

## What you need

| What | Note |
|---|---|
| Analogue Pocket | with the openFPGA **Spiritualized GBA** core |
| A GBA, GBA SP or Game Boy Micro | The DS and DS Lite do **not** work (no link port) |
| A **GBA link cable** (AGB-005 or compatible) | A Game Boy Color cable does not work |
| A Windows PC | to extract the result with PowerShell |
| The files from the download | `pocket-gba-bios-dumper.gba`, `pocket-gba-save-dumper.gba` and the `tools` folder |

**Plug the cable in the right way round:**

- small **purple** plug → **Pocket**
- large **grey** plug → **GBA**

## Setup (once)

1. Put the Pocket's SD card into the PC.
2. Copy both `.gba` files to `Assets/gba/common/` on the SD card.
3. The GBA core needs a file `Assets/gba/common/gba_bios.bin`. If you don't
   have a real BIOS yet, use the free
   [Cult-of-GBA BIOS](https://github.com/Cult-of-GBA/BIOS) (`bios.bin`) for now
   and rename it to `gba_bios.bin`.
4. Put the SD card back into the Pocket.

---

## Part 1: Back up the BIOS

Program: **pocket-gba-bios-dumper**. Result: `gba_bios.bin` for the Pocket's
GBA core.

1. **No cartridge** in the GBA. Connect the cable (purple → Pocket, grey → GBA).
2. On the Pocket, start **openFPGA → Game Boy Advance → pocket-gba-bios-dumper**.
3. Press **A** on the Pocket (not L).
4. Switch the GBA **on**. It loads the small program from the Pocket and shows
   "Pocket GBA BIOS Dumper (payload)" and a CRC32.
5. Wait (about 20 seconds) until the Pocket shows **CRC OK** and
   **Saved to SRAM** (like in the photo above).
6. **Important:** quit the core (**Analogue button → Quit**). Only then does
   the Pocket write the file to the SD card.
7. Put the SD card into the PC. Open PowerShell in the unzipped download folder
   and type (replace `F:` with your SD card's drive letter):

   ```powershell
   .\tools\verify-dump.ps1 -SavPath "F:\Saves\gba\common\pocket-gba-bios-dumper.sav"
   ```

8. If the script says **"OK - matches the known GBA BIOS"**, the download
   folder now contains `gba_bios.bin`. Use it to replace
   `Assets/gba/common/gba_bios.bin` on the SD card. Done.

---

## Part 2: Back up a cartridge save

Program: **pocket-gba-save-dumper**, button **A**. Result: a normal `.sav`
file that emulators and the Pocket's GBA core can use. Backing up **only
reads**. It never changes the save on the cartridge.

1. Switch the GBA **off** and insert the game. Connect the cable.
2. On the Pocket, start **pocket-gba-save-dumper** and press **A**.
3. On the GBA, **hold START + SELECT** while switching it on. This way the GBA
   doesn't start the game but waits for the Pocket.
4. The GBA shows the game and the save type, and reads the save twice
   ("Read twice, both the same"; the photo shows an older version):

   ![GBA SP with Save Dumper v0.4.1: Pokémon Emerald, Flash 128 KB, CRC32 AFB8B2FF](images/save-dump-gba-sp-payload.jpg)

5. Both screens now offer **FAST MODE**. Choose one:
   - **Fast (about 1 second):** pull out both plugs, turn the cable around
     (small purple plug into the **GBA**, large grey plug into the Pocket),
     keep both switched on and press **A on the GBA**.
   - **Normal (about 1 minute for 128 KB):** press **B on the Pocket** and
     leave the cable as it is.

   Wait until the Pocket shows **CRC OK** and **Saved**. After the fast way,
   turn the cable back (small plug into the Pocket) for the next time.

   ![Pocket after the save dump: CRC32 GBA and Pocket both AFB8B2FF, CRC OK, Saved](images/save-dump-pocket-crc-ok.jpg)

   **For 128 KB saves, write down the CRC32**, you need it in a moment.

6. Quit the core (**Analogue button → Quit**).
7. On the PC, in PowerShell:

   ```powershell
   .\tools\extract-save.ps1 -SavPath "F:\Saves\gba\common\pocket-gba-save-dumper.sav" -OutPath ".\My Game.sav"
   ```

   The script shows the CRC32. It must match the one on the Pocket.

Tested on a real GBA SP:

| Game | Save | Result |
|---|---|---|
| Rayman Raving Rabbids | EEPROM 512 B | CRC OK |
| NES Classic: The Legend of Zelda | EEPROM 8 KB | CRC OK, identical to CartTools |
| Pokémon Emerald | Flash 128 KB | CRC OK, about 1 minute (fast mode: about 1 second, identical file) |

SRAM and Flash 64 KB are only tested in the emulator so far.

---

## Part 3: Put a save onto a cartridge

Program: **pocket-gba-save-dumper**, button **R**.

> **New in v0.5.0, tested on real hardware with three cartridges so far**
> (see the table below; SRAM and Flash 64 KB not yet). Use a cartridge
> whose save you don't mind losing for your first try, and keep a copy of
> every save you care about.

This copies a save file **onto** the cartridge, for example a save from the
Pocket's own GBA core. The tool first reads the cartridge's old save and keeps
it, so you can undo it.

1. Copy away `Saves\gba\common\pocket-gba-save-dumper.sav` from the SD card
   if it still holds a backup you want to keep.
2. On the PC, in PowerShell (your save file is not changed):

   ```powershell
   .\tools\prepare-write.ps1 -SavPath ".\My Game.sav" -OutPath "F:\Saves\gba\common\pocket-gba-save-dumper.sav" -Force
   ```

   The script shows a CRC32. Write it down.
3. Switch the GBA **off**, insert the game, connect the cable.
4. On the Pocket, start **pocket-gba-save-dumper** and press **R**. It shows
   the save it is going to write. Press **A**.
5. On the GBA, **hold START + SELECT** while switching it on.
6. The GBA reads the cartridge's old save. The Pocket then shows:
   - **Cartridge now:** the CRC32 of the old save
   - **New save:** the CRC32 from step 2

   If everything looks right, **hold SELECT and press A**. To stop, press
   **B**: nothing changes, neither on the cartridge nor on the SD card.
7. Wait. Don't switch anything off. The GBA writes the save and then reads it
   back to check it. The Pocket shows **"written and checked: OK"**.
8. Quit the core (**Analogue button → Quit**). The `.sav` file on the SD card
   now holds the cartridge's **old** save. To undo, run step 4 to 8 again.

Tested on a real GBA SP (a backup written back over a newer save, and the game
showed the old save again):

| Game | Save | Result |
|---|---|---|
| Rayman Raving Rabbids | EEPROM 512 B | written and checked: OK |
| NES Classic: The Legend of Zelda | EEPROM 8 KB | written and checked: OK |
| Pokémon Emerald | Flash 128 KB | written and checked: OK, under 3 minutes in all |

If something goes wrong, the Pocket shows one of these messages:

| Message | What it means |
|---|---|
| "The file and the cartridge save have different sizes." | The save belongs to a different game or a different cartridge type. Nothing was written. |
| "The file is 128 KB, the cartridge has 64 KB SRAM." | A reproduction cartridge with a patched game. The save would have to be converted first. Nothing was written. |
| "Unknown Flash chip" | The tool doesn't know how to write this chip. Nothing was written. |
| "CHECK failed" | The cartridge save is different from what was written. Keep the `.sav` file (it holds the old save) and try again. |

---

## Troubleshooting

| Problem | Fix |
|---|---|
| The GBA only shows the Nintendo logo or starts the game | Hold START + SELECT a bit longer while switching on. For the BIOS dump, don't insert a cartridge. |
| "No cartridge found." | Switch the GBA off, take the cartridge out, push it back in firmly, try again. |
| The Pocket waits and nothing happens | Check the cable: purple plug in the Pocket, grey plug in the GBA. A GBC cable doesn't work. |
| The start screen shows **SRAM: MISSING** | The core gave the program no save memory. Check the core version. |
| PowerShell says "running scripts is disabled" | Start it like this instead: `powershell -ExecutionPolicy Bypass -File .\tools\verify-dump.ps1 -SavPath "..."` |
| Anything else | Quit the core and run `.\tools\read-log.ps1` (BIOS) or `.\tools\extract-save.ps1 -ShowLog` (save). The log shows where it stopped. |

## Legal

Only back up hardware and games that **you own**. Don't share `gba_bios.bin`
or the BIOS dumper's `.sav` (it contains the BIOS). This project contains no
Nintendo code.

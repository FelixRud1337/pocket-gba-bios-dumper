# Anleitung (Deutsch)

Diese Anleitung erklärt Schritt für Schritt, wie du mit dem **Analogue Pocket**
und einem **GBA-Linkkabel**

1. das **BIOS** deines eigenen Game Boy Advance sicherst, und
2. den **Spielstand** eines GBA-Moduls sicherst (auch 128-KB-Flash wie bei
   Pokémon Smaragd).

Du brauchst dafür keinen PC-Adapter, kein Flash-Modul und keinen GameCube.

[English guide](GUIDE.md) · [README](../README.md)

![GBA SP und Analogue Pocket nach dem ersten BIOS-Dump: beide zeigen CRC32 81977335](images/bios-dump-gba-sp-and-pocket.jpg)

*Erster Test am 1. Dezember 2026: Links der GBA SP, rechts der Pocket. Beide
Geräte zeigen dieselbe Prüfsumme (CRC32 `81977335`), also ist das BIOS
fehlerfrei angekommen.*

---

## Was du brauchst

| Was | Hinweis |
|---|---|
| Analogue Pocket | mit dem openFPGA-Core **Spiritualized GBA** |
| Einen GBA, GBA SP oder Game Boy Micro | DS und DS Lite gehen **nicht** (kein Link-Anschluss) |
| Ein **GBA-Linkkabel** (AGB-005 oder baugleich) | Ein Game-Boy-Color-Kabel funktioniert nicht |
| Einen PC mit Windows | zum Auspacken der Datei mit PowerShell |
| Die Dateien aus dem Download | `pocket-gba-bios-dumper.gba`, `pocket-gba-save-dumper.gba` und den Ordner `tools` |

**Das Kabel richtig herum anstecken:**

- kleiner **lila** Stecker → **Pocket**
- großer **grauer** Stecker → **GBA**

## Vorbereitung (einmalig)

1. Lege die SD-Karte des Pocket in den PC.
2. Kopiere beide `.gba`-Dateien nach `Assets/gba/common/` auf der SD-Karte.
3. Der GBA-Core braucht eine Datei `Assets/gba/common/gba_bios.bin`. Wenn du
   noch kein echtes BIOS hast, nimm vorübergehend das freie
   [Cult-of-GBA-BIOS](https://github.com/Cult-of-GBA/BIOS) (`bios.bin`) und
   benenne es in `gba_bios.bin` um.
4. SD-Karte zurück in den Pocket.

---

## Teil 1: BIOS sichern

1. **Kein Modul** im GBA. Kabel anstecken (lila → Pocket, grau → GBA).
2. Auf dem Pocket: **openFPGA → Game Boy Advance → pocket-gba-bios-dumper**
   starten.
3. Auf dem Pocket **A** drücken (nicht L).
4. Den GBA **einschalten**. Er lädt jetzt das kleine Programm vom Pocket und
   zeigt „Pocket GBA BIOS Dumper (payload)“ und eine CRC32.
5. Warten (etwa 20 Sekunden), bis der Pocket **CRC OK** und **Saved to SRAM**
   zeigt (wie im Foto oben).
6. **Wichtig:** Den Core beenden (**Analogue-Taste → Quit**). Erst dann
   schreibt der Pocket die Datei auf die SD-Karte.
7. SD-Karte in den PC. PowerShell im entpackten Download-Ordner öffnen und
   eingeben (`F:` durch den Laufwerksbuchstaben deiner SD-Karte ersetzen):

   ```powershell
   .\tools\verify-dump.ps1 -SavPath "F:\Saves\gba\common\pocket-gba-bios-dumper.sav"
   ```

8. Wenn das Skript **„OK - matches the known GBA BIOS“** meldet, liegt im
   Download-Ordner die Datei `gba_bios.bin`. Ersetze damit `Assets/gba/common/gba_bios.bin`
   auf der SD-Karte. Fertig.

---

## Teil 2: Spielstand eines Moduls sichern

Der Save-Dumper **liest nur**. Er schreibt nie etwas auf das Modul, dein
Spielstand bleibt also unverändert.

1. Den GBA **ausschalten** und das Spiel einstecken. Kabel anstecken.
2. Auf dem Pocket **pocket-gba-save-dumper** starten und **A** drücken.
3. Am GBA **START + SELECT gedrückt halten** und dabei einschalten. So
   startet der GBA nicht das Spiel, sondern wartet auf den Pocket.
4. Der GBA zeigt das Spiel, die Speicherart und liest den Spielstand zweimal
   („Both reads identical“):

   ![GBA SP mit Save Dumper v0.4.1: Pokémon Smaragd, Flash 128 KB, CRC32 AFB8B2FF](images/save-dump-gba-sp-payload.jpg)

5. Warten, bis der Pocket **CRC OK** und **Saved** zeigt. Bei 128 KB dauert
   das etwa eine Minute, bei kleinen Spielständen nur Sekunden.

   ![Pocket nach dem Spielstand-Dump: CRC32 GBA und Pocket beide AFB8B2FF, CRC OK, Saved](images/save-dump-pocket-crc-ok.jpg)

   **Bei 128 KB die CRC32 notieren**, du brauchst sie gleich zum Vergleich.

6. Den Core beenden (**Analogue-Taste → Quit**).
7. Am PC in PowerShell:

   ```powershell
   .\tools\extract-save.ps1 -SavPath "F:\Saves\gba\common\pocket-gba-save-dumper.sav" -OutPath ".\Mein Spiel.sav"
   ```

   Das Skript zeigt die CRC32. Sie muss mit der auf dem Pocket übereinstimmen.

Getestet am echten GBA SP:

| Spiel | Speicher | Ergebnis |
|---|---|---|
| Rayman Raving Rabbids | EEPROM 512 B | CRC OK |
| NES Classic: The Legend of Zelda | EEPROM 8 KB | CRC OK, identisch mit CartTools |
| Pokémon Smaragd (DE) | Flash 128 KB | CRC OK, etwa 1 Minute |

SRAM und Flash 64 KB sind bisher nur im Emulator getestet.

---

## Wenn etwas nicht klappt

| Problem | Lösung |
|---|---|
| GBA zeigt nur das Nintendo-Logo oder startet das Spiel | Beim Einschalten START + SELECT länger gedrückt halten. Beim BIOS-Dump kein Modul einstecken. |
| „No cartridge found.“ | GBA aus, Modul einmal herausnehmen und fest wieder einstecken, neu versuchen. |
| Pocket wartet und nichts passiert | Kabel prüfen: lila Stecker im Pocket, grauer im GBA. Ein GBC-Kabel geht nicht. |
| Start-Bildschirm zeigt **SRAM: MISSING** | Der Core hat dem Programm keinen Speicher gegeben. Core-Version prüfen. |
| PowerShell sagt „Ausführung von Skripts ist deaktiviert“ | Stattdessen so starten: `powershell -ExecutionPolicy Bypass -File .\tools\verify-dump.ps1 -SavPath "..."` |
| Etwas anderes | Core beenden und `.\tools\read-log.ps1` (BIOS) bzw. `.\tools\extract-save.ps1 -ShowLog` (Spielstand) ausführen. Das Protokoll zeigt, wo es hängt. |

## Rechtliches

Sichere nur Geräte und Spiele, die **dir gehören**. Gib die Datei
`gba_bios.bin` und die `.sav` des BIOS-Dumpers (sie enthält das BIOS) nicht
weiter. Dieses Projekt enthält keinen Nintendo-Code.

# Third-party code and credits

| Component | Author | License | Used for |
|---|---|---|---|
| [gba-link-connection](https://github.com/afska/gba-link-connection) v8.0.5 (`third_party/gba-link-connection/`) | Rodrigo Alfonso (afska) | MIT (see `third_party/gba-link-connection/LICENSE`) | Async multiboot, raw Multi-Play transfers |
| BIOS read method (`MidiKey2Freq` trick), in `payload/source/main.c` | Dark Fader (*GBA BIOS Dumper*); FIX94 ([gba-link-cable-dumper](https://github.com/FIX94/gba-link-cable-dumper)) | MIT (FIX94, see `third_party/licenses/FIX94-gba-link-cable-dumper.txt`) | Reading the BIOS on the real GBA |
| Save type detection, EEPROM read packets and EEPROM size test, in `save-payload/source/main.c` | FIX94 ([gba-link-cable-dumper](https://github.com/FIX94/gba-link-cable-dumper), `libSave.c`), based on SendSave by Chishm | MIT (FIX94, see `third_party/licenses/FIX94-gba-link-cable-dumper.txt`) | Reading cartridge saves on the real GBA |
| [Cult-of-GBA BIOS](https://github.com/Cult-of-GBA/BIOS) | DenSinH, fleroviux | MIT | Free BIOS so the Pocket core can boot the host. **Not included**, users download it themselves. |
| [libtonc](https://github.com/gbadev-org/libtonc) | J. Vijn and contributors | MIT (see `third_party/licenses/libtonc.txt`) | Text output, IRQ, input (the save payload draws its own text since v0.8.0) |
| [Spiritualized GBA core](https://github.com/spiritualized1997/openFPGA-GBA) | Spiritualized | see its repository | GBA core on the Analogue Pocket |

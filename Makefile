# Builds both tools. Each payload is built first and embedded into its host ROM.
#   host/pocket-gba-bios-dumper.gba       reads the GBA BIOS
#   save-host/pocket-gba-save-dumper.gba  reads a cartridge save (read only)
# Run from the devkitPro MSYS2 shell (or any shell with devkitARM + libtonc).

.PHONY: all payload host save-payload save-host clean

all: host save-host

payload:
	@$(MAKE) --no-print-directory -C payload

host: payload
	@mkdir -p host/data
	@cp payload/payload_mb.gba host/data/payload.bin
	@$(MAKE) --no-print-directory -C host
	@echo
	@echo "Built: host/pocket-gba-bios-dumper.gba"

save-payload:
	@$(MAKE) --no-print-directory -C save-payload

save-host: save-payload
	@mkdir -p save-host/data
	@cp save-payload/save_payload_mb.gba save-host/data/payload.bin
	@$(MAKE) --no-print-directory -C save-host
	@echo
	@echo "Built: save-host/pocket-gba-save-dumper.gba"

clean:
	@$(MAKE) --no-print-directory -C payload clean
	@$(MAKE) --no-print-directory -C host clean
	@$(MAKE) --no-print-directory -C save-payload clean
	@$(MAKE) --no-print-directory -C save-host clean
	@rm -f host/data/payload.bin save-host/data/payload.bin

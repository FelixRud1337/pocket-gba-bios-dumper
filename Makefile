# Builds both tools. Each payload is built first and embedded into its host ROM.
#   host/pocket-gba-bios-dumper.gba       reads the GBA BIOS
#   save-host/pocket-gba-save-dumper.gba  reads a cartridge save (read only)
#   gbc-test/host/pocket-gbc-boot-test.gba  GBC boot ROM experiment (research)
#   link-meter/host/pocket-link-meter.gba    measures the link port (research)
# Run from the devkitPro MSYS2 shell (or any shell with devkitARM + libtonc).

.PHONY: all payload host save-payload save-host gbc-payload gbc-test link-payload link-meter clean

all: host save-host gbc-test link-meter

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

gbc-payload:
	@$(MAKE) --no-print-directory -C gbc-test/payload

gbc-test: gbc-payload
	@mkdir -p gbc-test/host/data
	@cp gbc-test/payload/gbc_payload_mb.gba gbc-test/host/data/payload.bin
	@$(MAKE) --no-print-directory -C gbc-test/host
	@echo
	@echo "Built: gbc-test/host/pocket-gbc-boot-test.gba"

link-payload:
	@$(MAKE) --no-print-directory -C link-meter/payload

link-meter: link-payload
	@mkdir -p link-meter/host/data
	@cp link-meter/payload/link_meter_payload_mb.gba link-meter/host/data/payload.bin
	@$(MAKE) --no-print-directory -C link-meter/host
	@echo
	@echo "Built: link-meter/host/pocket-link-meter.gba"

clean:
	@$(MAKE) --no-print-directory -C payload clean
	@$(MAKE) --no-print-directory -C host clean
	@$(MAKE) --no-print-directory -C save-payload clean
	@$(MAKE) --no-print-directory -C save-host clean
	@$(MAKE) --no-print-directory -C gbc-test/payload clean
	@$(MAKE) --no-print-directory -C gbc-test/host clean
	@$(MAKE) --no-print-directory -C link-meter/payload clean
	@$(MAKE) --no-print-directory -C link-meter/host clean
	@rm -f host/data/payload.bin link-meter/host/data/payload.bin save-host/data/payload.bin gbc-test/host/data/payload.bin

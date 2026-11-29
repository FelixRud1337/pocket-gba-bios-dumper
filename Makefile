# Builds the payload first, embeds it into the host ROM.
# Run from the devkitPro MSYS2 shell (or any shell with devkitARM + libtonc).

.PHONY: all payload host clean

all: host

payload:
	@$(MAKE) --no-print-directory -C payload

host: payload
	@mkdir -p host/data
	@cp payload/payload_mb.gba host/data/payload.bin
	@$(MAKE) --no-print-directory -C host
	@echo
	@echo "Built: host/pocket-gba-bios-dumper.gba"

clean:
	@$(MAKE) --no-print-directory -C payload clean
	@$(MAKE) --no-print-directory -C host clean
	@rm -f host/data/payload.bin

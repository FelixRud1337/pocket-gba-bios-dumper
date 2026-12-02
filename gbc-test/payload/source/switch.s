@ Switch the GBA into its built-in GBC mode. Written from the public GBATEK and
@ gbdev wiki descriptions (no code copied).
@
@ This routine is copied to IWRAM at 0x03006000 and called there (ARM state),
@ so it keeps running even if a test-bit setting disturbs EWRAM. It is
@ position independent (the only data is read PC-relative).
@
@   r0 = value written to the undocumented register 0x04000800
@
@ 1. write r0 to 0x04000800
@ 2. DISPCNT bit 3 ("CGB mode") can only be set by code inside the BIOS, so
@    let the BIOS write DISPCNT: SWI 0x0B CpuSet, one 16-bit unit.
@ 3. SWI 0x02 Halt: the BIOS writes 0 to HALTCNT, and with DISPCNT bit 3 set
@    this starts GBC mode. It does not return.

    .section .text
    .arm
    .align 2
    .global gbc_switch_code, gbc_switch_code_end
gbc_switch_code:
    mov     r4, #0x04000000
    add     r5, r4, #0x800
    str     r0, [r5]                @ 0x04000800 = test value
    add     r0, pc, #(dispcnt_value - . - 8)   @ source (PC-relative)
    mov     r1, r4                  @ destination: DISPCNT
    mov     r2, #1                  @ 1 unit, 16-bit, copy
    swi     0x0B0000                @ CpuSet
    swi     0x020000                @ Halt -> GBC mode
1:  b       1b
    .align 2
dispcnt_value:
    .hword  0x0408                  @ BG2 on + bit 3 (CGB mode), as the BIOS uses
    .hword  0
gbc_switch_code_end:

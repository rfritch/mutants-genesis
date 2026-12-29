| Sega Genesis / Mega Drive 68000 Vector Table, Header, Startup, VBlank & H-Int ISRs
| Start-up code and interrupts

    .section .text.boot, "ax"
    .global _start
    .global vblank_count
    .global hud_split_enabled
    .global pal0_hud_cram
    .global pal0_bg_cram

| 0x000000 - 0x0000FF: 68000 Exception Vector Table
_vectors:
    .long   0x00FFFF00          | 00: Initial SP (top of 64KB Work RAM)
    .long   _start              | 04: Initial PC
    .long   _exc_halt           | 08: Bus Error
    .long   _exc_halt           | 0C: Address Error
    .long   _exc_halt           | 10: Illegal Instruction
    .long   _exc_ignore         | 14: Zero Divide
    .long   _exc_ignore         | 18: CHK
    .long   _exc_ignore         | 1C: TRAPV
    .long   _exc_ignore         | 20: Privilege Violation
    .long   _exc_ignore         | 24: Trace
    .long   _exc_ignore         | 28: Line A
    .long   _exc_ignore         | 2C: Line F
    .rept   12
    .long   _exc_ignore
    .endr
    .long   _exc_ignore         | 60: Spurious Interrupt
    .long   _exc_ignore         | 64: Level 1
    .long   _exc_ignore         | 68: Level 2 (Ext)
    .long   _exc_ignore         | 6C: Level 3
    .long   _hint_isr           | 70: Level 4 (H-Int: scanline 31 HUD->Playfield CRAM swap!)
    .long   _exc_ignore         | 74: Level 5
    .long   _vblank_isr         | 78: Level 6 (VBlank!)
    .long   _exc_ignore         | 7C: Level 7 (NMI)
    .rept   32
    .long   _exc_ignore
    .endr

| 0x000100 - 0x0001FF: Official Sega Mega Drive / Genesis ROM Header
_header:
    .ascii  "SEGA MEGA DRIVE "                          | 0x100: Console name (16)
    .ascii  "FAN PROJECT     "                          | 0x110: Copyright (16)
    .ascii  "MUTANTS                                         " | 0x120: Domestic name (48)
    .ascii  "MUTANTS                                         " | 0x150: Overseas name (48)
    .ascii  "GM MUTANTS0-01"                            | 0x180: Serial (14)
    .word   0x0000                                      | 0x18E: Checksum (patched by build.py)
    .ascii  "J               "                          | 0x190: I/O support (3-btn / 6-btn) (16)
    .long   0x00000000                                  | 0x1A0: ROM start
    .long   0x003FFFFF                                  | 0x1A4: ROM end (4 MB)
    .long   0x00FF0000                                  | 0x1A8: RAM start
    .long   0x00FFFFFF                                  | 0x1AC: RAM end
    .ascii  "            "                              | 0x1B0: SRAM (none) (12)
    .ascii  "            "                              | 0x1BC: Modem (12)
    .ascii  "UNOFFICIAL FAN PROJECT, NOT FOR SALE    "  | 0x1C8: Memo (40)
    .ascii  "JUE             "                          | 0x1F0: Region (16)

| 0x000200: Cold Boot Startup
_start:
    move    #0x2700, %sr        | Disable all interrupts during init

    | TMSS Check (Genesis Model 1 VA6+ / Model 2 / BlastEm / ares)
    move.b  0xA10001, %d0
    andi.b  #0x0F, %d0
    beq.s   .skip_tmss
    move.l  #0x53454741, 0xA14000   | "SEGA"
.skip_tmss:

    | Read VDP status to clear pending latch
    tst.w   0xC00004

    | Hold Z80 bus & reset during RAM init
    move.w  #0x0100, 0xA11100
    move.w  #0x0100, 0xA11200

    | Zero all 64KB Work RAM (0xFF0000..0xFFFF00, leaving top 256B for SP)
    lea     0xFF0000, %a0
    moveq   #0, %d0
    move.w  #(0xFF00/4)-1, %d1
.clr_ram:
    move.l  %d0, (%a0)+
    dbf     %d1, .clr_ram

    | Copy initialized .data from ROM (__data_rom) to RAM (__data_start)
    lea     __data_rom, %a0
    lea     __data_start, %a1
    move.w  #__data_words, %d0
    beq.s   .no_data
    subq.w  #1, %d0
.cp_data:
    move.w  (%a0)+, (%a1)+
    dbf     %d0, .cp_data
.no_data:

    | Silence PSG immediately
    lea     0xC00011, %a0
    move.b  #0x9F, (%a0)
    move.b  #0xBF, (%a0)
    move.b  #0xDF, (%a0)
    move.b  #0xFF, (%a0)

    | Jump to C main()
    jsr     main
.hang:
    bra.s   .hang

| -------------------------------------------------------------------------
| Level 6 VBlank ISR
| -------------------------------------------------------------------------
_vblank_isr:
    movem.l %d0-%d1/%a0-%a1, -(%sp)
    addq.l  #1, vblank_count
    clr.w   hint_fired

    | If HUD raster split is enabled, load HUD Palette 0 (16 words) during VBlank
    | so lines 0..31 draw the crisp arcade HUD, then H-Int swaps Palette 0 back to Stage BG!
    tst.w   hud_split_enabled
    beq.w   .vb_done
    lea     0xC00004, %a1
    move.w  #0x8F02, (%a1)          | auto-increment 2 before a CRAM write
    cmpi.w  #2, hud_split_enabled
    beq.w   .vb_select
    move.l  #0xC0000000, (%a1)      | CRAM 0x00
    lea     0xC00000, %a1
    lea     pal0_hud_cram, %a0
    .rept 8
    move.l  (%a0)+, (%a1)
    .endr
    bra.w   .vb_done
.vb_select:
    move.l  #0xC0200000, (%a1)      | CRAM 0x20: heroes of the upper row
    lea     0xC00000, %a1
    lea     sel_top_cram, %a0
    .rept 24
    move.l  (%a0)+, (%a1)
    .endr
.vb_done:
    movem.l (%sp)+, %d0-%d1/%a0-%a1
    rte

| -------------------------------------------------------------------------
| Level 4 H-Int ISR (fires once at scanline 31: bottom of 32px HUD!)
| Swaps CRAM Palette 0 from HUD -> Stage Background in 8 longwords (~1 HBlank)
| -------------------------------------------------------------------------
_hint_isr:
    tst.w   hud_split_enabled
    beq.w   .hi_ret
    tst.w   hint_fired
    bne.w   .hi_ret
    move.w  #1, hint_fired
    movem.l %a0-%a1, -(%sp)
    lea     0xC00004, %a1
    move.w  #0x8F02, (%a1)
    cmpi.w  #2, hud_split_enabled
    beq.w   .hi_select
    move.l  #0xC0000000, (%a1)      | CRAM 0x00: the stage's colours
    lea     0xC00000, %a1
    lea     pal0_bg_cram, %a0
    .rept 8
    move.l  (%a0)+, (%a1)
    .endr
    movem.l (%sp)+, %a0-%a1
    rte
.hi_select:
    move.l  #0xC0200000, (%a1)      | CRAM 0x20: heroes of the lower row
    lea     0xC00000, %a1
    lea     sel_bot_cram, %a0
    .rept 24
    move.l  (%a0)+, (%a1)
    .endr
    movem.l (%sp)+, %a0-%a1
.hi_ret:
    rte

_exc_halt:
    stop    #0x2700
    bra.s   _exc_halt

_exc_ignore:
    rte

    .section .bss
    .align 2
vblank_count:       .ds.l 1
hud_split_enabled:  .ds.w 1
hint_fired:         .ds.w 1
pal0_hud_cram:      .ds.w 16
pal0_bg_cram:       .ds.w 16

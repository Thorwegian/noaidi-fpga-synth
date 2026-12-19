; high_file.s -- DMEM's high file, for the co-simulation and the chip check
;
; Copyright © 2026 Thor H. Linløkken <thj@thj.no>
; License: CERN-OHL-S v2
;
; DMEM is two files, 0x000-0x7FF and 0xC00-0xFFF, in two blocks of a bank
; that share their rows: a register of the high file and the register 0x800
; below it are on one row of two blocks. Every row here names a register of
; the high file, read or written, as a word or as a pair, and nothing writes
; the low file's registers on the same rows: a block picked wrongly shows as a
; register of either file that differs.
;
; The registers and the block every check shares, and the two rows at the top
; that count the passes run (RUN_COUNT wraps), so that `csp match` runs the
; model for exactly as many passes as the chip did:
        .reg A_, 0x060
        .reg B_, 0x061
        .reg C_, 0x062
        .reg D_, 0x063
        .dword W_, 0x064
        .dword V_, 0x066
        .reg S_, 0x068
        .reg T_, 0x069
        .block ITEM
        .field X, 1
        .field Y, 1
        .field Z, 1
        .field SPARE, 5
        .end
        .reg RUN_ONE, 0x3FD
        .reg RUN_COUNT, 0x3FE
        ADD3   RUN_ONE, 0, =1.0, ZERO
        MACW   RUN_COUNT, RUN_COUNT, RUN_ONE, =#1
; a block of the high file, and the file's last eight registers
        .block HIGH
        .field P, 1
        .field Q, 1
        .field R, 1
        .field U, 1
        .field PAIR, 2
        .field TOP_EVEN, 1
        .field TOP_ODD, 1
        .end
            IDX    i, =#0xC40, 0
            IDX    j, =#0xFF8, 0
            MAC      [i+R], 0, [i+P], =0.5              ; an even word of it, from an even word of it
            ADD3     [i+U], 0, [i+Q], A_                ; an odd word, from an odd word and the low file
            MAC.d    [i+PAIR], B_, W_                   ; a pair written in place, from the low file
            MAC.d    V_, C_, [i+PAIR]                   ; the pair read, into the low file
            MAC      S_, 0, [i+R], [i+U]                ; two words of it into the low file
            ADD3     [j+TOP_EVEN], 0, [j+TOP_ODD], [i+R] ; the file's last pair, and both index registers
            IDX    i, =#0x800, 0
            MAC      [i+5], 0, [j+TOP_EVEN], =1.0       ; a word of it to a sink

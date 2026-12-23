# The CSP, second revision: the machine

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

*Draft. How the chip runs the programs `csp2_isa.md`
describes; the rules it is built to are the measured ones of
`gowin_oss_notes.md` (section 0 grades every claim). The numbers here
are the GW2AR-18's as this project measured them, not the datasheet's
promise.*

## 0. The rules this machine is built to

Each of these cost the first revision a fault that took a day to find;
the second revision takes them as given.

1. **The block's own registers are the registers on its pins.** A block
   RAM samples its address, data and write enable on its clock and reads
   through its output register (UG285-1.4E p6, the read modes; DS226-2.7E
   p36, table 3-14: 0.31 ns from the output register against 2.26 ns from
   the address); the DSP has input, pipeline and output registers
   (UG287-1.4E p6, table 3-2; p30, table 4-10; the blocks as graphs in
   `gowin_primitives.md`). The logic before a pin
   ends in an ordinary flip-flop, which the nextpnr with the block RAM
   and DSP timing arcs times; the silicon takes about 0.82 of what
   the tool reports for the fabric. Nothing is placed by hand: the first
   revision's fabric registers beside every block were a workaround for
   a tool that timed no pin path, and with the patched tool and no
   constraints its memories came through four boots of four. The one
   path that did not, the DSP's operands, is measured again here; if the
   acceptance wants those registers beside the block, that is one
   measured exception, not a building block.
2. **No row read while written.** A block reads the row on its address
   pins on every clock, idle or not, and a row read on one port in the
   clock the other port writes it can lose the write — "performing read
   and write operations to the same address at the same time is not
   allowed" (UG285-1.4E p6 and p24, note 1), found on the board before it
   was found in the document. Idle read ports are parked on a row
   nothing writes; the probe and the write window are placed in cycles no
   instruction reads. Two clocks on one block are allowed and used (the
   FIFO, IMEM's load, the sink pages): with two clocks "the same time"
   is any overlap of edges, so each such block states why its two ports
   never meet on a row — pointers that cannot coincide, a fetch port
   parked during the load, a page nothing reads while it is written. A
   row polled on one clock and written on the other is forbidden by the
   same sentence; single bits (the commit, the hold, the test tone, the
   read pointer back) cross through flip-flops.
3. **Only a register cuts a path.** A mux rearranged in the RTL does not
   survive synthesis; depth is the synthesiser's view of the cone.
4. **The design meets 73.728 MHz on every seed, or it is redesigned.** A
   seed is a probe: when seeds differ, the fingerprint of what each
   loses names the path. The clock is the audio timebase and never
   moves.
5. **Three acceptances that do not imply one another**: the chip's own
   self-test with operands that change every pass (what the CSP
   computes), the register image read back (what the firmware wrote),
   and the baseline take through the Essentia comparison with the
   valley floor (what it sounds like). All three on every seed, from the
   first bitstream.

## 1. The pipeline

```mermaid
flowchart LR
    F[F: the program counter, IMEM's pin register] --> D1[D1: IMEM's output register<br/>captured; the op field into<br/>the ROM's address register]
    D1 --> D2[D2: the ROM's address pins<br/>driven from that register]
    D2 --> D3[D3: the ROM's output register<br/>captured]
    D3 --> A[A: the control word in a register of ours<br/>operand addresses: index bits beside offset bits<br/>loops pushed and ended, indexes stepped]
    A --> R1[R1: DMEM's three copies<br/>read pins are registers<br/>idle ports and banks parked]
    R1 --> R2[R2: the words in the blocks' output registers]
    R2 --> E1[E1: the words picked and formatted]
    E1 --> E1b[E1b: the arithmetic<br/>the DSP's operands into registers<br/>the logic unit<br/>IDX written, the sum registered]
    E1b --> E2[E2: the DSP's own input registers sample<br/>the operand registers, nothing between]
    E2 --> E3[E3: the DSP computes]
    E3 --> E4[E4: the product captured]
    E4 --> E5[E5: reduced, saturated or wrapped<br/>the result registered]
    E5 --> E6[E6: the flags from the registered half-zeros and signs<br/>the element's copies written]
    E5 --> W[W: write pins are registers<br/>the write lands at the next edge]
```

A row presented to IMEM in cycle *k* is in A in *k*+4, the cycle the assembler
calls its issue (`FIRST_ISSUE_CYCLE`, 4, for the program's first row); the
cycles below count from there.

| stage | cycle | what happens | what is a register |
|---|---|---|---|
| F | −4 | the program counter, a register, drives IMEM's address pins | the program counter |
| D1 | −3 | IMEM's output register holds the row; a register takes it, and its op field into the ROM's address register (parked while held) | IMEM's own register; the row, its pc, the ROM's pin register |
| D2 | −2 | the ROM's address pins are driven from that register | the ROM's own register |
| D3 | −1 | the ROM's output register holds the control word; a register takes it | the control word, captured |
| A | 0 | the control word is out of the ROM's register; each operand's address is formed by mode (direct, the index's bits beside the offset's, the immediate); a `LOOP` is pushed, a loop's last row repeats or ends it and steps its index register; the read rows of DMEM's blocks are chosen, the idle banks and the other file's block parked | the addresses, the control word, the row's fields, DMEM's read pins |
| R1 | 1 | DMEM's three copies sample their pins | the blocks' own |
| R2 | 2 | the words are in the blocks' output registers; registers take them as they come | the words, captured |
| E1 | 3 | the words picked (the pair of the address's file, its odd or even half, or the immediate) and formatted | the operands |
| E1b | 4 | A and Y in the accumulator's format; the multiply-add's operands formed (ADD3's sum saturated here); MIN, MAX, SEL and ANDXOR; an `IDX` written (the sum registered one stage, so a flop drives the element-copy LUT-RAM) | the multiply-add's operand registers; the logic result; the index registers and copies |
| E2 | 5 | the block's input registers sample the operand registers | the block's own input registers |
| E3 | 6 | the multiply-add computes | the block's own output register |
| E4 | 7 | the product is out of the block and captured | the product, captured |
| E5 | 8 | the sum reduced to its destination, saturated or wrapped; DMEM's write enables, row and words decoded; the result registered for the flags | the write registers; the result, captured |
| E6 | 9 | negative and zero picked from four bits registered at the end of E5 (the zero of each 18-bit half of the result, the sign at each width); the flags written, and inside a vector loop the element's copies (the zero detect and the copies' element decode on the end of E5's saturation and result mux were the core's longest fabric path, 12 levels; a cycle here, `STATE_LATENCY` 5 to 6, costs the control program 2 cycles a pass) | the flags; the copies |
| W | 9 | the write registers drive DMEM's write pins (or a sink word's); the write lands at the edge after | the registers on the pins |

The numbers the assembler schedules by follow from the table. A result is
readable by a row issued **9** cycles after the row that wrote it (its read
pins are driven at 1, the write is sampled at the end of 9, so a reader at
issue + 9 samples one edge later and never meets it on a row). The flags
are in their registers from cycle 9, which a `SEL`
reads in its E1b (4): a reader issues **5** cycles after the writer, which
the assembler takes (rev 1's `SKIP`, reading in R2, needed 7). An
`IDX` writes its index at the end of its E1b; a row's A reads it **5**
cycles after the `IDX` issues; the four rows between are rows that do not
use that index register, or NOPs the assembler lays itself. The sum is registered one stage into E1b so a flop,
not the raw adder, drives the element-copy LUT-RAM pins. A loop's repeat is decided in A and redirects the
program counter: the four rows behind the loop's last, in D3, D2, D1 and F,
are discarded, so a repeat costs **4** cycles. A vector loop's row is known
in D2, from the op field captured in D1 (the ROM's rows 1 and 2 are the
vector loops'), one cycle after the body's first row went out for element
0: the row fetched in that cycle is killed, and from then on the front end
fetches each body row once an element of the round, the element's number
riding down the pipeline with the row — **1** bubble to enter, **0** to
leave. The decision in D2 is compares and muxes on registered values: the
row's numbers as the assembler laid them (the body's last row in `imm`,
the first round from the count's high bits), the row after the one in D2
registered a stage before, the round's last element kept rather than its
size; a scalar loop's repeat is not in the decision's head — it has its
priority at the program counter's mux and the state keeps nothing from a
row it kills (with the repeat and the subtractions in the chain this
path was the chip's longest, 11 levels). In A the loop's own index is the element's (the base stepped by the
stride, by element); the other index and the flags are the element's
private copies, sixteen of each, written by its own `IDX` (E1b) and `CMP`
(E6) and read through to the registers until then; the last element's
land in the registers too.

No block RAM output feeds logic and no logic feeds a block RAM pin: IMEM's
row, the ROM's control word, DMEM's words and the write FIFO's head are each
captured by a register before anything reads them, and the ROM's address
register and DMEM's read registers are the pins. A block's pins have a
register of their own: the program counter's next value is registered in
each of IMEM's four slices, DMEM's write in each block of each copy, the
sink area's write in each of its blocks (`keep`, or yosys merges the copies).
The tool times no path into a pin, and one register driving six blocks'
pins across the chip dropped an address bit on some boots (a voice's
level written 0x400 low; the first revision's fault, met again).

E2 exists so that nothing but a register is in front of the DSP's input pins:
the logic before a block's pin is not timed (rule 1), and E1b's operand logic
is the longest in the core (with the operand
pick in the same stage the report fell from 160 to 90 MHz, which is why E1 and
E1b are two). The first version of
this core formed the operands in E1 straight into the pins; what the board made of
that, and of this, is in section 4.

The front end has no hazard check, no stall, no skip counter per element
and no 64-way select: the depth that the first revision's seeds reported as
10–13 LUT levels into the private index register is here a block read
plus short selects from registers. The latencies are the assembler's and the
model's (`csp.hpp`: `result_latency`, `state_latency`, `index_latency`,
`jump_penalty`) and the RTL's (`csp_pkg.sv`); the co-simulation checks that
the chip issues in the cycle the model counts.

## 2. The memories

| memory | blocks | ports | rule |
|---|---|---|---|
| IMEM, the instruction memory | 4 × (1024 × 18): four word slices of one qword row, the same address on all four, not replicas | A: the SPI load on the SPI clock, with the CSP held; B: the fetch | a dual-clocked block: the load crosses no logic; a row is two 36-bit dwords on the wire (`memory_map.md`) |
| decode ROM | 1 × (1024 × 18) | A: this word's row; B: the next word's | loaded with the program, as one image |
| DMEM, the data memory | 12 × (1024 × 18): a copy for each of the three read ports (R, X and Y), each an even and an odd bank for the aligned pairs, each bank a block for the low file (`0x000–0x7FF`) and a block for the high file (`0xC00–0xFFF`, the upper half of its rows: the lower half are the rows the sink area's addresses name, and nothing writes them); every copy takes every write | A: the write (every copy); B: a read | parked on a row nothing writes when no instruction reads; both blocks of a bank answer a read, a register takes each pair, and the pair of the address's file is picked after it; the write from a registered word; the probe reads on the pass's last cycle, after the window's last write has landed |
| the write FIFO | 1 × (512 × 36), holding 511: one 36-bit wire dword an entry | A: the SPI write, on the SPI clock; B: the pop | the one queue in the system (the firmware keeps a *pending* bit per word, no queue of its own): it crosses the clocks, lands a group of writes in one pass, and holds the boot image while it lands 48 a pass; its depth is a size. The two ports never meet: the pointers cannot coincide on a row that holds data, and when the FIFO is empty the read port idles one row *behind* the head, not on the row the next write takes — the first revision idled on the head and hid the lost first word behind a decoy write. Landscaping to consider under the map's rule: a port of the firmware's own into DMEM would leave only the crossing |
| sink area | 6 × (1024 × 18): three pairs of blocks, a pair a page each | both ports read: port A of each block is an even read port of the partial pipeline's six, port B the odd one above it, and the page a read was made from picks the block that answers; a write takes port A of the block it lands in for one clock | the double buffer: the partials read the active page on every clock and the CSP writes the shadow page, whose port A nobody listens to, so its words land at any time; the pages swap at the pass boundary. The firmware's words (through the pass's window) go to both pages, so that a flip keeps them, and take the active page's port A too: the window lies in the pass's last sample after the issue slots, when the pipeline parks every port on the zero word, the row nothing writes |

Thirty-nine of the chip's forty-six blocks are in use: the twenty-four
above, the partial pipeline's fourteen and the test tone's sine table.

## 3. The budget

| resource | first revision (parked seed 4) | second revision, measured (`2611b2b`) | placed (`9a0224a`, the default seed) | of |
|---|---|---|---|---|
| flip-flops | 12193 | 11920 | 10431 | 15552 (67 %) |
| LUT4 | 10906 | 9053 | 11187, and 3246 ALU | 20736 (54 %) |
| block RAM | 35 | 43 | 40 | 46 (87 %) |
| LUT-RAM (RAM16SDP4) | — | 17 | 83 | 648 (13 %) |
| DSP (MULT) | the multiply-add | 6 × 36, 13 × 18, 4 × 9 | 30 × `MULT18X18`, 2 × `MULT36X36`, 1 × `MULTALU36X18` | 48, 12 and 24 |

The second revision came in where it aimed. The SVF's ~6000 reset flops
and the front end's per-element state brought the flip-flops down; the
decoder's and the hazard check's LUTs and the 16-way selects (not the
64-way) cut the LUT4, and dropping INTERP, ACC and SKIP took it
from 10906 to **9053 (52 % → 44 %)**. **Block RAM is the tightest
resource at 87 %** — IMEM's four slices, the decode ROM, DMEM's twelve
blocks, the write FIFO, the sink area's six, the partial pipeline's
fourteen, the half-band resampler's histories and the test tone's sine
table — and the flip-flops stand at 67 % of the fabric's packing limit
described below. A LUT-RAM cell takes six flip-flop sites with it when
it is placed: the 10431 are the netlist's 9933 flip-flops and six for
each of the 83 cells. That is why the resampler's eight histories share
a block: as 224 LUT-RAM cells they took 1344 sites, the count stood at
12587 (81 %), and the legaliser found no placement. The two effects
sends cost 611 sites, the difference between two placements with and
without them (`2b0e591` at 9840, `f7bdf93` at 9229).

Over nine placements of `2b0e591` (the default seed and seeds 1 to 8,
`--freq 73.728`) the CSP's clock came to 80.8 to 94.2 MHz, 87.4 on
average. On four of the nine the worst path ends in a read-row register
of DMEM, on two in the I2S transmitter's data word, and on one each in
IMEM's row register, the output low-pass's sum and the SPI bus's system
dword. Seed 7 meets the clock and fails the hold check by 0.15 ns: two
flip-flops of the S/PDIF block's channel-status register, four tiles
apart, take the I2S bit clock with 1.36 ns of skew, the clock being a
flip-flop's output routed as a signal. nextpnr reports that as an error
and exits 1, which stops the `pnr.json` recipe.

DMEM's high file was costed the same way: nine placements of `d18ecc8`
came to 78.0 to 89.7 MHz, 85.0 on average, against 86.9 to 95.0 and 91.2
for the same seeds without the high file (`89aba23`). On seed 5, the
slowest with it, the worst path of
both is from a vector loop's element to the R copy's read-row registers:
5.3 ns of logic in both, and 7.5 ns of routing with the high file against
6.1 without.

A slice is one LUT4 and one flip-flop, and the chip has six usable
flip-flops for every eight LUTs: the fourth slice pair of each unit has
registers that need a patch from Gowin (DS226-2.7E p9, figure 2-2;
`gowin_primitives.md` section 4), so 2592 units give 20 736 LUT4 and
15 552 flip-flops. The flip-flop count is the packing limit, which is why
the first revision's last cut, five registered candidates for the
private index, could not be placed at 58 % of the LUTs.

## 4. Placement and the flow

Nothing is placed by hand. The blocks' own registers are the pin
registers (rule 1), the fabric between registers is the tool's to place
and time, and the design gives it chains short enough that every seed
meets the clock — the acceptance says whether it does. The first
revision placed a fabric register beside every block pin, flip-flop by
flip-flop, and measured the rule as *observed*, not proved
(`gowin_oss_notes.md` section 0): the second revision does not inherit
it. The one path it measured as failing without placement, the DSP's
operands, is where the acceptance looks first.

The flow is the pinned bitstream generator and the nextpnr with the
block RAM and DSP timing arcs. Synthesis starts *without*
`-nowidelut`: the first revision added it when its netlists, already
carrying the placed registers and the 64-way selects, hung the
legaliser on the wide-LUT clusters; whether a simpler netlist places
with them was never tried. The flag comes back only if this netlist
hangs — measured, not inherited.

## 5. The pass

A pass is every fourth 96 kHz sample, 24 kHz, 3072 cycles.

| cycles | what |
|---|---|
| 0 … 3007 | instructions issue, one a cycle at most, in the assembler's schedule |
| 3008 … 3017 | the pipeline drains |
| 3018 … 3065 | the write window: up to 48 of the firmware's writes popped from the FIFO; each is on the FIFO's head two cycles after its pop (3020 … 3067), a register of `csp_pass` takes it, the core's write registers the cycle after, and DMEM samples it one cycle on, 1486 … 1533 |
| 3069 | the pass counter, for the next pass, is asked for through the same registers (sampled at 3070) into input register 0x040 — while the CSP runs; held, the register keeps the number of the pass after the last one that ran, so a frozen chip's state matches the model's |
| 3070 | the probe asks for its pair: the R copy's read registers take the probe's row, in the block of its file |
| 3071 | the probe's read pins are driven from those registers; its words are out in the cycle after, the next pass's first, and the pair of its file is picked in the second |

Of the 3008 issue cycles the synth's control program takes 2487, in 128
rows, with every modulation path wired, and 823, in 47 rows, with no LFO
wired. `csp asm --noaidi` prints the first figure and the firmware's boot
the loaded program's; `make sim-csp-cosim` prints the figure of each wiring
it runs.

Every DMEM pin, read and write, is a register of the core's: the rows with the
parked ones already chosen, the banks' enables already decoded (a word write takes one
bank, a dword one both, register 0 neither). The logic before a block's pin is the one
path the tool does not time (rule 1); the first version of this core had a write mux
and the address-zero decode between its registers and the pins, and its first board
run failed at 102 MHz against a report of 161.

The sink pages flip at the pass boundary; the partials always read one
complete pass.

## 6. Loading and acceptance

The firmware holds the CSP, writes the instruction rows and the decode
ROM's rows as one image, writes the wiring through the FIFO, and
releases; the wire is in nines (a command nonet, an 18-bit address,
36-bit dwords: `memory_map.md`, conventions), so every dword is one row of
one block. The register file outlives the firmware's reset, so the boot
zeroes every register between the self-test and the image, and the image
wires every channel and voice the program's loops run (their counts are
the sound engine's, `app/main/sound_engine.hpp`), used or not: a loop runs every element
with whatever its registers hold. Then, before the first note:

1. the **self-test**: a program of its own, built at boot as the control
   program is and run before it, whose checks use operands that change
   every pass (`MAC`,
   `IDX`); the counts are printed and compared with the model's. A stale
   operand on any path shows here as a fraction of passes wrong;
2. **`csp verify`**: every register the firmware wrote, read back through
   the probe; sent again while they differ, the count printed;
3. the **baseline takes** through `tools/lab`: the sequence played on each
   of the lab's presets (SawBass, then Galaxy), loaded by Bank Select and
   Program Change,
   recorded, checked with Essentia, compared with its benchmark's
   envelope, pitch classes, centroid, partials and valley floor.

A bitstream is accepted when all three pass at 73.728 MHz; a seed sweep
of a design change runs all three on every seed. `tools/lab/acceptance.py`
runs the three on the board as one command (the bitstream loaded, the
firmware reset, each preset loaded and seen on the console to be loaded, its
sequence recorded, checked and
compared) and writes the recordings, the tables, the plots, the MP3s and a
`verdict.json` to a directory; its exit status is the verdict.

## 7. What the first revision taught, by fault

| fault | found by | the rule it became |
|---|---|---|
| a boot image with ONE zero, the synth silent | `csp verify` | no row read while written (the probe's row); parked read ports |
| the FIFO losing a batch's first words | the dumps against the playing consensus | the idle read port was on the row the next write took (rule 2); it idles one row behind, and the decoy write goes |
| a stale operand on 15 % of passes, the arpeggio 11 % short, noise under the tone | the self-test's changing-operand counts; the valley floor | the front end's depth: a ROM, not a decoder; no hazard check; 16 not 64 |
| a store landing with address bits dropped | the five-word test | the write from a registered word |
| the report's frequency sorting nothing | the seed table | the report is the fabric's; the silicon is 0.82 of it; the pin arcs come from the patched tool |
| a mux rearranged, 10 → 17 levels | a build | only a register cuts a path |

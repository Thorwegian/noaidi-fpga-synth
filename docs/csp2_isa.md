# The CSP, second revision: the instruction set

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

*Draft for issue #231. What a program may write and assume; the machine
that runs it is `csp2_architecture.md`. The first revision is the branch
of #222, `feat/222-csp-switchover`, with its own documents; nothing of it
is kept here for reference.*

The second revision keeps what the first proved and drops what the chip
measured as unaffordable: a fixed program per sample, three-operand
saturating arithmetic, dwords (register pairs), sinks as stores, loops with
fixed counts — and in place of a decoder in logic, a decode read from a
block RAM; in place of an adder on every operand, addresses made by
putting bits side by side; in place of a hazard check in hardware, a
schedule the assembler proves. The rules behind each choice are
measured ones (`gowin_oss_notes.md`, section 0); where this document
says *because*, the number is there.

## 0. Decisions

Taken on issue #231; the text below is written to them.

| decided | what | where |
|---|---|---|
| 2026-10-18 | the row is a qword (72 bits) | section 2 |
| 2026-10-18 | no hardware interlock: the window's placement is the guarantee | section 8 |
| 2026-10-18 | the sink area stays six replicas of two pages, twelve blocks | `csp2_architecture.md` section 2 |
| 2026-11-13 | the sink area reads on both ports of its blocks: three pairs of pages, six blocks (#358) | `csp2_architecture.md` section 2 |
| 2026-10-18 | the wire is in nines: a command nonet, an 18-bit address (two nonets), dwords of four nonets | `memory_map.md`, conventions |
| 2026-12-20 | IMEM holds 1024 rows, a row as four word slices in four blocks | section 2 |

## 1. A program

- **One pass every fourth sample, 24 kHz** (#268). A pass is 3072
  cycles; instructions issue in the first 3008, one per cycle at most,
  from the top of the program every pass to its `END` row — the
  assembler's last row, where the fetch parks until the next pass
  (#271): IMEM's 1024 rows hold the program and whatever an earlier one
  left past it, and only the program runs. There are no branches:
  conditional work is a select (`SEL`), and every loop has a fixed
  count. Every pass runs the same instructions in the same cycles.
- **The schedule is static.** Every operation has a fixed latency
  (section 8), and the assembler places each instruction so that its
  operands are ready when it issues: it inserts the waits, counts the
  cycles, and refuses a program that does not fit a pass. The chip has
  no interlock to fall back on; a program the assembler accepts is
  correct by construction, and the reference model, the cosim and the
  chip's self-test check that the assembler's count is the chip's.
- **Results are visible at once**, from the program's point of view: an
  instruction reads the newest value of every register, including one
  written by the instruction before it. The assembler makes that true
  by waiting; the program does not see the wait.
- **Firmware writes ride the swap**, as before: the firmware's register
  writes queue up and are applied in a window at the end of the pass the
  swap commits, with the partial pages swapping at the same boundary.
- **Programs load with the CSP held**, and the decode ROM loads with
  them (section 4): a program and its decode are one image.

## 2. The row

One instruction is one **row**, a qword (72 bits), read from four block RAMs of
1024 × 18, a word from each (54 bits from three blocks would have dropped the
immediate to 6 bits and a mode from each operand; the budget has the
four). Each field goes straight into a register of the stage that uses
it; no field is decoded from another.

| bits | field | contents |
|---|---|---|
| 71:64 | `op` | the row of the decode ROM (section 4) |
| 63:60 | `cond` | the flag a conditional tests (section 6), or 0 |
| 59:48 | `r` | the result operand: mode (2) and address or offset (10) |
| 47:36 | `x` | the first source operand, the same shape |
| 35:24 | `y` | the second source operand, the same shape |
| 23:0 | `imm` | an 18-bit Q4.14 immediate with 6 bits to spare, or a loop's numbers (section 5) |

All-zero is `NOP` with no operands, so cleared or unwritten memory does
nothing.

## 3. Operands and addressing

An operand field is a 2-bit mode and 10 bits:

| mode | meaning | the 10 bits |
|---|---|---|
| 0 | direct | a register, 0–1023 (the lower half of the low file; section 7) |
| 1 | `i` + offset | the offset, 0–1023 |
| 2 | `j` + offset | the offset |
| 3 | the immediate (`x` or `y`); for `r`: no result | — |

**Indexed addresses are made by concatenation, not addition.** An index
register holds the address of a *block* — a voice, a channel, an LFO
record — and every block has a **power-of-two stride**, so the block's
address has zeros in its low bits and the offset fits them: the
operand's address is the index's high bits with the offset's low bits
beside them, wiring, no carry chain. The offset is a ten-bit field, and
the graph keeps every block a loop walks at a power-of-two stride, which
is the layout's rule (section 7).

The **index registers `i` and `j`** hold full addresses, reach both files
of DMEM and the sink area, and are set by `IDX` (section 4) or stepped by
a loop. Inside a vector loop (section 5) the loop's own index is the
element's, and the other index may be the element's private one, set
by an `IDX` in the body.

An **immediate** in `x` or `y` is the row's `imm` field as an 18-bit
Q4.14 value: a constant takes no register.

## 4. Operations: the decode ROM

The `op` field is the address of a row in a block RAM of 1024 × 18 that
holds the **control word**: what the datapath does, with no logic
between the row and the stage registers. Every variant is a row — a
`MAC` from zero, a `MAC` accumulating into its result, a dword `MAC` are
three rows — so the assembler's encoding is a table and the decode is a
read.

The control word:

| bits | field | values |
|---|---|---|
| 17:15 | unit | none, multiply-add, logic, shift, loop, index |
| 14:12 | writes | nothing, a word (a register, or a sink word by its address), a dword (a register pair), index `i`, index `j` |
| 11:10 | A source | zero, `r` (update in place) |
| 9 | reads X | X is read: from DMEM, or the immediate |
| 8 | dword Y | Y is a register pair |
| 7:6 | condition kind | none, select by `cond`, set the flags |
| 5 | reads Y | Y is read |
| 4 | spare | |
| 3 | wrap | the sum wraps instead of saturating (phase accumulators) |
| 2:0 | sub-operation | the unit's operation: MAC, ADD3, CMP, ABS; MIN, MAX, SEL, ANDXOR; scalar or vector loop on `i` or `j`; `i` or `j` for `IDX` |

The two reads bits and the A source say which of DMEM's three
read ports a row uses (R when the A source is `r`, X, Y); the
ports it does not use are parked on a row nothing writes, so that an
operand field the row ignores can never meet a write under the row rule.

The operations, by family (the mnemonics are the first revision's where
the operation is the same):

| family | rows | operation |
|---|---|---|
| multiply-add | `MAC`, `MAC` in place, `MAC.d`, `MACW` (wrapping) | R = A + X × Y, A by the A-source bits |
| add | `ADD3` | R = A + X + Y |
| compare | `CMP` | R = X − Y, the flags set |
| subtract | `SUB` | R = X − Y |
| select | `SEL` | R = `cond` clear ? X : Y |
| min, max, abs | `MIN`, `MAX`, `ABS` | as named |
| logic | `ANDXOR` | R = (X & Y) ^ A |
| logic, the flags set | `TST`, with no result | Z and N of X & Y |
| shift | `SHIFT` | R = A × 2^Y |
| front end | `LOOP`, `LOOP.v`, `IDX`, `NOP`, `END` | section 5, section 6; `END` closes every image: the assembler's last row, where the pass's instructions stop (#271) |

The width suffix **`.d`** (dword, as the PDP-11's `MOVB` is to `MOV` in
reverse) is taken by `MAC`, `MACW`, `ADD3` and `SHIFT`: R is a dword, so is
Y (except `SHIFT`'s count), X a word, and the operation works in place (A
is R), so `MAC.d R, X, Y` has three operands. `MACW`'s W is *wrapping*, an
operation of its own; `MACW.d` is the wrapping multiply-add on a dword.

A row the program never uses is a row the ROM never holds; the ROM's
image is the assembler's, loaded with the program. Three rows are fixed in
every image: row 0 is `NOP`, rows 1 and 2 are `LOOP.vi` and `LOOP.vj` —
the front end knows a vector loop by its `op` field, one cycle after the
row is captured and before the ROM has decoded it (section 5).

## 5. Loops

**Scalar loops** (`LOOP.i`, `LOOP.j`) repeat the next *n* instructions
*count* times, stepping `i` or `j` by *stride*; they nest one level,
each with its own counter. The three numbers are in the row: the body's
last row in `imm` (the assembler subtracts; the chip only compares), the
count in `x`'s immediate mode, the stride in `y`'s.
A repeat costs four cycles (the four rows behind the last body row are in
flight, in the registered front end, and are discarded). **A loop whose count is 0 is not assembled**:
neither its row nor its body is in the image, since the chip cannot skip
a body for free and the count is known when the program is built.

**Vector loops** (`LOOP.vi`, `LOOP.vj`) run their body across the loop's
elements, instruction by instruction, every element in turn — the first
revision's way of hiding the pipeline's latency — but in **rounds of
sixteen**: a loop of 32 voices is two rounds, back to back. The last
round holds what is left of the count, and **a count over a round is
whole rounds**: the body's rows are laid once and every element runs
that one layout, so a short last round would read its predecessors'
results at four elements' spacing while the full rounds read at
sixteen, and no single layout gives both. The builder refuses the
count, and the caller loops whole rounds or not at all. An element
has a private copy of the other index (set by an `IDX` in the body) and
of the flags, sixteen of each, and nothing else. The order of rounds is
invisible to a correct program, because no element may read a register
another element writes (the first revision's rule, kept; the assembler
checks it).

Inside a vector loop: no loop; `SEL` for anything
conditional. A vector loop may be the inner loop of a scalar one.

What a vector loop costs: its own row, one cycle; each body row once an
element of the round, one cycle each, rounds back to back; and **one
bubble** behind the first row's first element — the front end knows the
loop one cycle after that element went out, from the row's `op` field,
and kills the row it fetched meanwhile. Nothing to leave: on the last
element of the last round the loop's index register takes the index
after the loop (the base stepped once an element), and the last
element's other index and flags are in the registers for the rows after.
Until an element's own `IDX` or `CMP` has written its private copy, the
element reads the register's value, so an `IDX` or `CMP` from before the
loop still in flight lands where the first elements read it.

## 6. Conditionality

`CMP` and `TST` set negative, zero and overflow — `TST`'s V always clear,
a mask cannot leave a range — and they are the only rows with *set the
flags*: every other row leaves the flags as they are, `SUB` being `CMP`'s
subtraction for its result alone, `ANDXOR` being `TST`'s mask and its
result without the flags. `SEL` chooses between its sources by the flag
named in `cond`, the flags of the last row that set them. Scalar code has
one set of flags, so any rows but a flag-setting one may stand between a
`CMP` and its `SEL`; a vector loop gives each element the set the rows of
its element wrote. There is no other conditional: a signal graph needs a
value chosen, not control flow, so there is no skip.

The `cond` field names one of six conditions. Codes 6–15 select nothing,
so a `SEL` carrying one takes X.

| `cond` | name | taken from the flags |
|---|---|---|
| 0 | `ALWAYS` | nothing: Y |
| 1 | `NEG` | N set: the result was negative |
| 2 | `POS` | N clear |
| 3 | `ZERO` | Z set: the result was zero |
| 4 | `NONZERO` | Z clear |
| 5 | `OVF` | V set: the difference saturated |

N is the result's sign, at the width it was written in (bit 17 of a word,
bit 35 of a dword); Z is the whole result zero; V is the subtract leaving
the range, which only `CMP` can set. There is no carry or borrow: ordering
is signed, and a masked value compares unsigned only while the mask clears
bit 17.

A bitfield is tested in the row that reads it. `TST X, Y` is `ANDXOR`'s
row with the flags set and no result — the pair `CMP` is of `SUB`, but a
test has nothing to write — so it sets Z and N of `X & Y` and leaves the
register file alone. A mask of one bit is a bit test; a mask of several
asks whether any of them is set; a mask of all 18 bits, written `=#-1`,
is the flags of the value as it stands, the zero and sign test `CMP X,
ZERO` gives, without the subtraction. With `SEL.NONZERO` behind it the
pair answers `any(X & Y)`, and with `SEL.ZERO` "the field is zero", a row
each.

## 7. The register map

Where a value's word lives is the program's choice: the graph lays the
file out by reach, and says where each value is and who writes it
(`app/main/csp/dsp_graph.hpp`). A direct operand reaches the first 1024
words; a loop's copies lie in records of one layout, a power-of-two
stride apart, from the top of the high file down, and from the top of
the low file when the high file has no room for them. DMEM is 3072 words
of 18 bits in two files, the low one of 2048 words below the sink area
and the high one of 1024 above it (the first revision's three read copies
kept), and only these regions have a fixed meaning:

| region | contents | rule |
|---|---|---|
| `0x000–0x03F` | free: constants are immediates in the row, and the graph lays nothing here | |
| `0x040–0x05F` | inputs: the pass counter's low word, and the rows an idle read port parks on | read only |
| `0x060–0x7FF` | the graph's: a source the firmware sets, an operator's output, a record | laid out by reach |
| `0x800–0xBFF` | sinks: what the partials read | write only; the architecture's page rule |
| `0xC00–0xFFF` | the graph's, the high file: a loop's records | through an index register |

Register 0 reads zero and takes no write. The sink area's layout is the
firmware's (`app/main/sound_engine.hpp`).

## 8. Latencies and the schedule

The assembler knows, for every row, how many cycles after issue the
result is in the file (the multiply-add's, the add's, the index's, the
flags'), and places each instruction no earlier than its operands allow;
the index of an `IDX` is in its register five cycles after the `IDX` issues
(the sum is registered one stage, #238), so a row that uses that index
register is placed no earlier. Rows that do not use it fill the cycles
between, a loop row waits for the index, and where nothing can issue the
assembler lays NOP rows itself (the chip has no stall to wait with). The numbers are the architecture's (`csp2_architecture.md`
gives them) and the reference model's; a program is scheduled against
them once, at assembly, and runs identically on the model, in the
cosim and on the chip — which is what the chip's self-test checks every
boot with operands that change every pass.

The firmware's queued writes land in the window at the end of a pass,
when no instruction issues, so they need no interlock either: there is
none in hardware. A write landing in a row an instruction of the next
pass's first cycles reads is excluded by the window's placement (the
last write lands before the pass boundary, `csp2_architecture.md`
section 5), which the first revision's measurements showed to be the
cheaper proof than a check in logic.

## 9. What changed from the first revision, and why

| | first revision | second | because |
|---|---|---|---|
| the row | a dword, fields packed | a qword, one field per register | no field is decoded from another; the budget has the blocks |
| decode | LUTs, 10–13 levels to the issue | a block RAM row, registered on the pins | the tool times no pin; a block read is nothing but a register on a pin, which is the only thing that has held at 73.728 MHz on every seed |
| operands | base + index + offset through an adder | bits side by side, power-of-two strides | the adder before the banks was the critical path's start on nine seeds of ten |
| vector loops | up to 64 elements interleaved | rounds of 16 | a 64-way select on the issue decision was the critical path's end; 16 is two LUT levels from a register, and nine in flight hide the latency |
| hazards | checked in hardware | scheduled by the assembler | the check and its consumers are the depth the chip cannot afford; the model already knows every latency |
| immediates | constant registers written at boot | in the row | the constant pool was where the boot image lost its words |
| conditionality | `SEL` (and, rev 1, a scalar `SKIP`) | `SEL` only | a skip counter per interleaved element would be front-end state again; a signal graph needs no control-flow skip (#238) |
| acceptance | added at the end | in the design | the self-test's changing-operand checks, `csp verify` and the baseline with the valley floor found what the report never showed |

// csp.hpp — the CSP's instruction word, operands, control words and formats
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Shared by the firmware, which generates CSP programs as machine code
// (program_builder.hpp), and the host tools in tools/csp (the reference
// model and the macro assembler). docs/csp2_isa.md is the specification:
// section 2 for the word, 3 for the operands, 4 for the control word and
// the operations, 8 for the latencies.

#pragma once

#include <array>
#include <cstdint>
#include <ranges>
#include <string_view>

namespace csp {

// ---- sizes ---------------------------------------------------------------

constexpr int low_file_count  = 2048;  // DMEM's low file: 0x000–0x7FF
constexpr int sink_base       = 0x800; // the sink area: 0x800–0xBFF
constexpr int sink_count      = 1024;
constexpr int high_file_base  = 0xC00; // DMEM's high file: 0xC00–0xFFF
constexpr int high_file_count = 1024;
constexpr int register_count  = low_file_count + high_file_count; // DMEM
constexpr int address_space   = 4096;  // what i and j can address
constexpr int io_base         = 0x040; // read-only inputs
constexpr int io_count        = 32;
constexpr int direct_reach    = 1024; // a direct operand: 0–1023

// An address is a register's in either file: the sink area lies between them.
constexpr bool is_register(int address) {
    return (address >= 0 && address < low_file_count)
           || (address >= high_file_base
               && address < high_file_base + high_file_count);
}

// DMEM's addresses in turn, the low file's and then the high file's.
inline auto registers() {
    return std::views::iota(0, address_space) | std::views::filter(is_register);
}

// A register's place among DMEM's words, in that order: the index of a table
// that holds one entry a register.
constexpr int register_index(int address) {
    return address < low_file_count ? address
                                    : address - high_file_base + low_file_count;
}
constexpr int program_rows =
        1024; // IMEM's rows: four blocks of 1024 × 18 (#271)
constexpr int program_limit =
        program_rows
        - 1; // a program's most rows, END included: the last row is the fetch's park
constexpr int rom_rows     = 1024; // the decode ROM's block: 1024 × 18
constexpr int op_count     = 256;  // the rows the word's 8-bit op reaches
constexpr int write_window = 48;   // queued writes a pass
constexpr int cycles_per_pass =
        3072; // four 96 kHz samples: a 24 kHz pass (#268)
constexpr int samples_per_pass =
        4; //   (the firmware's rate conversions count them)
constexpr int sample_rate      = 96000;                          // Hz
constexpr int pass_rate        = sample_rate / samples_per_pass; // Hz
constexpr int pass_cycle_limit = 3008; // instructions issue before this
constexpr int vector_round     = 16;   // elements in flight in a vector loop

// The decode ROM's rows for the vector loops, the same in every program: the
// chip's front end knows a vector loop by its op field, one cycle after the
// row is captured and before the ROM has decoded it (rtl/csp/csp_core.sv).
constexpr uint16_t op_vector_loop_i = 1;
constexpr uint16_t op_vector_loop_j = 2;
constexpr int rom_reserved          = 3; // row 0 (NOP) and the two

// ---- the pipeline's timing (rtl/csp/csp_core.sv) ---------------------------
//
// The chip has no interlock: the assembler places every instruction so
// that what it reads has been written (docs/csp2_isa.md section 8). An
// instruction issued at cycle c has its result in DMEM for an instruction
// issued at c + result_latency; its flags are readable
// at c + state_latency; an IDX's index is in its register at c + index_latency,
// so a row that uses that index register issues no earlier and other rows
// issue meanwhile (the chip has no stall: where nothing can issue, the
// assembler lays a NOP row); a loop's repeat
// cost jump_penalty cycles over moving on to the next word. A vector loop
// issues each body row once an element of the round, one cycle each, after
// one bubble behind the first row's first element (the front end knows the
// loop one cycle late), and costs nothing to leave.

constexpr int result_latency = 9;
constexpr int state_latency =
        6; // the flags for a SEL, 6 cycles after the CMP (5 until #330, when the flags moved to E6; 7 for SKIP, dropped #238)
constexpr int index_latency =
        5; // the IDX sum is registered into E1b (#238); the assembler and the model follow this one constant
constexpr int jump_penalty = 4;

// ---- number formats -------------------------------------------------------
//
// word         18 bits  Q4.14
// dword        36 bits  Q4.32  (an aligned register pair, upper word even)
// accumulator  54 bits  Q8.46

constexpr int word_bits                 = 18;
constexpr int dword_bits                = 36;
constexpr int accumulator_bits          = 54;
constexpr int word_fraction_bits        = 14;
constexpr int wide_fraction_bits        = 32;
constexpr int accumulator_fraction_bits = 46;

// The value of 1.0 as a raw word.
constexpr int32_t word_one = 1 << word_fraction_bits;

// A raw value sign-extended from its low `bits` bits.
constexpr int64_t sign_extend(int64_t value, int bits) {
    const int64_t mask = (int64_t{1} << bits) - 1;
    const int64_t sign = int64_t{1} << (bits - 1);
    value &= mask;
    return (value ^ sign) - sign;
}

constexpr int64_t largest(int bits) {
    return (int64_t{1} << (bits - 1)) - 1;
}

constexpr int64_t smallest(int bits) {
    return -(int64_t{1} << (bits - 1));
}

// ---- the operations -------------------------------------------------------
//
// What a program writes; each becomes one or more decode ROM rows by its
// variant (in place, dword). CMP alone sets the flags: every other row
// leaves them, so any rows may stand between a CMP and the SEL that reads it.

enum class Op : uint8_t {
    nop,
    mac,    // R = A + X × Y, saturating
    macw,   // R = A + X × Y, wrapping
    add3,   // R = A + X + Y
    cmp,    // R = X − Y, the flags set
    sub,    // R = X − Y
    abs,    // R = |X|
    min,    // R = X < Y ? X : Y
    max,    // R = X > Y ? X : Y
    sel,    // R = cond clear ? X : Y
    andxor, // R = (X & Y) ^ A
    test,   // Z and N of X & Y, and no result
    shift,  // R = A × 2^Y
    loop,   // a scalar loop on i or j
    vloop,  // a vector loop on i or j
    idx,    // i or j = X + Y
    end, // the program's end: the builder's last row, where the pass's instructions stop (#271)
};

std::string_view mnemonic(Op op);

// Which value is the A operand of an arithmetic operation.
enum class ASource : uint8_t {
    zero   = 0,
    result = 1, // A = R: update in place
    // 2 was accumulator, dropped with ACC (#238): writes go straight to a register
};

// The flag a conditional tests (the word's `cond` field).
enum class Condition : uint8_t {
    always   = 0,
    negative = 1,
    positive = 2, // N clear
    zero     = 3,
    nonzero  = 4,
    overflow = 5,
};

enum class IndexRegister : uint8_t { i = 0, j = 1 };

// ---- operands (docs/csp2_isa.md section 3) ---------------------------------
//
// A 12-bit field: a 2-bit mode and 10 bits. Mode 0 names a register
// directly (0–1023); modes 1 and 2 put the offset's bits beside the index
// register's; mode 3 is the word's immediate in x or y, and "no result" in r.

struct Operand {
    enum class Mode : uint8_t {
        direct    = 0,
        i         = 1,
        j         = 2,
        immediate = 3
    } mode    = Mode::direct;
    int value = 0; // the address, the offset, or nothing

    static Operand direct(int address) {
        return {Mode::direct, address};
    }
    static Operand indexed(IndexRegister index, int offset) {
        return {index == IndexRegister::i ? Mode::i : Mode::j, offset};
    }
    static Operand immediate() {
        return {Mode::immediate, 0};
    }
    static Operand none() {
        return {Mode::immediate, 0};
    }

    bool is_indexed() const {
        return mode == Mode::i || mode == Mode::j;
    }
    IndexRegister index() const {
        return mode == Mode::j ? IndexRegister::j : IndexRegister::i;
    }

    uint16_t encode() const;
    bool operator==(const Operand &) const = default;
};

// ---- the control word (docs/csp2_isa.md section 4) -------------------------
//
// One row of the decode ROM: what the datapath does for an `op`.

enum class Unit : uint8_t {
    none         = 0,
    multiply_add = 1, // MAC, MACW, ADD3, CMP, ABS: through the DSP
    logic        = 2, // MIN, MAX, SEL, ANDXOR
    shift        = 3,
    loop         = 4,
    // 5 was skip, dropped (#238)
    index = 6,
};

enum class Writes : uint8_t {
    nothing = 0,
    word    = 1, // a register (or a sink word, by the address)
    pair    = 2, // a dword: a register pair
    index_i = 3,
    index_j = 4,
    // 5 was accumulator, dropped with ACC (#238)
};

enum class ConditionKind : uint8_t {
    none   = 0,
    select = 1, // SEL chooses by cond
    // 2 was skip, dropped (#238)
    flags = 3, // the result sets the flags
};

// The multiply-add unit's sub-operations.
enum class MultiplyAddOp : uint8_t {
    mac  = 0,
    add3 = 2,
    cmp  = 3,
    abs  = 4
}; // 1 was INTERP, dropped (#238)
// The logic unit's.
enum class LogicOp : uint8_t { min = 0, max = 1, sel = 2, andxor = 3 };
// The loop unit's.
enum class LoopOp : uint8_t {
    scalar_i = 0,
    scalar_j = 1,
    vector_i = 2,
    vector_j = 3
};
// Unit none's sub-operation that is the program's end (NOP is 0): csp_pkg::SUB_END.
constexpr uint8_t end_sub_operation = 1;

struct Control {
    Unit unit          = Unit::none;      // [17:15]
    Writes writes      = Writes::nothing; // [14:12]
    ASource a_source   = ASource::zero;   // [11:10]
    bool reads_x       = false; // [9]  X is read (from DMEM, or the immediate)
    bool y_wide        = false; // [8]
    ConditionKind cond = ConditionKind::none; // [7:6]
    bool reads_y       = false;               // [5]  Y is read
    bool wrap          = false;               // [3]
    uint8_t sub        = 0;                   // [2:0]

    uint32_t encode() const;
    static Control decode(uint32_t row);
    bool operator==(const Control &) const = default;
};

// The control word of an operation in a variant: dword (R and Y are pairs,
// X a word) and the A source. Operations without a variant ignore them.
Control control_of(Op op, bool wide, ASource a_source);

// ---- the instruction word (docs/csp2_isa.md section 2) ---------------------
//
//   [71:64] op   the decode ROM row
//   [63:60] cond
//   [59:48] r    [47:36] x   [35:24] y
//   [23:0]  imm  an 18-bit immediate; a loop's end

struct Row {
    uint64_t high = 0; // bits 71:36, the first dword on the wire
    uint64_t low  = 0; // bits 35:0, the second
    bool operator==(const Row &) const = default;
};

struct Word {
    uint16_t op  = 0; // the ROM row, 8 bits
    uint8_t cond = 0; // 4 bits
    Operand r, x, y;
    uint32_t imm = 0; // 24 bits

    Row encode() const;
    static Word decode(const Row &row);
    bool operator==(const Word &) const = default;
};

// A loop's numbers: its body's last row in imm, its count in x's ten bits
// and its stride in y's (docs/csp2_isa.md section 5).
constexpr int loop_count_max  = 1023;
constexpr int loop_stride_max = 511; // signed, ten bits

// ---- an image: the program and its decode ROM ------------------------------

struct Image {
    std::array<Row, program_rows> rows{}; // the program, NOPs past its end
    std::array<uint32_t, rom_rows> rom{}; // the control words; row 0 is NOP
    int length   = 0;                     // rows the program uses
    int rom_used = 1;                     // rows the ROM uses
};

} // namespace csp

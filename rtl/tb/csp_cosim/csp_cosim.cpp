// csp_cosim.cpp — the CSP's RTL against tools/csp's reference model
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Runs the same programs and firmware writes on the RTL (Verilated
// tb_csp_cosim.sv) and on the reference model, and after every pass
// compares everything a program can leave behind: all 2048 registers, the
// published sink page, i, j, the flags, the cycles the
// pass took, and that DMEM's row rule held at every edge. Programs come from
// three places: the boot self-test, built as the firmware builds it, and some
// directed ones, assembled; the program the firmware's graph builds for the
// Noaidi, played; and random scalar programs built with csp::ProgramBuilder.
//
//   make sim-csp-cosim            (rtl/Makefile)
//   obj_dir/csp_cosim/sim [seed] [programs]     (default: seed 1, 200 programs)

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "Vtb_csp_cosim.h"
#include "Vtb_csp_cosim__Dpi.h"
#include "assembler.hpp"
#include "csp/dsp_graph.hpp"
#include "csp/program_builder.hpp"
#include "csp/selftest.hpp"
#include "processor.hpp"
#include "svdpi.h"
#include "performance.hpp"
#include "verilated.h"
#include "sound_engine.hpp"

#include "csp_rtl.hpp"

namespace {

struct FirmwareWrite {
    int address;
    int32_t raw;
};

int failures = 0;

// ---- one run: a program on both, pass by pass ----------------------------------------------

class CoSim {
public:
    explicit CoSim(VerilatedContext &context) : rtl_(context) {}

    // Load the program and apply the setup while held, then release. The FIFO
    // holds 511 and the window takes 48 a pass, so the setup goes in chunks,
    // a swap and enough held passes to land each.
    void start(const csp::Image &image,
               const std::vector<FirmwareWrite> &setup) {
        constexpr size_t chunk = 96;
        rtl_.hold(true);
        rtl_.load(image);
        model_.load(image);
        run_pass({}, "the first pass");
        size_t done = 0;
        while (done < setup.size()) {
            const size_t end = std::min(setup.size(), done + chunk);
            for (; done < end; ++done) {
                rtl_.write(setup[done].address, setup[done].raw);
                model_.write(setup[done].address, setup[done].raw);
            }
            rtl_.swap();
            model_.swap();
            for (size_t landing = 0; landing <= chunk / csp::write_window + 1;
                 ++landing) {
                run_pass({}, "setup");
            }
        }
        rtl_.hold(false);
        model_.release();
    }

    // One pass, after queueing writes and swapping (if any). Returns the
    // number of differences, printing the first few.
    int run_pass(const std::vector<FirmwareWrite> &writes,
                 const std::string &what) {
        for (const FirmwareWrite &write : writes) {
            rtl_.write(write.address, write.raw);
            model_.write(write.address, write.raw);
        }
        if (!writes.empty()) {
            rtl_.swap();
            model_.swap();
        }
        rtl_.pass();
        const csp::PassReport report = model_.pass();
        ++passes_run;
        ++passes_here_;
        for (const std::string &error : report.errors) {
            std::printf("  %s: the model reports: %s\n", what.c_str(),
                        error.c_str());
            ++model_errors;
            return 1;
        }
        return compare(what, report);
    }

    static inline int passes_run   = 0;
    static inline int model_errors = 0;

    void trace(bool on) {
        model_.trace(on);
    }
    int32_t reg(int address) const {
        return rtl_.reg(address);
    }
    int sink(int offset) const {
        return rtl_.sink(offset);
    }
    int cycles() const {
        return rtl_.cycles();
    }

private:
    int compare(const std::string &what, const csp::PassReport &report) {
        int differences = 0;
        auto note = [&](const std::string &where, int64_t rtl, int64_t model) {
            if (differences < 8) {
                std::printf("  %s: %s rtl %" PRId64 " model %" PRId64 "\n",
                            what.c_str(), where.c_str(), rtl, model);
            }
            ++differences;
        };
        for (int address = 0; address < csp::register_count; ++address) {
            if (rtl_.reg(address) != model_.read(address)) {
                char where[32];
                std::snprintf(where, sizeof where, "register 0x%03x", address);
                note(where, rtl_.reg(address), model_.read(address));
            }
        }
        for (int offset = 0; offset < csp::sink_count; ++offset) {
            if (rtl_.sink(offset) != model_.sink(offset)) {
                char where[32];
                std::snprintf(where, sizeof where, "sink 0x%03x", offset);
                note(where, rtl_.sink(offset), model_.sink(offset));
            }
        }
        if (rtl_.index(0) != model_.index(csp::IndexRegister::i)) {
            note("i", rtl_.index(0), model_.index(csp::IndexRegister::i));
        }
        if (rtl_.index(1) != model_.index(csp::IndexRegister::j)) {
            note("j", rtl_.index(1), model_.index(csp::IndexRegister::j));
        }
        const csp::Flags flags = model_.flags();
        const int model_flags  = (flags.negative ? 1 : 0) | (flags.zero ? 2 : 0)
                                | (flags.overflow ? 4 : 0);
        if (rtl_.flags() != model_flags) {
            note("flags", rtl_.flags(), model_flags);
        }
        if (rtl_.cycles() != report.cycles) {
            note("cycles", rtl_.cycles(), report.cycles);
        }
        if (rtl_.row_rule_violations() != 0) {
            note("row rule violations", rtl_.row_rule_violations(), 0);
        }
        if (rtl_.fifo_dropped() != 0) {
            note("FIFO drops", rtl_.fifo_dropped(), 0);
        }
        // the probe, parked on the aligned pair at the top of the inputs (csp_pkg::PARK_REGISTER):
        // it reads the pair two cycles before a pass ends and publishes at the start of the
        // next, so the first pass of an image has nothing to compare yet
        constexpr int park_register = csp::io_base + csp::io_count - 2;
        if (passes_here_ > 1 && rtl_.probe_register() != park_register) {
            note("probe register", rtl_.probe_register(), park_register);
        }
        if (passes_here_ > 1
            && rtl_.probe_word(0) != model_.read(park_register)) {
            note("probe even word", rtl_.probe_word(0),
                 model_.read(park_register));
        }
        if (passes_here_ > 1
            && rtl_.probe_word(1) != model_.read(park_register + 1)) {
            note("probe odd word", rtl_.probe_word(1),
                 model_.read(park_register + 1));
        }
        return differences;
    }

    Rtl rtl_;
    csp::Processor model_;
    int passes_here_ = 0; // passes run on this image
};

// ---- directed programs: assembled ------------------------------------------------------------

#ifndef CSP_PROGRAMS_DIR
#define CSP_PROGRAMS_DIR "../tools/csp/programs"
#endif

std::string program_file(const char *part) {
    std::ifstream file(std::string(CSP_PROGRAMS_DIR) + "/" + part);
    if (!file) {
        std::printf("cannot read %s\n", part);
        std::exit(2);
    }
    std::stringstream text;
    text << file.rdbuf();
    return text.str() + "\n";
}

int word_of(double value) {
    return static_cast<int>(std::lround(value * 16384.0));
}

const char *registers = R"(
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
)";

struct Directed {
    const char *name;
    std::string source;
    int passes;
};

// The setup every program starts from: modest words in the registers it may read.
std::vector<FirmwareWrite> directed_setup() {
    std::vector<FirmwareWrite> setup;
    std::mt19937 random(11);
    for (int address = 0x001; address < 0x100; ++address) {
        setup.push_back(
                {address, static_cast<int32_t>(random() % 60000) - 30000});
    }
    for (int item = 0; item < 16; ++item) {
        setup.push_back({0x200 + 8 * item, word_of(0.125 * (item - 8))});
        setup.push_back({0x200 + 8 * item + 1, word_of(0.0625 * item)});
    }
    return setup;
}

int run_image(VerilatedContext &context, const char *name,
              const csp::Program &program, int passes,
              const std::vector<FirmwareWrite> &setup, bool trace = false) {
    for (const csp::Diagnostic &d : program.diagnostics) {
        if (d.error) {
            std::printf("%s, line %d: %s\n", name, d.line, d.message.c_str());
            return 1;
        }
    }
    CoSim cosim(context);
    cosim.start(program.image, setup);
    cosim.trace(trace);
    int differences = 0;
    for (int pass = 1; pass <= passes && differences == 0; ++pass) {
        differences += cosim.run_pass({}, std::string(name) + " pass "
                                                  + std::to_string(pass));
    }
    std::printf("%s: %s (%d rows, %d cycles a pass)\n", name,
                differences == 0 ? "ok" : "DIFFERS", program.image.length,
                program.cycles);
    return differences;
}

void run_directed(VerilatedContext &context) {
    const std::vector<FirmwareWrite> setup = directed_setup();
    {
        // the boot self-test (app/main/csp/selftest.cpp)
        const auto built = std::make_unique<csp::ProgramBuilder::Built>();
        csp::selftest::build(*built);
        csp::Program selftest;
        selftest.image  = built->image;
        selftest.cycles = built->cycles;
        selftest.ok     = built->ok;
        failures += !built->ok
                    || run_image(context, "selftest", selftest, 24, setup) != 0;
    }
    const std::vector<Directed> programs = {
            // the chip check's one-path programs (tools/csp/programs/checks, #235): the scalar loops'
            // repeat, one vector loop, the dword's write and read
            {"loop", program_file("checks/loop.s"), 24},
            {"vloop", program_file("checks/vloop.s"), 24},
            {"vector_flags", program_file("checks/vector_flags.s"), 24},
            {"vector_back_to_back",
             program_file("checks/vector_back_to_back.s"), 24},
            {"pair", program_file("checks/pair.s"), 24},
            {"flags", program_file("checks/flags.s"), 24},
            {"index_wait", program_file("checks/index_wait.s"), 24},
            {"arithmetic", std::string(registers) + R"(
            MAC     A_, 0, B_, C_
            MAC     D_, D_, A_, =0.5
            ADD3    S_, 0, A_, D_
            CMP     ZERO, S_, T_
            SEL     T_, A_, B_
            MACW    A_, A_, =3.0, B_
            MIN     S_, A_, B_
            MAX     T_, C_, D_
            ABS     C_, D_
            ANDXOR  D_, D_, A_, B_
            SHIFT   S_, S_, C_
            SHIFT   T_, 0, =#-3
)",
             4},
            {"dword", std::string(registers) + R"(
            MAC.d    W_, A_, V_
            MACW.d   V_, B_, W_
            ADD3.d   V_, D_, W_
            SHIFT.d  W_, =#2
            MAC      A_, 0, W_, =0.25
)",
             4},
            {"loops and index", std::string(registers) + R"(
            IDX    i, =#0x200, 0
            LOOP.i end_a, =#4, =#8
            MAC    [i+Z], 0, [i+Y], =0.5
            ADD3   [i+X], [i+X], =0.125, ZERO
end_a:
            IDX    j, =#0x240, 0
            IDX    i, =#0x200, 0
            LOOP.i end_b, =#3, =#8
            MAC    A_, A_, [i+Z], =0.25
            LOOP.j end_c, =#2, =#1
            ADD3   [j+0], [j+0], =0.5, ZERO
end_c:
end_b:
            MAC    B_, 0, A_, =2.0
            LOOP.i end_d, =#0, =#8
            MAC    C_, 0, =1.0, =1.0
end_d:
            MAC    D_, 0, B_, =1.0
)",
             4},
            {"select", std::string(registers) + R"(
            CMP    ZERO, A_, B_
            MAC    C_, 0, =1.0, A_
            MAC    D_, 0, =2.0, B_
            MAC    S_, S_, =0.5, C_
            CMP    ZERO, B_, A_
            SEL    T_, C_, D_
            IDX    i, =#0x200, 0
            LOOP.i end, =#4, =#8
            CMP    ZERO, [i+X], [i+Y]
            ADD3   [i+Z], [i+Z], =0.25, ZERO
            MAC    A_, A_, =0.0625, S_
end:
)",
             4},
            {"bits", std::string(registers) + R"(
            MAC    A_, 0, =1.0, =1.0
            ADD3   B_, 0, =1.0, =1.0      ; 2.0: one immediate a row
            TST    A_, =#0x00F            ; the low nibble of A_, and its flags
            SEL.ZERO D_, A_, B_
            TST    B_, =#0x001            ; bit 0, which 0x8000 does not have
            SEL.NONZERO S_, A_, B_
            TST    B_, =#0x800            ; bit 15, which it has
            SEL.ZERO T_, A_, B_
            CMP    ZERO, B_, A_
            SEL.NEG D_, D_, C_
            SEL.POS T_, C_, D_
            SEL.ALWAYS S_, S_, C_
            IDX    i, =#0x200, 0
            LOOP.i end, =#4, =#8
            TST    [i+X], =#0x03
            SEL.NONZERO [i+Y], [i+Y], A_
end:
)",
             24},
            {"sinks", std::string(registers) + R"(
            IDX    j, =#0x800, 0
            MAC    [j+0], 0, A_, =1.0
            ADD3   [j+1], 0, B_, C_
            CMP    [j+2], A_, B_
)",
             4},
    };
    for (const Directed &directed : programs) {
        const csp::Program program = csp::assemble(directed.source);
        failures += run_image(context, directed.name, program, directed.passes,
                              setup)
                    != 0;
    }
}

// ---- the high file: the RTL alone -----------------------------------------------------------------
//
// DMEM's high file (0xC00–0xFFF) is the RTL's only: the reference model's registers end at 0x7FF.
// So this program runs on the RTL and is held to values worked out here. Its rows read a
// register of the high file only from the pass before, since the assembler lays no wait for a
// write it does not know of: a copy settles in two passes, and a sum is stated pass by pass.

void run_high_file(VerilatedContext &context) {
    const csp::Program program = csp::assemble(R"(
        .reg A_, 0x060
        .reg B_, 0x061
        .reg C_, 0x062
        .dword W_, 0x064
        .dword V_, 0x066
        .block HIGH
        .field P, 1
        .field Q, 1
        .field R, 1
        .field S, 1
        .field D, 2
        .field TOP_EVEN, 1
        .field TOP_ODD, 1
        .end
            IDX    i, =#0xC40, 0
            IDX    j, =#0xFF8, 0
            MAC.d  V_, A_, [i+D]                ; V += D, a dword read of the high file
            MAC.d  [i+D], A_, W_                ; D += W, a dword written to it
            MAC    [i+R], 0, [i+P], =1.0        ; an even word of it to an even word of it
            ADD3   [i+S], 0, [i+Q], B_          ; an odd word of it and a word of the low file
            MAC    C_, 0, [i+R], =1.0           ; a word of it to the low file
            MAC    [j+TOP_EVEN], 0, [j+TOP_ODD], =1.0   ; the file's last pair
            IDX    i, =#0x800, 0
            MAC    [i+5], 0, [j+TOP_ODD], =1.0  ; a word of it to a sink
)");
    for (const csp::Diagnostic &diagnostic : program.diagnostics) {
        if (diagnostic.error) {
            std::printf("high file, line %d: %s\n", diagnostic.line,
                        diagnostic.message.c_str());
            ++failures;
            return;
        }
    }
    constexpr int high = 0xC40, low = 0x440, top = 0xFF8;
    constexpr int p = -6144, q = 4096, b = 2048, last = 24576;
    constexpr int64_t w     = (int64_t{0x123} << 18) | 0x15555;
    constexpr int passes    = 4;
    constexpr int untouched = 0x2AAAA - 0x40000; // a pattern of the low file
    const std::vector<FirmwareWrite> setup = {
            {0x060, 16384},
            {0x061, b},
            {0x064, 0x123},
            {0x065, 0x15555},
            {0x066, 0},
            {0x067, 0},
            {high + 0, p},
            {high + 1, q},
            {high + 4, 0},
            {high + 5, 0},
            {top + 7, last},
            // the rows of the low file's blocks that the high file's rows share
            {low + 0, untouched},
            {low + 1, untouched},
            {low + 2, untouched},
            {low + 3, untouched},
            {low + 4, untouched},
            {low + 5, untouched},
            {0x7FE, untouched},
            {0x7FF, untouched},
    };
    Rtl rtl(context);
    rtl.hold(true);
    rtl.load(program.image);
    rtl.pass();
    for (const FirmwareWrite &write : setup) {
        rtl.write(write.address, write.raw);
    }
    rtl.swap();
    rtl.pass();
    rtl.pass();
    rtl.hold(false);
    for (int pass = 0; pass < passes; ++pass) {
        rtl.pass();
    }
    int differences   = 0;
    const auto expect = [&](const char *what, int64_t rtl_value,
                            int64_t value) {
        if (rtl_value != value) {
            std::printf("  high file: %s rtl %" PRId64 " expected %" PRId64
                        "\n",
                        what, rtl_value, value);
            ++differences;
        }
    };
    const auto pair = [&](int address) {
        return (static_cast<int64_t>(rtl.reg(address)) << 18)
               | (rtl.reg(address + 1) & 0x3FFFF);
    };
    expect("the firmware's even word", rtl.reg(high + 0), p);
    expect("the firmware's odd word", rtl.reg(high + 1), q);
    expect("an even word copied", rtl.reg(high + 2), p);
    expect("an odd word summed", rtl.reg(high + 3), q + b);
    expect("a dword summed", pair(high + 4), passes * w);
    expect("a dword read", pair(0x066), w * passes * (passes - 1) / 2);
    expect("a word to the low file", rtl.reg(0x062), p);
    expect("the last pair", rtl.reg(top + 6), last);
    expect("a word to a sink", rtl.sink(5), last);
    for (int offset = 0; offset < 6; ++offset) {
        expect("the low file's word on the same row", rtl.reg(low + offset),
               untouched);
    }
    expect("the low file's last pair, even", rtl.reg(0x7FE), untouched);
    expect("the low file's last pair, odd", rtl.reg(0x7FF), untouched);
    expect("row rule violations", rtl.row_rule_violations(), 0);
    expect("FIFO drops", rtl.fifo_dropped(), 0);
    std::printf("high file: %s (%d rows, the RTL alone)\n",
                differences == 0 ? "ok" : "DIFFERS", program.image.length);
    failures += differences != 0;
}

// ---- the Noaidi's program ------------------------------------------------------------------------
//
// The synth the sound engine wires (app/main/sound_engine.cpp) and the program its graph builds, vector
// loops and movable wires and all, through a performance (tools/csp/performance.hpp):
// set up while held, as the firmware's load does, then played, with voices moved between
// channels, channels between LFOs and notes struck and let go. A wiring is named by its paths.

std::vector<FirmwareWrite>
firmware_writes(const SoundEngine &synth,
                const performance::Settings &settings) {
    std::vector<FirmwareWrite> writes;
    for (const performance::Write &write :
         performance::writes(synth, settings)) {
        writes.push_back({write.address, write.raw});
    }
    return writes;
}

void run_noaidi(VerilatedContext &context, const char *name,
                const SoundEngine::Wiring::Paths &paths) {
    performance::Unplayed link;
    const auto synth = std::make_unique<SoundEngine>(link);
    synth->wire(paths);
    const auto built = std::make_unique<csp::ProgramBuilder::Built>();
    if (!synth->graph().build(*built)) {
        for (const csp::DspGraph::Issue &issue : synth->graph().issues()) {
            std::printf("%s: %s\n", name, issue.message.c_str());
        }
        ++failures;
        return;
    }
    std::vector<FirmwareWrite> setup =
            firmware_writes(*synth, performance::set_up(*synth));
    for (const csp::DspGraph::InitialValue &initial :
         synth->graph().initial_values()) {
        setup.push_back({initial.address, initial.value});
    }
    CoSim cosim(context);
    cosim.start(built->image, setup);
    int differences = 0;
    int pass        = 0;
    while (pass < performance::passes && differences == 0) {
        ++pass;
        differences += cosim.run_pass(
                firmware_writes(*synth, performance::before_pass(*synth, pass)),
                std::string(name) + " pass " + std::to_string(pass));
    }
    std::printf("%s: %s (%d rows, %d cycles a pass, %d passes)\n", name,
                differences == 0 ? "ok" : "DIFFERS", built->image.length,
                built->cycles, pass);
    failures += differences != 0;
}

// The Noaidi with every path, and wired for fewer: each wiring is a program
// of its own, with its own loops, layout and order.
void run_noaidi(VerilatedContext &context) {
    using Paths = SoundEngine::Wiring::Paths;
    run_noaidi(context, "the Noaidi", Paths::every());
    run_noaidi(context, "the Noaidi with no LFO", Paths{});
    Paths resonance;
    resonance.moves[0] = 0b1000; // onto the resonance
    run_noaidi(context, "the Noaidi with an LFO onto the resonance", resonance);
    Paths pitch;
    pitch.moves[0] = 0b0011; // the pitch and the cutoff
    run_noaidi(context, "the Noaidi with an LFO onto the pitch and the cutoff",
               pitch);
}

// ---- random programs ----------------------------------------------------------------------------
//
// Built with csp::ProgramBuilder, as the firmware builds. The rules a program must keep to be valid
// (the model reports what it breaks): index registers point at 64-aligned blocks of the register
// file and a word is read at an offset below 32, so that the chip's OR is the sum; i and j are set
// before use and again after a loop steps them; nothing is written to an input;
// and no row sets the index register of the loop it is in.

class Generator {
public:
    explicit Generator(uint32_t seed) : random_(seed) {}

    csp::ProgramBuilder::Built build() {
        csp::ProgramBuilder b;
        point(b, csp::IndexRegister::i);
        point(b, csp::IndexRegister::j);
        const int units = pick(4, 10);
        for (int unit = 0; unit < units; ++unit) {
            switch (pick(0, 9)) {
            case 0:
            case 1:
                loop(b,
                     chance(2) ? csp::IndexRegister::i : csp::IndexRegister::j,
                     0);
                break;
            case 2:
                instruction(b);
                break;
            case 3:
                sink_group(b);
                break;
            case 4:
                point(b, chance(2) ? csp::IndexRegister::i
                                   : csp::IndexRegister::j);
                break;
            default:
                instruction(b);
                break;
            }
        }
        return b.build();
    }

    std::vector<FirmwareWrite> setup() {
        std::vector<FirmwareWrite> writes;
        for (int address = 0x001; address < 0x800; ++address) {
            if (address >= csp::io_base
                && address < csp::io_base + csp::io_count) {
                continue;
            }
            writes.push_back({address, word()});
        }
        return writes;
    }

    std::vector<FirmwareWrite> firmware_writes() {
        std::vector<FirmwareWrite> writes;
        for (int n = pick(0, 6); n > 0; --n) {
            writes.push_back({pick(0x060, 0x0FF), word()});
        }
        return writes;
    }

private:
    int pick(int low, int high) {
        return std::uniform_int_distribution<int>(low, high)(random_);
    }
    bool chance(int one_in) {
        return pick(1, one_in) == 1;
    }

    int32_t word() {
        switch (pick(0, 7)) {
        case 0:
            return pick(-131072, 131071);
        case 1:
            return chance(2) ? 131071 : -131072;
        default:
            return pick(-40000, 40000);
        }
    }

    using Index = csp::IndexRegister;
    bool &valid(Index which) {
        return which == Index::i ? i_valid_ : j_valid_;
    }

    // IDX to a 64-aligned block of registers (or of sinks, for a sink group)
    void point(csp::ProgramBuilder &b, Index which, int base = -1) {
        if (base < 0) {
            base = 0x100 + 64 * pick(0, 9);
        }
        b.idx(which, csp::Source::imm(base),
              csp::Source::reg(csp::Operand::direct(0)));
        valid(which) = true;
    }

    csp::Operand direct(int address) {
        return csp::Operand::direct(address);
    }

    csp::Source word_source() {
        switch (pick(0, 11)) {
        case 0:
            return csp::Source::reg(direct(0));
        case 1:
        case 2:
            return csp::Source::reg(direct(pick(0x001, 0x02F)));
        case 3:
        case 4:
            return csp::Source::reg(indexed_or_direct(Index::i, 31));
        case 5:
        case 6:
            return csp::Source::reg(indexed_or_direct(Index::j, 31));
        case 7:
            return csp::Source::imm(word());
        default:
            return csp::Source::reg(direct(pick(0x060, 0x0DF)));
        }
    }

    csp::Operand indexed_or_direct(Index which, int span) {
        if (valid(which) && !sink_group_) {
            return csp::Operand::indexed(which, pick(0, span));
        }
        return direct(pick(0x060, 0x0DF));
    }

    csp::Operand result_operand() {
        switch (pick(0, 9)) {
        case 0:
            return direct(0); // discarded
        case 1:
        case 2:
            return indexed_or_direct(Index::i, 31);
        case 3:
        case 4:
            return sink_group_ ? csp::Operand::indexed(Index::j, pick(0, 31))
                               : indexed_or_direct(Index::j, 31);
        default:
            return direct(pick(0x060, 0x0DF));
        }
    }

    csp::Operand wide_operand() {
        if (chance(4) && valid(Index::i) && !sink_group_) {
            return csp::Operand::indexed(Index::i, 2 * pick(0, 15));
        }
        return direct(0x0E0 + 2 * pick(0, 15));
    }

    csp::ASource a_source() {
        switch (pick(0, 2)) {
        case 0:
            return csp::ASource::zero;
        default:
            return csp::ASource::result;
        }
    }

    // two sources, at most one of them an immediate
    void sources(csp::Source &x, csp::Source &y) {
        x = word_source();
        y = word_source();
        if (x.operand.mode == csp::Operand::Mode::immediate
            && y.operand.mode == csp::Operand::Mode::immediate) {
            y = csp::Source::reg(direct(pick(0x060, 0x0DF)));
        }
    }

    void instruction(csp::ProgramBuilder &b) {
        csp::Source x, y;
        sources(x, y);
        const csp::Operand r = result_operand();
        switch (pick(0, 14)) {
        case 0:
            b.mac(r, a_source(), x, y);
            break;
        case 1:
            b.macw(r, a_source(), x, y);
            break;
        case 2:
            b.sub(r, x, y);
            break;
        case 3:
            b.add3(r, a_source(), x, y);
            break;
        case 5:
            b.sel(r, static_cast<csp::Condition>(pick(0, 5)), x, y);
            break;
        case 6:
            b.cmp(r, x, y);
            break;
        case 7:
            chance(2) ? b.min(r, x, y) : b.max(r, x, y);
            break;
        case 8:
            b.andxor(r, chance(2) ? csp::ASource::zero : a_source(), x, y);
            break;
        case 9:
            b.shift(r, a_source(), y);
            break;
        case 10:
            b.abs(r, x);
            break;
        case 11:
            if (!sink_group_) {
                const csp::Operand wide  = wide_operand();
                const csp::Source y_wide = csp::Source::reg(wide_operand());
                switch (pick(0, 4)) {
                case 0:
                    b.mac(wide, csp::ASource::result, x, y_wide, true);
                    break;
                case 1:
                    b.macw(wide, csp::ASource::result, x, y_wide, true);
                    break;
                case 3:
                    b.add3(wide, csp::ASource::result, x, y_wide, true);
                    break;
                default:
                    b.shift(wide, csp::ASource::result, y, true);
                    break;
                }
                break;
            }
            [[fallthrough]];
        default:
            b.mac(r, a_source(), x, y);
            break;
        }
    }

    // sinks are written through j, which points into the sink area for the group and reads nothing through it
    void sink_group(csp::ProgramBuilder &b) {
        point(b, Index::j, 0x800 + 64 * pick(0, 15));
        sink_group_ = true;
        for (int n = pick(1, 3); n > 0; --n) {
            csp::Source x, y;
            sources(x, y);
            const csp::Operand r = csp::Operand::indexed(Index::j, pick(0, 31));
            switch (pick(0, 3)) {
            case 0:
                b.mac(r, csp::ASource::zero, x, y);
                break;
            case 1:
                b.add3(r, csp::ASource::zero, x, y);
                break;
            case 2:
                b.cmp(r, x, y);
                break;
            default:
                b.max(r, x, y);
                break;
            }
        }
        sink_group_ = false;
        point(b, Index::j);
    }

    // a loop on `which`, its register pointed at a block beforehand, and its body free of IDX on that register;
    // an outer loop may hold an inner one on the other register
    void loop(csp::ProgramBuilder &b, Index which, int depth) {
        const int count  = chance(6) ? 0 : pick(1, 4);
        const int stride = pick(0, 2) == 0 ? 0 : (chance(2) ? 64 : -64);
        int base;
        if (stride >= 0) {
            base = 0x100 + 64 * pick(0, 9 - std::max(count - 1, 0));
        } else {
            base = 0x100
                   + 64
                             * (std::max(count - 1, 0)
                                + pick(0, 9 - std::max(count - 1, 0)));
        }
        if (depth == 0 || !loop_on_other_) {
            point(b, which, base);
        }
        const size_t at   = b.open_loop(which, count, stride);
        const Index other = which == Index::i ? Index::j : Index::i;
        const int body    = pick(1, 4);
        for (int n = 0; n < body; ++n) {
            if (depth == 0 && chance(6) && n + 1 < body) {
                // an inner loop on the other register, its block pointed inside this body
                const bool saved = valid(other);
                point(b, other);
                loop_on_other_        = true;
                const int inner_count = chance(6) ? 0 : pick(1, 3);
                const size_t inner    = b.open_loop(other, inner_count, 0);
                for (int m = pick(1, 2); m > 0; --m) {
                    instruction(b);
                }
                b.close_loop(inner);
                loop_on_other_ = false;
                valid(other) =
                        false; // stepped by the loop (stride 0 keeps it, but be strict)
                (void) saved;
            } else {
                instruction(b);
            }
        }
        b.close_loop(at);
        valid(which) = false; // stepped past its block
        point(b, which);
        if (valid(other) && depth == 0) { /* unchanged */
        }
    }

    std::mt19937 random_;
    bool i_valid_ = false, j_valid_ = false;
    bool sink_group_ = false, loop_on_other_ = false;
};

void run_random(VerilatedContext &context, uint32_t seed, int programs) {
    int built = 0, differing = 0, rejected = 0;
    for (int program = 0; program < programs; ++program) {
        Generator generator(seed * 100003u + static_cast<uint32_t>(program));
        const csp::ProgramBuilder::Built result = generator.build();
        if (!result.ok) {
            ++rejected; // too long for a pass, or a rule the generator broke: not a case
            continue;
        }
        ++built;
        CoSim cosim(context);
        csp::Image image = result.image;
        cosim.start(image, generator.setup());
        int differences = 0;
        for (int pass = 1; pass <= 4 && differences == 0; ++pass) {
            differences +=
                    cosim.run_pass(pass == 1 ? std::vector<FirmwareWrite>{}
                                             : generator.firmware_writes(),
                                   "random " + std::to_string(program)
                                           + " pass " + std::to_string(pass));
        }
        if (differences != 0) {
            ++differing;
            ++failures;
            std::printf(
                    "random program %d (seed %u) DIFFERS: %d rows, %d cycles\n",
                    program, seed, image.length, result.cycles);
            if (differing >= 5) {
                break;
            }
        }
    }
    std::printf(
            "random: %d programs built, %d rejected by the builder, %d differ\n",
            built, rejected, differing);
}

} // namespace

int main(int argc, char **argv) {
    VerilatedContext context;
    context.commandArgs(argc, argv);
    const uint32_t seed = argc > 1 && argv[1][0] != '+'
                                  ? static_cast<uint32_t>(std::atoi(argv[1]))
                                  : 1;
    const int programs =
            argc > 2 && argv[2][0] != '+' ? std::atoi(argv[2]) : 200;
    run_directed(context);
    run_high_file(context);
    run_noaidi(context);
    run_random(context, seed, programs);
    std::printf("\n%d passes compared on both\n", CoSim::passes_run);
    if (failures == 0 && CoSim::model_errors == 0) {
        std::printf("ALL PASS\n");
        return 0;
    }
    std::printf("%d FAILURE(S), %d model errors\n", failures,
                CoSim::model_errors);
    return 1;
}

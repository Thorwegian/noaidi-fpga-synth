//--------------------------------------------------------------------
// partial_pipeline.sv — 256-partial time-division-multiplexed pipeline
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The partial pipeline is a time-division-multiplexed pipeline: one
// datapath, 256 partials, one every two sysclk cycles. A partial is
// pointers only (docs/csp_isa.md section 6): its pointer entry names eleven
// words of the sink area, which the CSP publishes, and the pipeline reads
// them over two cycles. Every cycle, every stage processes a different
// partial: a partial enters at time slot 2p and the front end is complete
// at slot 2p + 4. The pipeline is deep, so the 256 partials occupy about
// 540 of the sample period's 768 slots.
//
// Stage map:
//   F0  the pointer RAM's read address
//   F1  the pointers; the first six sink words are addressed
//   F2  the first six sink words; the last five are addressed
//   F3  the last five sink words
//   S1  the sink words in registers; the phase's read address
//   S2  the pitch sum (voice word + channel word)
//   S3  effective parameters: biases, clamps, LUT reads; the phase out of
//       its memory; phase_next
//   S3B register phase_next / the cutoff word and octave / q1 / duty / wave /
//       the noise word; the phase written back;
//       the resonance limiter's attack shift; its state RAM's read address
//   S3C oscillator waveform from the REGISTERED phase (sine LUT + mux);
//       the gain products (voice word × channel word); the limiter's state
//   S3D the limiter's gain multiply on registered operands (DSP);
//       the gains scaled and clamped
//   S4..S9  svf_tpt: 17 registered stages (1 input, 2 coefficient,
//       7 per 2-pole section); it reads its four states from their
//       memories at the stages that use them, and each section's new
//       pair is written back from its registers as the section ends, a
//       struck voice's cleared there; its output is the partial output
//   S10 gain multiply on registered operands                (DSP); its
//       output is accumulated into the mix
//   S11 the partial's left and right in the multiplier's width, for the
//       effects sends
//   S12 the send multiplies on registered operands          (DSP); their
//       outputs are accumulated into the sends' sums
//   L1..L4  the resonance limiter's gain step from the filter's output,
//       beside S10; its state written back at L4
//
// S3B/S3C/S3D exist because chaining adder trees or LUT+barrel-
// shift decodes into a DSP multiply in one cycle violated setup on
// real silicon at 98.304 MHz (audible corruption, clean at half
// clock) — paths nextpnr's approximate timing model passes. Rule: a
// stage is adds/decode-only or multiply-only, never both chained.
// S3B is the last of the class: when per-partial fc gives consecutive
// partials different K shift amounts, a chord screams in the left
// channel, because the glitched issue slot after a group boundary
// carries a left-panned partial. No known residual of this class remains.
//
// Number formats (design doc):
//   phase      UQ0.24  (24-bit)
//   audio      Q4.14   (18-bit; clamp ±8.0, which is +24 dB over the
//              oscillator's full scale of 0.5: resonance headroom)
//   SVF states Q8.28   (36-bit)
//   pitch/fc   UQ4.10  (14-bit)
//   sink words Q4.14   (18-bit): pitch and cutoff in octaves from
//              middle C, resonance in octaves of Q, duty with 1.0 the
//              rail, the voice's gain the fraction of a 60 dB span, the
//              channel's gains linear and its send amounts linear, 1.0
//              at the most (see the effective parameters)
//   limiter    UQ0.32  (33-bit) gain state, unity 2^32; the top 17 bits
//              are the applied gain (UQ0.16)
//
// State RAM is semi dual-port, and a state is read where it is used and
// written where it is made, not where the partial enters and leaves: a
// word nobody works on stays in its memory instead of riding the stages
// in flip-flops. The phase is addressed at S1, for S3, and written back
// from S3B, the stage that holds the advanced phase: 3 clocks after its
// address. The filter addresses its four states itself (svf_tpt.sv),
// section 1's at its first two stages and section 2's 8 clocks into it,
// and holds each section's new pair in registers where the section ends:
// section 1's is written 9 and 8 clocks after its two addresses, section
// 2's at S9, 9 clocks after its own. An index stands for two clocks, so
// the row read and the row written are one or two partials apart for
// the phase and 4 or 5 for the filter: a read
// and a write never meet on a row. The limiter's state RAM is
// read at S3B and written at L4, 24 clocks later, on the other clock
// parity: a read and a write never share a clock. The memories are built
// on that (no_rw_check at their declaration): nothing settles what a
// read of the row being written would return, and every simulation
// checks on every clock that there is none.
//
// The note-on stroke (#624): one system word, {toggle, voice}, written at
// a note-on. It is a level the firmware holds in the SPI clock; two flops
// bring it in and a change against the value last consumed is one
// note-on, so the word is an event and no handshake crosses the clocks.
// The struck voice's bit stands for one sample, a pass of the writeback
// schedule, so every slot of that voice writes its state back once inside
// the window whatever its position in the sample; there the state
// registers that reach the RAMs (the filter's and L4's) take the cleared
// state in place of the computed one (#623). The filter asks once for a
// partial, as section 1 ends, and clears all four states by that answer.
// The stroke is positioned by voice, not
// by slot, so a note-on that re-points a voice's partials reaches them
// whatever the layout.
//
// Reset (#309): in the pipeline stages only the *_valid registers have
// one. A stage's datapath register is meaningful only beside its valid
// bit, so it is a plain flip-flop with no reset and no enable: a reset
// there costs the reset net's fanout and keeps a fixed delay out of
// memory, and buys nothing. The mix registers keep theirs: they are
// state. So does the note-on stroke's: a strike nobody wrote at power-up
// would clear an arbitrary voice. The limiter's state is block RAM
// content, unity at power-on.
//--------------------------------------------------------------------
`default_nettype none
module partial_pipeline #(
    parameter int NUM_PARTIALS = synth_pkg::NUM_PARTIALS,
    // The resonance limiter (section L below). The threshold is the
    // filter output level the loop holds a partial to, Q4.14: twice the
    // oscillator's full scale of 0.5 (osc_core.sv), so resonance may add
    // 6 dB and no more. A constant, not a preset parameter (#427): a
    // designer's number, not a performer's.
    parameter logic [17:0] LIMITER_THRESHOLD   = 18'd16384,
    // The attack shift for a partial whose resonance and cutoff octaves
    // are equal; each octave of Q adds one, each octave of cutoff takes
    // one (the attack follows the filter's ring-up, see section L).
    // 26 from tb_resonance_limiter's sweep over 25 … 29: the Q 8 and
    // the single-section corners land in the hold band with no ripple,
    // the Q 32 onset at the rail is 23 ms.
    parameter int          LIMITER_ATTACK_BASE = 26,
    // The release: exponential in amplitude at 2^-(ATTACK_SH - K) nepers
    // a sample, once the resonator's energy is down (section L). It
    // moves 2^K / THRESHOLD nepers per attack time constant (13: 4.3 dB),
    // and over the filter's lag, a third to two thirds of that, the
    // overrun into the hold band stays inside the band's 3 dB.
    parameter int          LIMITER_RELEASE_K   = 13
) (
    input  logic           clk,
    input  logic           rst_n,

    input  logic [9:0]     slot,
    input  logic           slot_issue,      // slots 0 … 2 × NUM_PARTIALS − 1
    input  logic           sample_tick,

    // The pointer RAM's write port, in the SPI clock domain: one whole
    // entry at a time, valid exactly on the sclk edge that completes the
    // entry (the master may stop clocking after it). The dual-clock BSRAM
    // is the clock-domain crossing; a partial's entry changes atomically.
    input  logic           sclk,
    input  logic           pointer_write_enable,
    input  logic [7:0]     pointer_write_index,
    input  logic [synth_pkg::POINTER_ENTRY_W-1:0] pointer_write_data,

    // The note-on stroke (#624): {toggle, voice}, a level the firmware
    // writes in the SPI clock, taken through two flops below.
    input  logic [synth_pkg::STROKE_W-1:0] note_stroke,

    // The sink area (csp_sink_area): six read ports, a word a cycle
    // after its address.
    output logic [synth_pkg::SINK_READ_PORTS-1:0][9:0]  sink_read_address,
    input  logic [synth_pkg::SINK_READ_PORTS-1:0][17:0] sink_read_data,

    // The data stream's view of a sink word (the probe's address, #236):
    // the last port is addressed by a partial on odd slots only, so on
    // every other clock it reads the probe's word, as the partials would.
    input  logic [9:0]     probe_address,
    output logic [17:0]    probe_word,

    output logic signed [25:0] mix_left,    // Q12.14: the stereo sum as the
                                             // master limiter takes it
                                             // (master_limiter.sv), clamped
                                             // to its 26 bits, published at
                                             // sample_tick and held for the
                                             // sample
    output logic signed [25:0] mix_right,
    // The effects sends' sums whole, published with the mix: Q18.14.
    output logic signed [synth_pkg::SENDS-1:0][synth_pkg::SUM_W-1:0] send_left,
    output logic signed [synth_pkg::SENDS-1:0][synth_pkg::SUM_W-1:0] send_right
);

    localparam int VW = $clog2(NUM_PARTIALS);   // partial index width

    //----------------------------------------------------------------
    // LUT ROMs (combinational reads)
    //----------------------------------------------------------------
    reg [23:0] phase_lut [0:1023];     // osc phase increment, one octave
    reg [15:0] svf_fc_lut     [0:1023];     // SVF K mantissa, one octave
    reg [16:0] q1_lut    [0:15];       // SVF damping mantissa, one
                                       // octave of the log2 resonance
                                       // code (q1 = sqrt2 * 2^-r) in
                                       // 1/16-octave steps — the
                                       // attenuation-LUT grid, ear-
                                       // proven for loudness-class
                                       // percepts; fabric
                                       // LUTs, no BSRAM block
    reg signed [15:0] sine_lut [0:1023];   // the sine wave, Q2.16, one
                                       // entry per value of the top ten
                                       // phase bits (scripts/gen_sine_lut.py);
                                       // BSRAM, read at the S3B edge

    initial begin
        $readmemh("dsp/phase_lut.hex", phase_lut);
        $readmemh("dsp/svf_fc_lut.hex", svf_fc_lut);
        $readmemh("dsp/q1_lut.hex", q1_lut);
        $readmemh("dsp/sine_lut.hex", sine_lut);
    end

    //----------------------------------------------------------------
    // The noise waveform's source: one generator for all 256 partials,
    // a fresh word every clock (noise_source.sv); S3B registers the
    // word the slot finds there, beside the phase.
    //----------------------------------------------------------------
    logic signed [15:0] noise_word;
    noise_source u_noise (
        .clk   (clk),
        .rst_n (rst_n),
        .word  (noise_word)
    );

    //----------------------------------------------------------------
    // Per-partial internal state RAM — semi dual-port
    //
    // no_rw_check: a write never names the row the read address names
    // in the same clock (the heading; checked below the last writeback),
    // so the block is read and written as it stands. Without it yosys
    // keeps the array's read of the old word for that clock: it holds
    // every write back a clock and takes the read behind it around the
    // block, two registers of the word's width a memory and a mux on
    // its output.
    //----------------------------------------------------------------
    (* no_rw_check *) reg signed [23:0] phase_ram  [0:NUM_PARTIALS-1];
    (* no_rw_check *) reg signed [35:0] ic1eq1_ram [0:NUM_PARTIALS-1];
    (* no_rw_check *) reg signed [35:0] ic2eq1_ram [0:NUM_PARTIALS-1];
    (* no_rw_check *) reg signed [35:0] ic1eq2_ram [0:NUM_PARTIALS-1];
    (* no_rw_check *) reg signed [35:0] ic2eq2_ram [0:NUM_PARTIALS-1];
    // The resonance limiter's gain state, UQ0.32 (section L): read at
    // S3B, written at L4, its own block (33 of its 36 bits).
    localparam int          LIMITER_W     = 33;
    localparam logic [32:0] LIMITER_UNITY = 33'h1_0000_0000;
    localparam int          LIMITER_GAIN_W = 17;        // the applied gain: the state's top bits, UQ0.16
    (* no_rw_check *) reg [LIMITER_W-1:0] limiter_ram [0:NUM_PARTIALS-1];

    // State RAMs start at zero (power-on init; also keeps X out of sim);
    // the limiter's gains at unity.
    integer i0;
    initial begin
        for (i0 = 0; i0 < NUM_PARTIALS; i0 = i0 + 1) begin
            phase_ram[i0]  = '0;
            ic1eq1_ram[i0] = '0;
            ic2eq1_ram[i0] = '0;
            ic1eq2_ram[i0] = '0;
            ic2eq2_ram[i0] = '0;
            limiter_ram[i0] = LIMITER_UNITY;
        end
    end

    //----------------------------------------------------------------
    // The note-on stroke (#624)
    //
    // A level in the SPI clock, taken through two flops and compared with
    // the value last consumed: a change is one note-on, and a second write
    // of the same word is nothing. The struck voice's bit of stroke_voices
    // stands for one sample, one pass of the writeback schedule, and the
    // state registers that reach the RAMs take the clear from it (#623). A
    // chord's note-ons land inside one another's windows, so each keeps its
    // own bit: one latched voice would lose all but the last.
    //----------------------------------------------------------------
    localparam int VOICE_W = VW - $clog2(synth_pkg::UNISON);   // a partial's voice: idx[7:3]
    localparam int VOICES  = NUM_PARTIALS / synth_pkg::UNISON;
    localparam int STROKE_WINDOW = synth_pkg::CYCLES_PER_SAMPLE - 1;
    initial begin
        if (synth_pkg::UNISON * synth_pkg::POLYPHONY != NUM_PARTIALS
            || VOICE_W != synth_pkg::STROKE_VOICE_W || VOICES != synth_pkg::POLYPHONY)
            $error("partial_pipeline: the partial layout and the stroke's voice field disagree");
        if (STROKE_WINDOW >= (1 << synth_pkg::TIMEBASE_W))
            $error("partial_pipeline: the stroke's window does not fit its counter");
    end

    logic [synth_pkg::STROKE_W-1:0]   stroke_meta, stroke_sync, stroke_last;
    logic [VOICES-1:0]                stroke_voices;
    logic [synth_pkg::TIMEBASE_W-1:0] stroke_age;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            {stroke_meta, stroke_sync} <= '0;
            stroke_last  <= '0;
            stroke_voices <= '0;
            stroke_age    <= '0;
        end else begin
            {stroke_meta, stroke_sync} <= {note_stroke, stroke_meta};
            stroke_last <= stroke_sync;
            if (stroke_sync != stroke_last) begin
                stroke_voices[stroke_sync[synth_pkg::STROKE_VOICE_W-1:0]] <= 1'b1;
                stroke_age <= synth_pkg::TIMEBASE_W'(STROKE_WINDOW);
            end else if (stroke_age != '0) begin
                stroke_age <= stroke_age - 1'b1;
            end else begin
                stroke_voices <= '0;
            end
        end
    end

    // A slot of a voice the stroke holds: its state registers take the
    // cleared state instead of the computed one.
    function automatic logic voice_struck(input logic [VW-1:0] index);
        voice_struck = stroke_voices[index[VW-1 -: VOICE_W]];
    endfunction

    //----------------------------------------------------------------
    // The pointer RAM: ten pointers a partial, 100 bits in three
    // 36-bit-wide blocks. Written whole in the SPI clock, read in the
    // system clock; nothing else about a partial is stored here, and it
    // needs no second page because an entry changes atomically and only
    // when the voice layout does.
    //----------------------------------------------------------------
    localparam int POINTER_RAM_W = 108;
    // One array a block: a memory with one write port is what maps to a
    // BSRAM, where a three-block array would be one memory with three.
    reg [35:0] pointer_block_0 [0:NUM_PARTIALS-1];
    reg [35:0] pointer_block_1 [0:NUM_PARTIALS-1];
    reg [35:0] pointer_block_2 [0:NUM_PARTIALS-1];
    // Every pointer starts at the sink area's zero word, so that a partial
    // nobody has pointed anywhere is silent.
    logic [POINTER_RAM_W-1:0] unpointed_entry;
    initial begin
        unpointed_entry = '0;
        for (int position = 0; position < synth_pkg::POINTERS_PER_PARTIAL; position++) begin
            unpointed_entry[position * synth_pkg::POINTER_W +: synth_pkg::POINTER_W]
                = synth_pkg::POINTER_ZERO;
        end
        for (int partial = 0; partial < NUM_PARTIALS; partial++) begin
            pointer_block_0[partial] = unpointed_entry[35:0];
            pointer_block_1[partial] = unpointed_entry[71:36];
            pointer_block_2[partial] = unpointed_entry[107:72];
        end
    end

    wire [POINTER_RAM_W-1:0] pointer_write_word = POINTER_RAM_W'(pointer_write_data);
    always_ff @(posedge sclk) begin
        if (pointer_write_enable) begin
            pointer_block_0[pointer_write_index] <= pointer_write_word[35:0];
        end
    end
    always_ff @(posedge sclk) begin
        if (pointer_write_enable) begin
            pointer_block_1[pointer_write_index] <= pointer_write_word[71:36];
        end
    end
    always_ff @(posedge sclk) begin
        if (pointer_write_enable) begin
            pointer_block_2[pointer_write_index] <= pointer_write_word[107:72];
        end
    end

    //----------------------------------------------------------------
    // F0/F1 — the pointer RAM read. A partial enters every second slot.
    //----------------------------------------------------------------
    wire             partial_start = slot_issue && !slot[0];
    wire [VW-1:0]    partial_index = slot[VW:1];

    logic [POINTER_RAM_W-1:0] f1_entry;
    always_ff @(posedge clk) begin
        f1_entry[35:0]   <= pointer_block_0[partial_index];
        f1_entry[71:36]  <= pointer_block_1[partial_index];
        f1_entry[107:72] <= pointer_block_2[partial_index];
    end

    function automatic logic [synth_pkg::POINTER_W-1:0] pointer_of(
            input logic [POINTER_RAM_W-1:0] entry, input int position);
        pointer_of = entry[position * synth_pkg::POINTER_W +: synth_pkg::POINTER_W];
    endfunction

    logic            f1_valid, f2_valid, f3_valid;
    logic [VW-1:0]   f1_idx, f2_idx, f3_idx;
    // the second group's ports, read in F2: the last pointers' words and, after them, the send
    // amounts beyond the first, which lie behind the sends' pointer. The rest are first-group
    // ports, and the last of them reads the probe's word in its other clocks
    localparam int SECOND_GROUP_POINTERS = synth_pkg::POINTERS_PER_PARTIAL - synth_pkg::SINK_READ_PORTS;
    localparam int SECOND_GROUP_PORTS = synth_pkg::SINK_WORDS_PER_PARTIAL - synth_pkg::SINK_READ_PORTS;
    localparam int PROBE_PORT = synth_pkg::SINK_READ_PORTS - 1;
    if (PROBE_PORT < SECOND_GROUP_PORTS) $error("partial_pipeline: the probe's port must be a first-group port");
    if (synth_pkg::POINTER_SENDS != synth_pkg::POINTERS_PER_PARTIAL - 1 || SECOND_GROUP_POINTERS < 1)
        $error("partial_pipeline: the sends' pointer must be the entry's last, in the second group");
    logic [synth_pkg::POINTER_W-1:0] f2_pointer [SECOND_GROUP_PORTS];

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) f1_valid <= 1'b0;
        else        f1_valid <= partial_start;
    end
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) f2_valid <= 1'b0;
        else        f2_valid <= f1_valid;
    end
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) f3_valid <= 1'b0;
        else        f3_valid <= f2_valid;
    end
    always_ff @(posedge clk) begin
        f1_idx <= partial_index;
        f2_idx <= f1_idx;
        f3_idx <= f2_idx;
    end

    // F1: the first six words. F2: the last five, with the pointers kept
    // from F1; a send amount beyond the first is the word after the one
    // before it, its address added here so that a register drives the
    // port. A partial is in F1 on odd slots and in F2 on even ones, so
    // the ports never serve two partials at once. A port no partial is
    // using is parked on the zero word, the row nothing writes: the sink
    // area's write takes a port's read for a clock (csp_sink_area), and
    // the firmware's words take one of the page the partials read, in
    // the pass's window, when every port is parked.
    always_ff @(posedge clk) begin
        for (int second = 0; second < SECOND_GROUP_PORTS; second++) begin
            if (second < SECOND_GROUP_POINTERS) begin
                f2_pointer[second] <= pointer_of(f1_entry, synth_pkg::SINK_READ_PORTS + second);
            end else begin
                f2_pointer[second] <= pointer_of(f1_entry, synth_pkg::POINTER_SENDS)
                                    + synth_pkg::POINTER_W'(second - SECOND_GROUP_POINTERS + 1);
            end
        end
    end

    always_comb begin
        for (int port = 0; port < synth_pkg::SINK_READ_PORTS; port++) begin
            if (f1_valid) begin
                sink_read_address[port] = 10'(pointer_of(f1_entry, port));
            end else if (port < SECOND_GROUP_PORTS && f2_valid) begin
                sink_read_address[port] = 10'(f2_pointer[port]);
            end else if (port == PROBE_PORT) begin
                sink_read_address[port] = probe_address;
            end else begin
                sink_read_address[port] = synth_pkg::POINTER_ZERO;
            end
        end
    end

    // the probe's word: the one the probe's port read, which is the clock after any address
    // that was not a partial's
    always_ff @(posedge clk) begin
        if (!f2_valid) probe_word <= sink_read_data[PROBE_PORT];
    end

    //----------------------------------------------------------------
    // F2/F3 — the sink words. The first six arrive in F2 and wait a
    // cycle; the last five arrive in F3.
    //----------------------------------------------------------------
    logic signed [17:0] f3_word [synth_pkg::SINK_READ_PORTS];
    always_ff @(posedge clk) begin
        for (int port = 0; port < synth_pkg::SINK_READ_PORTS; port++) begin
            f3_word[port] <= sink_read_data[port];
        end
    end

    //----------------------------------------------------------------
    // S1 — the partial's sink words, in registers.
    //----------------------------------------------------------------
    localparam int SEND_AMOUNTS_W = synth_pkg::SENDS * 18;

    logic        s1_valid;
    logic [VW-1:0] s1_idx;
    logic signed [17:0] s1_pitch_voice, s1_pitch_channel;
    logic signed [17:0] s1_cutoff;
    logic signed [17:0] s1_gain_voice, s1_gain_left, s1_gain_right;
    logic signed [17:0] s1_duty, s1_resonance, s1_mode;
    logic [SEND_AMOUNTS_W-1:0] s1_send_amounts;   // the channel's amount for each send, the first at the bottom

    always_ff @(posedge clk) begin
        // the first group, held from F2
        s1_pitch_voice    <= f3_word[synth_pkg::POINTER_PITCH_VOICE];
        s1_pitch_channel  <= f3_word[synth_pkg::POINTER_PITCH_CHANNEL];
        s1_cutoff         <= f3_word[synth_pkg::POINTER_CUTOFF];
        s1_gain_voice     <= f3_word[synth_pkg::POINTER_GAIN_VOICE];
        s1_gain_left      <= f3_word[synth_pkg::POINTER_GAIN_LEFT];
        s1_gain_right     <= f3_word[synth_pkg::POINTER_GAIN_RIGHT];
        // the second group, arriving now
        s1_duty           <= sink_read_data[synth_pkg::POINTER_DUTY - synth_pkg::SINK_READ_PORTS];
        s1_resonance      <= sink_read_data[synth_pkg::POINTER_RESONANCE - synth_pkg::SINK_READ_PORTS];
        s1_mode           <= sink_read_data[synth_pkg::POINTER_MODE - synth_pkg::SINK_READ_PORTS];
        for (int send = 0; send < synth_pkg::SENDS; send++) begin
            s1_send_amounts[send * 18 +: 18]
                <= sink_read_data[synth_pkg::POINTER_SENDS - synth_pkg::SINK_READ_PORTS + send];
        end
    end

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) s1_valid <= 1'b0;
        else        s1_valid <= f3_valid;
    end
    always_ff @(posedge clk) begin
        s1_idx   <= f3_idx;
    end

    //----------------------------------------------------------------
    // S2 — the pitch's sum of a voice word and a channel word (an add
    // only), and the rest carried; the phase comes out of its memory,
    // addressed by S1's index, for S3 to take
    //----------------------------------------------------------------
    logic        s2_valid;
    logic [VW-1:0] s2_idx;
    logic signed [18:0] s2_pitch_sum;
    logic signed [17:0] s2_cutoff;
    logic signed [17:0] s2_gain_voice, s2_gain_left, s2_gain_right;
    logic signed [17:0] s2_duty, s2_resonance;
    logic [2:0]  s2_wave;
    logic        s2_cascade;
    logic [1:0]  s2_filter_mode;
    logic signed [23:0] phase_word;      // the phase memory's read

    always_ff @(posedge clk) begin
        phase_word <= phase_ram[s1_idx];
    end

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) s2_valid <= 1'b0;
        else        s2_valid <= s1_valid;
    end
    always_ff @(posedge clk) begin
        s2_idx   <= s1_idx;
        s2_pitch_sum  <= {s1_pitch_voice[17], s1_pitch_voice}
                       + {s1_pitch_channel[17], s1_pitch_channel};
        s2_cutoff     <= s1_cutoff;
        s2_gain_voice <= s1_gain_voice;
        s2_gain_left  <= s1_gain_left;
        s2_gain_right <= s1_gain_right;
        s2_duty  <= s1_duty;
        s2_resonance <= s1_resonance;
        // the mode word: [2:0] waveform, [3] cascade, [5:4] filter type
        s2_wave  <= s1_mode[2:0];
        s2_cascade  <= s1_mode[3];
        s2_filter_mode <= s1_mode[5:4];
    end

    //----------------------------------------------------------------
    // Effective parameters, SATURATING into each parameter's legal range
    // so extreme sink values clamp instead of wrapping: adds, shifts and
    // clamps only, no multiply, within the silicon timing rule. Sink words
    // are Q4.14, 2^14 to the unit; the pipeline's pitch, cutoff and
    // resonance are UQ4.10, 2^10 to the octave, so a word is shifted right
    // by four.
    //   pitch, cutoff: octaves from middle C, biased to the pipeline's
    //          scale (synth_pkg::PITCH_REFERENCE); the cutoff clamps to
    //          the flat FC_MAX
    //   resonance: octaves of Q above Butterworth, never below it
    //   duty:  Q4.14 → Q0.24 with 1.0 = 2^23, <<< 9
    //----------------------------------------------------------------
    wire signed [18:0] pitch_octaves = (s2_pitch_sum >>> 4)
                                       + 19'($signed({5'b0, synth_pkg::PITCH_REFERENCE}));
    wire [13:0] eff_pitch =
        pitch_octaves[18]            ? 14'd0    :
        (pitch_octaves > 19'sd16383) ? 14'h3FFF : pitch_octaves[13:0];

    wire signed [18:0] cutoff_octaves = 19'(s2_cutoff >>> 4)
                                        + 19'($signed({5'b0, synth_pkg::PITCH_REFERENCE}));
    wire [13:0] eff_fc =
        cutoff_octaves[18] ? 14'd0 :
        (cutoff_octaves > 19'($signed({5'b0, synth_pkg::FC_MAX})))
            ? synth_pkg::FC_MAX :
        cutoff_octaves[13:0];

    wire signed [17:0] resonance_octaves = s2_resonance >>> 4;
    wire [13:0] eff_reso =
        resonance_octaves[17] ? 14'd0 : resonance_octaves[13:0];

    wire signed [26:0] duty_scaled = 27'(s2_duty) <<< 9;
    wire signed [23:0] eff_duty =
        (duty_scaled >  27'sd8388607) ? 24'sd8388607  :
        (duty_scaled < -27'sd8388608) ? -24'sd8388608 : duty_scaled[23:0];

    // The voice's gain: the word IS the linear gain (#176) — Q4.14, the
    // envelope's level × the velocity's amount as the control program
    // leaves it — clamped at unity, silent at zero and below (a released
    // level parks a step under zero). Every gain path is a multiply: this
    // word × the channel's left and right gains at S3C. No curve lives
    // here; a loudness law is the firmware's to compute, once, host-side.
    wire signed [17:0] gain_unity_clamped =
        (s2_gain_voice > 18'sd16384) ? 18'sd16384 : s2_gain_voice;
    wire gain_mute = s2_gain_voice <= 18'sd0;

    //----------------------------------------------------------------
    // S3 — LUT data, phase_inc/K, phase_next, oscillator waveform
    //----------------------------------------------------------------
    logic [23:0] s3_phase_inc_lut;
    logic [15:0] s3_svf_fc_lut;
    logic [16:0] s3_q1_lut;
    logic [3:0]  s3_reso_oct;
    logic        s3_reso_half;   // the half octave above s3_reso_oct, for the limiter's floor

    logic        s3_valid;
    logic [VW-1:0] s3_idx;
    logic signed [23:0] s3_phase;
    logic [3:0]  s3_pitch_oct;
    logic [3:0]  s3_fc_oct;
    logic [2:0]  s3_wave;
    logic signed [23:0] s3_duty;
    logic signed [17:0] s3_gain_voice; // the voice's linear gain, clamped at unity
    logic        s3_gain_mute;
    logic signed [17:0] s3_gain_left, s3_gain_right;
    logic        s3_cascade;
    logic [1:0]  s3_filter_mode;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) s3_valid <= 1'b0;
        else        s3_valid <= s2_valid;
    end
    always_ff @(posedge clk) begin
        s3_phase_inc_lut <= phase_lut[eff_pitch[9:0]];
        s3_svf_fc_lut     <= svf_fc_lut[eff_fc[9:0]];
        s3_q1_lut    <= q1_lut[eff_reso[9:6]];
        s3_reso_oct  <= eff_reso[13:10];
        s3_reso_half <= eff_reso[9];
        s3_idx   <= s2_idx;
        s3_phase <= phase_word;
        s3_pitch_oct <= eff_pitch[13:10];
        s3_fc_oct    <= eff_fc[13:10];
        s3_wave  <= s2_wave;
        s3_duty  <= eff_duty;
        s3_gain_voice    <= gain_unity_clamped;
        s3_gain_mute     <= gain_mute;
        s3_gain_left  <= s2_gain_left;
        s3_gain_right <= s2_gain_right;
        s3_cascade  <= s2_cascade;
        s3_filter_mode <= s2_filter_mode;
    end

    // S3 combinational datapath
    logic signed [23:0] phase_inc;
    logic signed [17:0] osc_sample;

    assign phase_inc = $signed(s3_phase_inc_lut) >>> (11 - s3_pitch_oct);
    // The cutoff coefficient K = word <<< (3 + octave) in Q8.28 is formed
    // in the filter: its g*state products take the 16-bit word and shift
    // the product by the octave instead (svf_tpt.sv, #428), the same bits
    // for two multipliers where K's full width took four. K is NOT
    // narrowed: the LUT+shift expands to ~22+ bits of real precision,
    // needed later for the noise oscillator and whistling-filter melodies.
    // Resonance decode: q1 = sqrt(2) * 2^-r in Q2.16. Same
    // LUT+barrel-shift shape as K; registered into S3B before the
    // S4 multiply (the silicon timing rule). At high octaves the
    // shift underflows to 0 — self-oscillation, by design.
    wire signed [17:0] q1_decoded =
        $signed({1'b0, s3_q1_lut}) >>> s3_reso_oct;

    // The phase advance is ONE adder, here, and its result is
    // REGISTERED (s3b_phase) before any waveform is generated from it.
    // Computing it twice -- once inside osc_core feeding the
    // waveforms, once below for the writeback -- hangs the waveform
    // path off the combinational sum, giving one cycle of
    // BSRAM read -> octave shift -> 24-bit add -> sine LUT -> mux.
    // That was the critical path of the whole design.
    wire signed [23:0] phase_next = s3_phase + phase_inc;

    // The voice gain as the S3C multiply takes it: the clamped word, or
    // zero for a silent voice; registered into S3B.
    wire signed [17:0] gain_decoded = s3_gain_mute ? 18'sd0 : s3_gain_voice;

    //----------------------------------------------------------------
    // S3B/S3C/S3D -- the resonance limiter's gain on the oscillator
    // (section L below). S3B works out the partial's attack shift and
    // addresses its gain state; S3C registers the waveform and the
    // state; S3D multiplies. Register-then-multiply keeps the
    // osc_core->reg critical path intact (no combinational mult in it).
    //
    // The attack shift: ATTACK_SH = ATTACK_BASE + log2(Q) - log2(fc) in
    // integer octaves (the resonance code's octave, the cutoff's), held
    // in SH_MIN … SH_MIN + 15 and carried as the count above SH_MIN.
    //----------------------------------------------------------------
    localparam int LIMITER_ATTACK_SH_MIN = 22;
    localparam int LIMITER_SHIFT_W       = 4;
    localparam int LIMITER_FLOOR_W       = 5;
    // What rides with the gain state to section L: the attack shift
    // count, the floor shift (how far down the resonance can have taken
    // the output, section L) and the cascade flag.
    localparam int LIMITER_CONTEXT_W     = LIMITER_SHIFT_W + LIMITER_FLOOR_W + 1;
    // SH_MIN keeps the step under half the gain (section L): twice the
    // largest overshoot, the state clamp's 96 less the threshold in
    // Q4.14, under 2^SH_MIN.
    initial begin
        if (2 * (96 * 2 ** 14 - int'(LIMITER_THRESHOLD)) >= 2 ** LIMITER_ATTACK_SH_MIN)
            $error("partial_pipeline: the limiter's step can exceed half the gain at ATTACK_SH %0d",
                   LIMITER_ATTACK_SH_MIN);
        if (LIMITER_ATTACK_BASE < LIMITER_ATTACK_SH_MIN)
            $error("partial_pipeline: LIMITER_ATTACK_BASE %0d is under the shift's floor %0d",
                   LIMITER_ATTACK_BASE, LIMITER_ATTACK_SH_MIN);
    end
    wire signed [5:0] limiter_shift_raw = 6'(s3_reso_oct) - 6'(s3_fc_oct)
                                        + 6'(LIMITER_ATTACK_BASE - LIMITER_ATTACK_SH_MIN);
    wire [LIMITER_SHIFT_W-1:0] limiter_shift_clamped =
        limiter_shift_raw[5]        ? '0 :
        (limiter_shift_raw > 6'sd15) ? '1 : limiter_shift_raw[LIMITER_SHIFT_W-1:0];
    // The floor shift (section L): the output is over the oscillator's
    // level by at most Q squared / 2 for the cascade (two sections at the
    // peak, the level half the threshold) and Q / 2 for the single
    // section, so with Q = 2^(r - 1/2) the gain is never needed under
    // 2^-(2r - 2) or 2^-(r - 3/2). The code's r is taken at the next
    // half octave up, which keeps the floor under the need at every
    // fraction: 2r is then {octave, half} + 1, and the shifts are
    // {octave, half} - 1 and octave - 1, never under zero.
    wire [LIMITER_FLOOR_W-1:0] limiter_floor_shift =
        s3_cascade ? (({s3_reso_oct, s3_reso_half} == '0) ? '0 : {s3_reso_oct, s3_reso_half} - 1'b1)
                   : ((s3_reso_oct == '0) ? '0 : {1'b0, s3_reso_oct - 1'b1});

    // S3B registers the ADVANCED PHASE (and duty/wave alongside it); the
    // waveform is generated from the registered value in S3B->S3C.
    logic               s3b_valid;   logic [VW-1:0] s3b_idx;
    logic [LIMITER_CONTEXT_W-1:0] s3b_limiter_context;
    logic [15:0] s3b_fc_mantissa;  logic [3:0] s3b_fc_oct;  logic signed [17:0] s3b_q1;
    logic               s3b_cascade;  logic [1:0] s3b_filter_mode;
    logic signed [23:0] s3b_phase;
    logic signed [17:0] s3b_gain_voice, s3b_gain_left, s3b_gain_right;
    logic signed [23:0] s3b_duty;  logic [2:0] s3b_wave;
    logic signed [24:0] s3b_pulse_max, s3b_pulse_min;   // the pulse's DC-corrected levels (osc_core: 2^23-1 - duty, -2^23 - duty)
    logic signed [15:0] s3b_sine;      // the sine at s3b_phase, the table's clocked read
    logic signed [15:0] s3b_noise;     // the generator's word for this slot
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) s3b_valid <= 1'b0;
        else        s3b_valid <= s3_valid;
    end
    always_ff @(posedge clk) begin
        s3b_idx<=s3_idx;
        s3b_limiter_context <= {limiter_shift_clamped, limiter_floor_shift, s3_cascade};
        s3b_fc_mantissa<=s3_svf_fc_lut; s3b_fc_oct<=s3_fc_oct; s3b_q1<=q1_decoded;
        s3b_cascade<=s3_cascade; s3b_filter_mode<=s3_filter_mode;
        s3b_phase<=phase_next; s3b_gain_voice<=gain_decoded;
        s3b_gain_left<=s3_gain_left; s3b_gain_right<=s3_gain_right;
        s3b_duty<=s3_duty; s3b_wave<=s3_wave;
        s3b_pulse_max <= 25'sd8388607  - 25'(s3_duty);
        s3b_pulse_min <= -25'sd8388608 - 25'(s3_duty);
        s3b_sine <= sine_lut[phase_next[23:14]];
        s3b_noise <= noise_word;
    end

    // The phase's writeback (BSRAM write port): the advanced phase is this
    // stage's, so it goes back to its memory from here and nothing carries
    // it past the filter. The row S1 addresses in the same clock is one or
    // two partials on (the heading).
    always_ff @(posedge clk) begin
        if (s3b_valid) begin
            phase_ram[s3b_idx] <= s3b_phase;
        end
    end

    // Waveform generation stands alone in its own stage, driven by the
    // REGISTERED phase (the sine read in block RAM alongside it, the
    // noise word registered beside it): a compare, a fold and a 5:1
    // mux, which must not be chained behind the phase adder.
    osc_core u_osc (
        .phase_next (s3b_phase),
        .duty       (s3b_duty),
        .pulse_max   (s3b_pulse_max),
        .pulse_min   (s3b_pulse_min),
        .wave       (s3b_wave),
        .sine       (s3b_sine),
        .noise      (s3b_noise),
        .sample_out (osc_sample)
    );

    // S3C registers the WAVEFORM and the limiter's gain state (the block
    // RAM read addressed at S3B). The multiply is S3D's, so nothing
    // chains a mux into a DSP.
    logic               s3c_valid;   logic [VW-1:0] s3c_idx;
    logic signed [17:0] s3c_osc;
    logic [LIMITER_W-1:0] s3c_limiter_gain;   logic [LIMITER_CONTEXT_W-1:0] s3c_limiter_context;
    logic [15:0] s3c_fc_mantissa;  logic [3:0] s3c_fc_oct;  logic signed [17:0] s3c_q1;
    logic               s3c_cascade;  logic [1:0] s3c_filter_mode;
    logic signed [35:0] s3c_gain_left, s3c_gain_right;   // voice × channel, Q8.28
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) s3c_valid <= 1'b0;
        else        s3c_valid <= s3b_valid;
    end
    always_ff @(posedge clk) begin
        s3c_idx<=s3b_idx;
        s3c_osc <= osc_sample;
        s3c_limiter_gain <= limiter_ram[s3b_idx];
        s3c_limiter_context <= s3b_limiter_context;
        s3c_fc_mantissa<=s3b_fc_mantissa; s3c_fc_oct<=s3b_fc_oct; s3c_q1<=s3b_q1;
        s3c_cascade<=s3b_cascade; s3c_filter_mode<=s3b_filter_mode;
        s3c_gain_left  <= s3b_gain_voice * s3b_gain_left;      // multiply only
        s3c_gain_right <= s3b_gain_voice * s3b_gain_right;
    end

    //----------------------------------------------------------------
    // S3D -- the limiter's gain multiply, on REGISTERED operands: the
    // oscillator times the state's top 17 bits (UQ0.16, unity 2^16).
    // It sits one stage after the waveform stage so that no cycle
    // chains the waveform mux into a DSP.
    //----------------------------------------------------------------
    // A Q4.14 value with four more integer bits, back in Q4.14's 18 bits:
    // clamped at ±8.0.
    function automatic logic signed [17:0] saturated(input logic signed [21:0] value);
        if (value > 22'sd131071) begin
            saturated = 18'sd131071;
        end else if (value < -22'sd131072) begin
            saturated = -18'sd131072;
        end else begin
            saturated = value[17:0];
        end
    endfunction

    // A product of two Q4.14 gains is Q8.28; back to Q4.14. The voice's
    // gain is 1.0 at the most, so the product is never over the channel's
    // word and fits where that word did.
    function automatic logic signed [17:0] gain_of(input logic signed [35:0] product);
        gain_of = 18'(product >>> 14);
    endfunction

    wire signed [35:0] osc_mul = s3c_osc * $signed({1'b0, s3c_limiter_gain[LIMITER_W-1 -: LIMITER_GAIN_W]});
    logic               s3d_valid;   logic [VW-1:0] s3d_idx;
    logic signed [17:0] s3d_osc;
    logic [LIMITER_W-1:0] s3d_limiter_gain;   logic [LIMITER_CONTEXT_W-1:0] s3d_limiter_context;
    logic [15:0] s3d_fc_mantissa;  logic [3:0] s3d_fc_oct;  logic signed [17:0] s3d_q1;
    logic               s3d_cascade;  logic [1:0] s3d_filter_mode;
    logic signed [17:0] s3d_gain_left, s3d_gain_right;   // Q4.14
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) s3d_valid <= 1'b0;
        else        s3d_valid <= s3c_valid;
    end
    always_ff @(posedge clk) begin
        s3d_idx<=s3c_idx;
        s3d_osc <= 18'($signed(osc_mul >>> 16));
        s3d_limiter_gain <= s3c_limiter_gain;
        s3d_limiter_context <= s3c_limiter_context;
        s3d_fc_mantissa<=s3c_fc_mantissa; s3d_fc_oct<=s3c_fc_oct; s3d_q1<=s3c_q1;
        s3d_cascade<=s3c_cascade; s3d_filter_mode<=s3c_filter_mode;
        s3d_gain_left  <= gain_of(s3c_gain_left);
        s3d_gain_right <= gain_of(s3c_gain_right);
    end

    //----------------------------------------------------------------
    // SVF core (TPT), stages S4..S9.
    //   g = K>>1 (= pi*fc/fs), R2 = q1, h = 1/D via reciprocal LUT.
    //   Unconditionally stable under cutoff-modulation-at-resonance.
    //   Streaming, latency 17; the gains and the limiter's state wait
    //   beside it. Its four
    //   states stay in their memories until the stage that uses each:
    //   the filter gives the index, the memory's word is there the clock
    //   after, and a stage register of the filter's takes it.
    //   See rtl/dsp/svf_tpt.sv.
    //----------------------------------------------------------------
    wire               s9_valid;
    wire [VW-1:0]      s9_idx;
    wire signed [17:0] s9_sample;
    wire signed [35:0] s9_ic1eq2n, s9_ic2eq2n;     // section 2's new states
    wire signed [17:0] s9_gain_l, s9_gain_r;
    wire signed [35:0] s9_level_sec2;
    wire [LIMITER_W-1:0] s9_limiter_gain;
    wire [LIMITER_CONTEXT_W-1:0] s9_limiter_context;

    wire                section1_valid;            // section 1's new states, as the filter holds them
    wire [VW-1:0]       section1_idx;
    wire signed [35:0]  section1_ic1eq, section1_ic2eq;
    // A slot of a struck voice takes the filter's states at zero in place
    // of the computed ones, in the filter's registers, so that the state
    // RAMs' data pins are registers (#623).
    wire [VW-1:0]       filter_clear_idx;
    wire                filter_clear = voice_struck(filter_clear_idx);
    wire [VW-1:0]       ic1eq1_idx, ic2eq1_idx, section2_idx;
    logic signed [35:0] ic1eq1_word, ic2eq1_word, ic1eq2_word, ic2eq2_word;   // the state memories' reads
    always_ff @(posedge clk) begin
        ic1eq1_word <= ic1eq1_ram[ic1eq1_idx];
        ic2eq1_word <= ic2eq1_ram[ic2eq1_idx];
        ic1eq2_word <= ic1eq2_ram[section2_idx];
        ic2eq2_word <= ic2eq2_ram[section2_idx];
    end

    svf_tpt #(.IDXW(VW), .LIMITER_W(LIMITER_W + LIMITER_CONTEXT_W)) u_svf (
        .clk(clk), .rst_n(rst_n),
        .in_valid(s3d_valid), .in_idx(s3d_idx),
        .in_osc(s3d_osc), .in_k_mantissa(s3d_fc_mantissa), .in_k_octave(s3d_fc_oct), .in_q1(s3d_q1),
        .ic1eq1_idx(ic1eq1_idx), .ic1eq1(ic1eq1_word),
        .ic2eq1_idx(ic2eq1_idx), .ic2eq1(ic2eq1_word),
        .section2_idx(section2_idx), .ic1eq2(ic1eq2_word), .ic2eq2(ic2eq2_word),
        .section1_valid(section1_valid), .section1_idx(section1_idx),
        .section1_ic1eq(section1_ic1eq), .section1_ic2eq(section1_ic2eq),
        .out_ic1eq2n(s9_ic1eq2n), .out_ic2eq2n(s9_ic2eq2n),
        .clear_idx(filter_clear_idx), .clear(filter_clear),
        .in_cascade(s3d_cascade), .in_filter_mode(s3d_filter_mode),
        .in_gain_l(s3d_gain_left), .in_gain_r(s3d_gain_right),
        .in_limiter({s3d_limiter_gain, s3d_limiter_context}),
        .out_valid(s9_valid), .out_idx(s9_idx), .out_sample(s9_sample), .out_level(s9_level_sec2),
        .out_gain_l(s9_gain_l), .out_gain_r(s9_gain_r),
        .out_limiter({s9_limiter_gain, s9_limiter_context})
    );

    //----------------------------------------------------------------
    // S10 — gain multiply on the SVF's registered outputs  (DSP)
    //----------------------------------------------------------------
    logic        s10_valid;
    logic [VW-1:0] s10_idx;
    logic signed [21:0] s10_outl, s10_outr;   // Q4.14 × gain up to ±8: 22 bits, no clamp

    logic signed [35:0] prod_l, prod_r;
    always_comb begin
        prod_l = s9_sample * s9_gain_l;
        prod_r = s9_sample * s9_gain_r;
    end

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) s10_valid <= 1'b0;
        else        s10_valid <= s9_valid;
    end
    always_ff @(posedge clk) begin
        s10_idx  <= s9_idx;
        s10_outl <= 22'(prod_l >>> 14);
        s10_outr <= 22'(prod_r >>> 14);
    end

    //----------------------------------------------------------------
    // The mix's sum, from S10's registers
    //
    // Mixdown headroom: a term is at most ±64 and 256 of them ±16384,
    // an eighth of what the Q18.14 sum holds (synth_pkg::SUM_W), so the
    // sum cannot overflow. The master limiter takes 26 bits, Q12.14
    // (master_limiter.sv, #416): the sum is published at the tick
    // clamped to them, ±2048, which is 72 dB over the level at which the
    // limiter's own clip to Q0.24 ends everything anyway.
    //----------------------------------------------------------------
    localparam logic signed [25:0] LIMITER_INPUT_MAX = 26'sh1FFFFFF;
    localparam logic signed [25:0] LIMITER_INPUT_MIN = 26'sh2000000;
    function automatic logic signed [25:0] limiter_input(input logic signed [synth_pkg::SUM_W-1:0] sum);
        if (sum > synth_pkg::SUM_W'(LIMITER_INPUT_MAX)) begin
            limiter_input = LIMITER_INPUT_MAX;
        end else if (sum < synth_pkg::SUM_W'(LIMITER_INPUT_MIN)) begin
            limiter_input = LIMITER_INPUT_MIN;
        end else begin
            limiter_input = sum[25:0];
        end
    endfunction

    logic signed [synth_pkg::SUM_W-1:0] mix_acc_l, mix_acc_r;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            mix_acc_l <= '0;
            mix_acc_r <= '0;
            mix_left  <= '0;
            mix_right <= '0;
        end else begin
            if (sample_tick) begin
                // sample boundary: publish the finished sum, start
                // accumulating the next sample
                mix_left  <= limiter_input(mix_acc_l);
                mix_right <= limiter_input(mix_acc_r);
                mix_acc_l <= '0;
                mix_acc_r <= '0;
            end else if (s10_valid) begin
                mix_acc_l <= mix_acc_l + synth_pkg::SUM_W'(s10_outl);
                mix_acc_r <= mix_acc_r + synth_pkg::SUM_W'(s10_outr);
            end
        end
    end

    // The filter's state writeback — sync-only processes (BSRAM write
    // ports), each section's pair from the filter's registers where the
    // section ends. The row written is never a row read in the same clock:
    // the reads' addresses are 8 and 9 clocks ahead of the write, 4 or 5
    // partials (the heading). A struck voice's slots carry the cleared
    // state in place of the computed one (the filter's registers; L4
    // below), so what is written here is what the registers hold (#623).
    always_ff @(posedge clk) begin
        if (section1_valid) begin
            ic1eq1_ram[section1_idx] <= section1_ic1eq;
            ic2eq1_ram[section1_idx] <= section1_ic2eq;
        end
        if (s9_valid) begin
            ic1eq2_ram[s9_idx] <= s9_ic1eq2n;
            ic2eq2_ram[s9_idx] <= s9_ic2eq2n;
        end
    end

    //----------------------------------------------------------------
    // S11/S12 — the effects sends
    //
    // A send is the partial's left and right after its gains, times the
    // channel's amount for that send, summed over the partials as the mix
    // is, in the mix's format (synth_pkg::SUM_W), and published at the
    // tick. The amount is the sink word as it stands: the firmware keeps
    // it at 1.0 or under, and the term is then never over its operand.
    //
    // The one clamp on the way is the multiplier's: it takes 18 bits where
    // S10's output has 22, so S11 takes that output as Q4.14, saturated
    // at ±8.0. It bites only on a partial whose channel gain is over 1.0
    // and whose filter rings over 1.0 at once; a gain format that ends at
    // 1.0 would make it unnecessary.
    //
    // The amounts were read with the last sink words and wait in the
    // shadow SRAM for the partial's output: from S1's registers to S11's
    // is S2, S3, S3B, S3C and S3D, the filter, S10 and S11.
    //----------------------------------------------------------------
    localparam int SVF_LATENCY       = 17;
    localparam int SEND_AMOUNT_DELAY = 5 + SVF_LATENCY + 2;
    localparam int DELAY_LINE_MAX    = 16;      // delay_line's longest
    if (SEND_AMOUNT_DELAY < DELAY_LINE_MAX + 2 || SEND_AMOUNT_DELAY > 2 * DELAY_LINE_MAX)
        $error("partial_pipeline: the send amounts' wait must fit two delay lines");

    logic [SEND_AMOUNTS_W-1:0] send_amounts_midway, s11_send_amounts;
    delay_line #(.WIDTH (SEND_AMOUNTS_W), .DELAY (DELAY_LINE_MAX)) u_delay_send_amounts_first (
        .clk (clk), .d (s1_send_amounts), .q (send_amounts_midway)
    );
    delay_line #(.WIDTH (SEND_AMOUNTS_W), .DELAY (SEND_AMOUNT_DELAY - DELAY_LINE_MAX)) u_delay_send_amounts_last (
        .clk (clk), .d (send_amounts_midway), .q (s11_send_amounts)
    );

    logic               s11_valid, s12_valid;
    logic signed [17:0] s11_out_l, s11_out_r;
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            s11_valid <= 1'b0;
            s12_valid <= 1'b0;
        end else begin
            s11_valid <= s10_valid;
            s12_valid <= s11_valid;
        end
    end
    always_ff @(posedge clk) begin
        s11_out_l <= saturated(s10_outl);
        s11_out_r <= saturated(s10_outr);
    end

    for (genvar send = 0; send < synth_pkg::SENDS; send++) begin : g_send
        wire signed [17:0] s11_amount = s11_send_amounts[send * 18 +: 18];
        logic signed [35:0] product_l, product_r;
        always_comb begin
            product_l = s11_out_l * s11_amount;
            product_r = s11_out_r * s11_amount;
        end

        logic signed [21:0] s12_term_l, s12_term_r;   // Q8.14, as S10's output
        always_ff @(posedge clk) begin
            s12_term_l <= 22'(product_l >>> 14);
            s12_term_r <= 22'(product_r >>> 14);
        end

        logic signed [synth_pkg::SUM_W-1:0] sum_l, sum_r;
        always_ff @(posedge clk or negedge rst_n) begin
            if (!rst_n) begin
                sum_l            <= '0;
                sum_r            <= '0;
                send_left[send]  <= '0;
                send_right[send] <= '0;
            end else begin
                if (sample_tick) begin
                    send_left[send]  <= sum_l;
                    send_right[send] <= sum_r;
                    sum_l            <= '0;
                    sum_r            <= '0;
                end else if (s12_valid) begin
                    sum_l <= sum_l + synth_pkg::SUM_W'(s12_term_l);
                    sum_r <= sum_r + synth_pkg::SUM_W'(s12_term_r);
                end
            end
        end
    end

    //----------------------------------------------------------------
    // L — the resonance limiter's gain step (#427)
    //
    // A feedback limiter per partial in the master's form
    // (master_limiter.sv), with the filter inside the loop: the
    // detector reads the filter's output before its saturation (the
    // cascade's, up to the state clamp), and the gain it sets is
    // applied to the oscillator at S3D, before the filter, one sample
    // later. The filter sees the oscillator at its nominal level (the
    // voice's gain comes after it, at S10), so what the output has over
    // the oscillator's full scale is resonance, and the threshold says
    // how much of it may stay: twice the full scale, 6 dB. The single
    // section gets the same loop (its peak grows as Q, the cascade's as
    // Q squared). The gain state is UQ0.32 (unity 2^32), one word per
    // partial in limiter_ram, and each sample takes one step:
    //
    //   |y| over the threshold:        gain -= (gain * overshoot) >> ATTACK_SH
    //      The master's attack: the step is proportional to the gain AND
    //      to the overshoot, so the log of the gain integrates the
    //      overshoot; the loop gain per sample is THRESHOLD / 2^ATTACK_SH
    //      whatever the signal level, and the attack's time constant is
    //      2^ATTACK_SH / THRESHOLD samples. Never below the floor.
    //   the resonator quiet:           gain += (gain >> RELEASE_SH) + 1
    //      Exponential in amplitude, a constant number of dB a sample,
    //      the envelopes' decay convention, RELEASE_SH = ATTACK_SH - K:
    //      the release follows the filter as the attack does, 1.5 to
    //      3 dB per filter time constant on every partial, so the
    //      overrun into the band (its rate times the filter's lag) is
    //      the same on every partial and inside the band. The 1 keeps it moving where the
    //      shift gives nothing; the sum is clamped at unity, where the
    //      state starts.
    //   neither:                       the gain holds.
    //
    // The floor. The cascade's peak gain is at most Q squared, the single
    // section's Q, so the output can be over the oscillator's level by at
    // most that, and the gain is never taken below what undoes it (the
    // shift worked out at S3B from the resonance code). Without
    // it the loop winds up: a resonant ring-up reaches the ±8 rail in a
    // few samples and the state clamp (±96, svf_tpt) a few later, and
    // once the oscillator is turned down the stored energy still takes
    // the filter's own time to decay below the rail, during which the
    // attack keeps integrating a rail-sized overshoot; measured, the
    // gain went to -93 dB where -54 was needed, then took the release's
    // time to come back.
    //
    // The release gate reads the resonator's energy, not the output.
    // |y| crosses zero twice a cycle, so any test of it against a level
    // is true for part of every cycle and a release gated on it fights
    // the attack (the hold error of such a loop is the release rate times
    // the loop's time constant; measured, +5 dB on the cascade at Q 8).
    // The filter's two integrator states stand in quadrature at
    // resonance (the band-pass and the low-pass, equal and 90 degrees
    // apart), so the larger of their magnitudes is at least 0.707 of the
    // ring's envelope at every sample: the resonator is quiet when both
    // are under the oscillator's full scale (2^27 in Q8.28, the top
    // nine bits of each state agreeing), which a ring over 0.707 times
    // the threshold never is. In the band between, the gain holds, so
    // the attack and the release never balance against each other. A
    // release lifting the gain into the band overruns by its rate times
    // the filter's lag, which is why the release follows the filter too.
    // The states read are the section's whose output the partial takes,
    // as the filter's registers hold them: a struck voice's read as quiet.
    //
    // The attack follows the filter. The master's plant is a multiply,
    // instantaneous; here a gain change at the oscillator reaches the
    // detector only once the filter has rung up to the new level, in
    // about Q cycles of the cutoff (tau = Q / (pi fc): 100 ms at 100 Hz
    // and Q 32, 2 ms at 5 kHz). An attack faster than that overshoots
    // and the loop pumps at the filter's rate; so the attack is matched
    // to the partial, from the two log-domain words the pipeline holds
    // (S3B): ATTACK_SH = ATTACK_BASE + log2(Q) - log2(fc). Each octave of
    // Q doubles the time constant, each octave of cutoff halves it.
    //
    // No cap on the attack step (the master caps at half the gain): the
    // overshoot is at most the state clamp's 96 less the threshold and
    // ATTACK_SH at least SH_MIN, so the step is under half the gain by
    // construction (the elaboration check at S3B), and the state never
    // crosses zero. Reading the level before the ±8 saturation is what
    // makes the onset short: a ring at Q 32 is at the rail 16 samples
    // into the note, and the way down is the clamped overshoot over
    // 2^ATTACK_SH a sample; at 95 instead of 7 it is twelve times faster,
    // with the loop gain near the threshold unchanged.
    //
    // The walk after the filter's output register (S9), one operation
    // class a stage:
    //   L1  over?, quiet?, the overshoot
    //   L2  gain[32:16] x overshoot (one DSP)
    //   L3  the two candidates: the product shifted and subtracted; the
    //       gain shifted and added (or held)
    //   L4  the new state: the attack's candidate floored when over, else
    //       the release's clamped at unity
    //   then the write to limiter_ram, 24 clocks after the read was
    //   addressed at S3B: on the other clock parity, so a read and a
    //   write never share a clock, and 24 < 256 slots.
    //----------------------------------------------------------------
    localparam int OVERSHOOT_W = 17;                          // (96 - 1) * 2^10 fits
    localparam int OVERSHOOT_SCALE = 4;                       // the overshoot's units: Q4.14 >> 4
    localparam int LIMITER_RELEASE_SH_MIN = LIMITER_ATTACK_SH_MIN - LIMITER_RELEASE_K;
    localparam int QUIET_TOP_BITS = 36 - 27;                  // a state under 2^27 (8192 Q4.14): its top nine bits agree
    initial begin
        if (LIMITER_RELEASE_SH_MIN < 1 || LIMITER_RELEASE_SH_MIN + 15 > LIMITER_W - 2)
            $error("partial_pipeline: LIMITER_RELEASE_K %0d puts the release shift outside 1 … %0d", LIMITER_RELEASE_K, LIMITER_W - 2);
    end

    // the resonator's energy: the states of the section the output comes from
    wire [LIMITER_SHIFT_W-1:0] s9_limiter_shift = s9_limiter_context[LIMITER_CONTEXT_W-1 -: LIMITER_SHIFT_W];
    wire [LIMITER_FLOOR_W-1:0] s9_limiter_floor = s9_limiter_context[LIMITER_FLOOR_W:1];
    wire                       s9_cascade       = s9_limiter_context[0];

    // The level the detector reads: the cascade's output before its
    // saturation (up to the ±96 state clamp, so a railed ring is seen
    // for what it is and the oscillator comes down twelve times faster
    // than the ±8 word would allow); the single section's saturated
    // word, its peak growing as Q, at most 6 dB over the rail. The
    // overshoot over the threshold is carried in units of 2^-10 (Q4.14
    // >> 4) so that 95 fits the 17-bit DSP operand.
    wire signed [35:0] s9_level     = s9_cascade ? s9_level_sec2 : (36'(s9_sample) <<< 14);
    wire        [35:0] s9_level_mag = s9_level[35] ? (~s9_level + 36'd1) : s9_level;
    wire signed [22:0] s9_overshoot_q414 = 23'($signed({1'b0, s9_level_mag[35:14]})) - 23'($signed({5'b0, LIMITER_THRESHOLD}));
    function automatic logic state_quiet(input logic signed [35:0] state);
        state_quiet = (state[35 -: QUIET_TOP_BITS] == '0) || (state[35 -: QUIET_TOP_BITS] == '1);
    endfunction
    // Section 1's states are in the filter's registers as section 1 ends, a
    // section's latency before S9: their verdict waits that long in a bit.
    localparam int SECTION_LATENCY = 7;                       // svf_tpt.sv: section 2's seven stages
    logic [SECTION_LATENCY-1:0] section1_quiet;
    always_ff @(posedge clk) begin
        section1_quiet <= {section1_quiet[SECTION_LATENCY-2:0],
                           state_quiet(section1_ic1eq) && state_quiet(section1_ic2eq)};
    end
    wire s9_quiet = s9_cascade ? (state_quiet(s9_ic1eq2n) && state_quiet(s9_ic2eq2n))
                               : section1_quiet[SECTION_LATENCY-1];

    // L1
    logic                       l1_valid;
    logic [VW-1:0]              l1_idx;
    logic                       l1_over, l1_quiet;
    logic [OVERSHOOT_W-1:0]     l1_overshoot;
    logic [LIMITER_W-1:0]       l1_limiter_gain;
    logic [LIMITER_SHIFT_W-1:0] l1_limiter_shift;
    logic [LIMITER_FLOOR_W-1:0] l1_limiter_floor;
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) l1_valid <= 1'b0;
        else        l1_valid <= s9_valid;
    end
    always_ff @(posedge clk) begin
        l1_idx           <= s9_idx;
        l1_over          <= s9_overshoot_q414 > 23'sd0;
        l1_quiet         <= s9_quiet;
        l1_overshoot     <= s9_overshoot_q414[OVERSHOOT_W+3:4];
        l1_limiter_gain  <= s9_limiter_gain;
        l1_limiter_shift <= s9_limiter_shift;
        l1_limiter_floor <= s9_limiter_floor;
    end

    // L2: the product, 17 x 17 unsigned
    logic                       l2_valid;
    logic [VW-1:0]              l2_idx;
    logic                       l2_over, l2_quiet;
    logic [33:0]                l2_product;
    logic [LIMITER_W-1:0]       l2_limiter_gain;
    logic [LIMITER_SHIFT_W-1:0] l2_limiter_shift;
    logic [LIMITER_FLOOR_W-1:0] l2_limiter_floor;
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) l2_valid <= 1'b0;
        else        l2_valid <= l1_valid;
    end
    always_ff @(posedge clk) begin
        l2_idx           <= l1_idx;
        l2_over          <= l1_over;
        l2_quiet         <= l1_quiet;
        l2_product       <= l1_limiter_gain[LIMITER_W-1 -: LIMITER_GAIN_W] * l1_overshoot;
        l2_limiter_gain  <= l1_limiter_gain;
        l2_limiter_shift <= l1_limiter_shift;
        l2_limiter_floor <= l1_limiter_floor;
    end

    // L3: the candidates. The product carries the gain's top 17 bits and
    // the overshoot's units are 2^-4, so the attack shift is ATTACK_SH -
    // 20: SH_MIN - 20 fixed, then the partial's count (a 4-level mux in
    // front of the subtractor); the release step is the gain shifted by
    // RELEASE_SH_MIN, then the same count. The release candidate is the
    // gain itself unless the resonator is quiet: the step is masked,
    // not the adder.
    wire [33:0]          l2_step_floor   = l2_product >> (LIMITER_ATTACK_SH_MIN - LIMITER_GAIN_W + 1 - OVERSHOOT_SCALE);
    wire [LIMITER_W-1:0] l2_attack_step  = LIMITER_W'(l2_step_floor >> l2_limiter_shift);
    wire [LIMITER_W-1:0] l2_release_step = l2_quiet ? ((l2_limiter_gain >> LIMITER_RELEASE_SH_MIN) >> l2_limiter_shift) : '0;
    // The floor is the power of two 2^(32 - floor shift); a value is
    // under it when every bit from that one up is clear, which the mask
    // of those bits tests with no compare chain (the mask is all ones
    // shifted, the floor its lowest set bit). The attack stops at the
    // floor from above; a gain already under it (the resonance word
    // fell, and the floor rose past the gain) is left to the attack and
    // the release, never lifted: a jump to the floor would be a step of
    // tens of dB in one sample.
    wire [LIMITER_W-1:0] l2_floor_mask = ~({LIMITER_W{1'b1}} >> (6'(l2_limiter_floor) + 6'd1));
    logic                 l3_valid;
    logic [VW-1:0]        l3_idx;
    logic                 l3_over, l3_floored;
    logic [LIMITER_W-1:0] l3_attack_c;
    logic [LIMITER_W:0]   l3_release_c;                       // up to unity plus the step: a bit wider
    logic [LIMITER_W-1:0] l3_floor_mask;
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) l3_valid <= 1'b0;
        else        l3_valid <= l2_valid;
    end
    always_ff @(posedge clk) begin
        l3_idx       <= l2_idx;
        l3_over      <= l2_over;
        l3_floored   <= (l2_limiter_gain & l2_floor_mask) != '0;      // the gain is at or over the floor
        l3_attack_c  <= l2_limiter_gain - l2_attack_step;
        l3_release_c <= {1'b0, l2_limiter_gain} + {1'b0, l2_release_step} + (LIMITER_W + 1)'(l2_quiet);
        l3_floor_mask <= l2_floor_mask;
    end

    // L4: the new state, the gain for the next sample. The release
    // candidate is over unity when bit 32 is set with anything under it
    // (unity is bit 32 alone) or bit 33 is set: no compare chain. A slot of
    // a struck voice takes unity in place of either, so that the state
    // RAM's data pins stay the registers they were (#623).
    wire [LIMITER_W-1:0] l3_floor_value = l3_floor_mask & ~(l3_floor_mask << 1);   // the mask's lowest set bit
    wire attack_under_floor = l3_floored && ((l3_attack_c & l3_floor_mask) == '0);
    wire release_over_unity = l3_release_c[LIMITER_W]
                            || (l3_release_c[LIMITER_W-1] && |l3_release_c[LIMITER_W-2:0]);
    wire l3_struck = voice_struck(l3_idx);
    logic                 l4_valid;
    logic [VW-1:0]        l4_idx;
    logic [LIMITER_W-1:0] l4_limiter_gain;
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) l4_valid <= 1'b0;
        else        l4_valid <= l3_valid;
    end
    always_ff @(posedge clk) begin
        l4_idx          <= l3_idx;
        l4_limiter_gain <= l3_struck ? LIMITER_UNITY :
                           l3_over ? (attack_under_floor ? l3_floor_value : l3_attack_c) :
                           release_over_unity ? LIMITER_UNITY : l3_release_c[LIMITER_W-1:0];
    end

    always_ff @(posedge clk) begin
        if (l4_valid) begin
            limiter_ram[l4_idx] <= l4_limiter_gain;
        end
    end

`ifndef SYNTHESIS
    // The rule the state memories are built on: no clock in which a write names the row the
    // memory's read address names.
    always_ff @(posedge clk) begin
        if (s3b_valid && s1_idx == s3b_idx)
            $error("partial_pipeline: the phase of partial %0d is read in the clock it is written", s3b_idx);
        if (section1_valid && (ic1eq1_idx == section1_idx || ic2eq1_idx == section1_idx))
            $error("partial_pipeline: a state of section 1 of partial %0d is read in the clock it is written", section1_idx);
        if (s9_valid && section2_idx == s9_idx)
            $error("partial_pipeline: a state of section 2 of partial %0d is read in the clock it is written", s9_idx);
        if (l4_valid && s3b_idx == l4_idx)
            $error("partial_pipeline: the limiter's state of partial %0d is read in the clock it is written", l4_idx);
    end
`endif

endmodule

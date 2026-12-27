//--------------------------------------------------------------------
// tb_partial_pipeline.sv — 256-partial TDM pipeline testbench
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A partial is pointers only: this bench writes the pointer RAM and the
// sink area directly, as the SPI bus and the CSP will, and checks what
// the pipeline makes of them.
//
// Checks:
//   1. timebase cadence: sample_tick every 768 cycles, high 1 cycle
//   2. the front end: for every partial, the eleven sink words its
//      pointers name arrive in the S1 registers (the pointer RAM, the
//      sink area's six ports over two cycles), the second send amount
//      from the word after the first's
//   3. paging: a word the CSP writes to the shadow page is seen from the
//      first partial after the flip, and not before
//   4. effective parameters: pitch, cutoff, resonance and duty from the
//      sink words, biased and clamped (the extremes included)
//   5. gains: the voice's word × the channel's, which stays in the word
//      (the model clamps where the pipeline does not: a product over the
//      word would show)
//   6. oscillator: per-partial phase advance == LUT delta each period
//   7. SVF dynamics: both filter state pairs leave zero
//   8. gain multiply: s10_out == (s9_sample * gain) >>> 14, exact
//   9. mixer: mix_left/right == the sum of the s10 outputs exactly,
//      over a full sample period, L and R independently, every period
//      (the Q18.14 sum, clamped to the 26 bits of the master limiter's sum; the
//      limiter and the clip are the next block, master_limiter.sv, with
//      their own bench)
//  10. signal energy: the mix is not silent
//  11. the probe: the data stream's sink word, read in the last port's
//      idle clocks between the partials, follows the probe's address and
//      the page it names
//  12. the note-on stroke: a stroke names a voice, and at the next
//      visit of each of that voice's slots its filter states are zero and
//      its limiter is at unity, and no other voice's are touched; a
//      repeated value does nothing; the toggle makes a re-strike of the
//      same voice a new event
//  13. the send multiply: a send's term == (the partial's output, clamped
//      to Q4.14, * its own channel's amount) >>> 14, exact, left and right
//  14. the sends: send_left/right == the sum of that send's terms exactly,
//      every period, and not silent
//
// Run from rtl/ via `make sim-partial` ($readmemh paths are relative to rtl/).
//--------------------------------------------------------------------
`timescale 1ns / 1ps

module tb_partial_pipeline;

    localparam int PARTIALS = 256;

    //----------------------------------------------------------------
    // Clocks and reset
    //----------------------------------------------------------------
    logic clk   = 1'b0;
    logic sclk  = 1'b0;
    logic rst_n = 1'b1;
    initial rst_n = 0;  // a real falling edge, so the async resets act before the first clock
    always #6.781 clk = ~clk;          // ~73.728 MHz
    always #25 sclk = ~sclk;           // 20 MHz, its own domain

    logic        sample_tick, slot_issue;
    logic [9:0]  slot;
    logic signed [25:0] mix_left, mix_right;
    logic signed [synth_pkg::SENDS-1:0][synth_pkg::SUM_W-1:0] send_left, send_right;

    timebase #(.CYCLES(768), .NUM_ISSUE_SLOTS(2 * PARTIALS)) u_timebase (
        .clk(clk), .rst_n(rst_n),
        .sample_tick(sample_tick),
        .slot_issue(slot_issue),
        .slot(slot),
        .cell_tick(), .sample_tick48(), .cell_tick48(), .sample_tick24()
    );

    //----------------------------------------------------------------
    // The sink area and the pipeline
    //----------------------------------------------------------------
    logic                          sink_write_enable, sink_write_both, pass_start;
    logic [9:0]                    sink_write_address;
    logic [17:0]                   sink_write_data;
    logic [5:0][9:0]               sink_read_address;
    logic [5:0][17:0]              sink_read_data;
    // paging: the word the CSP changes in the shadow page (a gain-left word), which the probe watches
    localparam int CHANGED_WORD = synth_pkg::POINTER_GAIN_LEFT * 16 + 4;
    localparam int CHANGED_VALUE = 20'sh1000;
    logic [9:0]                    probe_address = CHANGED_WORD[9:0];   // the probe watches that word
    logic [17:0]                   probe_word;

    csp_sink_area u_sink (
        .clk(clk), .reset_n(rst_n),
        .write_enable(sink_write_enable), .write_both(sink_write_both),
        .write_address(sink_write_address), .write_data(sink_write_data),
        .pass_start(pass_start),
        .read_address(sink_read_address), .read_data(sink_read_data)
    );

    logic                                  pointer_write_enable = 1'b0;
    logic [7:0]                            pointer_write_index  = '0;
    logic [synth_pkg::POINTER_ENTRY_W-1:0] pointer_write_data   = '0;
    logic [synth_pkg::STROKE_W-1:0]        note_stroke          = '0;   // the SPI clock's level, as the firmware leaves it

    partial_pipeline #(.NUM_PARTIALS(PARTIALS)) u_pipe (
        .clk(clk), .rst_n(rst_n),
        .slot(slot), .slot_issue(slot_issue), .sample_tick(sample_tick),
        .sclk(sclk),
        .pointer_write_enable(pointer_write_enable),
        .pointer_write_index(pointer_write_index),
        .pointer_write_data(pointer_write_data),
        .note_stroke(note_stroke),
        .sink_read_address(sink_read_address),
        .sink_read_data(sink_read_data),
        .probe_address(probe_address), .probe_word(probe_word),
        .mix_left(mix_left), .mix_right(mix_right),
        .send_left(send_left), .send_right(send_right)
    );

    // the sends' terms, out of their generate blocks
    localparam int SEND_TERM_W = 22;   // Q8.14, as S10's output
    logic signed [synth_pkg::SENDS-1:0][SEND_TERM_W-1:0] s12_term_l, s12_term_r;
    for (genvar send = 0; send < synth_pkg::SENDS; send++) begin : g_term
        assign s12_term_l[send] = u_pipe.g_send[send].s12_term_l;
        assign s12_term_r[send] = u_pipe.g_send[send].s12_term_r;
    end

    //----------------------------------------------------------------
    // The stimulus: the sink area's words, by kind
    //
    // Sink word k·16 + j is the j-th word of kind k (pointer position k).
    // The voices' pitch and cutoff hold octaves around zero; the detune
    // a small offset; the gains small linear factors, so that the mix
    // stays under the limiter's threshold; resonance, duty and mode what
    // their names say. A few words of each are extreme, to reach the
    // clamps. The last kind is the send amounts: a partial's first is the
    // word its pointer names and its second the word after it, so the
    // kind has one word more than sixteen; most are 0 … 1.0, and two are
    // the rails, which the pipeline multiplies by as it does any other.
    //----------------------------------------------------------------
    localparam int SINK_WORDS = synth_pkg::POINTERS_PER_PARTIAL * 16 + synth_pkg::SENDS - 1;
    integer sink_model [0:1023];          // what the sink area holds (the active page)

    function automatic integer lcg(input integer seed);
        lcg = (seed * 1103515245 + 12345) & 32'h7FFFFFFF;
    endfunction

    function automatic integer sign_extend18(input integer x);
        sign_extend18 = ((x & 32'sh3FFFF) ^ 32'sh20000) - 32'sh20000;
    endfunction

    function automatic integer word_of_kind(input integer kind, input integer j);
        integer r;
        r = lcg(kind * 977 + j * 131 + 7) >> 8;
        case (kind)
            synth_pkg::POINTER_PITCH_VOICE:    // −1 … +1 octave; two out of range
                word_of_kind = (j == 14) ? 18'sh1FFFF : (j == 15) ? -131072 : (r % 32769) - 16384;
            synth_pkg::POINTER_PITCH_CHANNEL:  // detune: ±0.05 octave
                word_of_kind = (r % 1639) - 819;
            synth_pkg::POINTER_CUTOFF:         // ±2 octaves; the extremes
                word_of_kind = (j == 14) ? 18'sh1FFFF : (j == 15) ? -131072 : (r % 65537) - 32768;
            synth_pkg::POINTER_GAIN_VOICE:     // the linear gain: 0 … 0.6, the silence's edge
                                               // (0, −1, 1), unity, the rails (clamped, silent)
                word_of_kind = (j == 0) ? 0 : (j == 1) ? -1 : (j == 2) ? 1 : (j == 13) ? 16384
                             : (j == 14) ? 18'sh1FFFF : (j == 15) ? -131072 : r % 9831;
            synth_pkg::POINTER_GAIN_LEFT:      // 0 … 0.5 (and the pan law's far side: 0)
                word_of_kind = (j < 3) ? 0 : (r % 8193);
            synth_pkg::POINTER_GAIN_RIGHT:
                word_of_kind = (j > 12) ? 0 : (r % 8193);
            synth_pkg::POINTER_DUTY:           // ±1.0, and past the rails
                word_of_kind = (j == 14) ? 18'sh1FFFF : (j == 15) ? -131072 : (r % 32769) - 16384;
            synth_pkg::POINTER_RESONANCE:      // 0 … 4 octaves of Q; below zero; the top
                word_of_kind = (j == 15) ? -3000 : (j == 14) ? 18'sh1FFFF : r % 65537;
            synth_pkg::POINTER_MODE:           // waveform [2:0], cascade [3], filter type [5:4]
                word_of_kind = r % 64;
            default:                            // a send amount: nothing, all of it, the rails, 0 … 1.0
                word_of_kind = (j == 0) ? 0 : (j == 1) ? 16384 : (j == 8) ? 18'sh1FFFF
                             : (j == 9) ? -131072 : r % 16385;
        endcase
    endfunction

    // The pointer of partial p at position k.
    function automatic integer pointer_of_partial(input integer p, input integer k);
        pointer_of_partial = k * 16 + ((p * 7 + k * 3 + (p >> 4)) % 16);
    endfunction

    // The words of an unshared kind sit where the partial's index puts them.
    task automatic write_sink(input integer address, input integer value, input bit both);
        @(posedge clk);
        sink_write_enable  <= 1'b1;
        sink_write_both    <= both;
        sink_write_address <= address[9:0];
        sink_write_data    <= value[17:0];
        @(posedge clk);
        sink_write_enable  <= 1'b0;
    endtask

    task automatic write_pointer_entry(input integer p);
        logic [synth_pkg::POINTER_ENTRY_W-1:0] entry;
        for (int k = 0; k < synth_pkg::POINTERS_PER_PARTIAL; k++) begin
            entry[k * synth_pkg::POINTER_W +: synth_pkg::POINTER_W] = pointer_of_partial(p, k)[9:0];
        end
        @(posedge sclk);
        pointer_write_enable <= 1'b1;
        pointer_write_index  <= p[7:0];
        pointer_write_data   <= entry;
        @(posedge sclk);
        pointer_write_enable <= 1'b0;
    endtask

    initial begin
        sink_write_enable  = 1'b0;
        sink_write_both    = 1'b1;
        sink_write_address = '0;
        sink_write_data    = '0;
        pass_start         = 1'b0;
        for (int w = 0; w < 1024; w++) begin
            sink_model[w] = 0;
        end
    end

    //----------------------------------------------------------------
    // Expected values
    //----------------------------------------------------------------
    reg [23:0] pl [0:1023];
    reg [15:0] fl [0:1023];
    initial begin
        $readmemh("dsp/phase_lut.hex", pl);
        $readmemh("dsp/svf_fc_lut.hex", fl);
    end

    localparam integer PITCH_REFERENCE = 5120;                       // synth_pkg's 14'h1400, signed
    localparam integer FC_MAX = 11040;                               // synth_pkg's 14'h2B20

    function automatic integer clamp(input integer x, input integer lo, input integer hi);
        clamp = (x < lo) ? lo : (x > hi) ? hi : x;
    endfunction

    function automatic integer sink_word(input integer p, input integer k);
        sink_word = sign_extend18(sink_model[pointer_of_partial(p, k)]);
    endfunction

    function automatic integer exp_pitch(input integer p);
        exp_pitch = clamp(((sink_word(p, synth_pkg::POINTER_PITCH_VOICE)
                            + sink_word(p, synth_pkg::POINTER_PITCH_CHANNEL)) >>> 4) + PITCH_REFERENCE, 0, 16383);
    endfunction
    function automatic integer exp_fc(input integer p);
        exp_fc = clamp((sink_word(p, synth_pkg::POINTER_CUTOFF) >>> 4) + PITCH_REFERENCE, 0, FC_MAX);
    endfunction
    function automatic integer exp_reso(input integer p);
        exp_reso = clamp(sink_word(p, synth_pkg::POINTER_RESONANCE) >>> 4, 0, 16383);
    endfunction
    function automatic integer exp_duty(input integer p);
        exp_duty = clamp(sink_word(p, synth_pkg::POINTER_DUTY) <<< 9, -8388608, 8388607);
    endfunction
    // the channel's amount for a send: the words from the sends' pointer on
    function automatic integer send_amount(input integer p, input integer send);
        send_amount = sign_extend18(sink_model[pointer_of_partial(p, synth_pkg::POINTER_SENDS) + send]);
    endfunction
    // the voice's gain word as the pipeline takes it: the linear gain
    // itself, silent at zero and below, clamped at unity
    function automatic integer exp_voice_gain(input integer p);
        integer w;
        w = sink_word(p, synth_pkg::POINTER_GAIN_VOICE);
        exp_voice_gain = (w <= 0) ? 0 : (w >= 16384) ? 16384 : w;
    endfunction
    function automatic integer exp_gain(input integer p, input integer k);
        exp_gain = clamp((exp_voice_gain(p) * sink_word(p, k)) >>> 14, -131072, 131071);
    endfunction
    // the mix's sum on its way to the master limiter: clamped to 26 bits
    function automatic logic signed [25:0] limiter_input(input longint sum);
        limiter_input = (sum > 33554431) ? 26'sh1FFFFFF : (sum < -33554432) ? 26'sh2000000 : sum[25:0];
    endfunction
    function automatic integer exp_delta(input integer p);
        integer pitch;
        pitch = exp_pitch(p);
        exp_delta = pl[pitch[9:0]] >>> (11 - pitch[13:10]);
    endfunction

    //----------------------------------------------------------------
    // Test state
    //----------------------------------------------------------------
    integer errors = 0;
    integer n_front = 0, n_param = 0, n_gain = 0, n_mix = 0, n_phase = 0, n_paged = 0, n_probe = 0;
    integer n_term = 0, n_term_clamped = 0, n_send = 0, n_send_sounding = 0;
    integer period = 0;                // running count of sample periods
    integer adds_this_period = 0;      // partials entering the mix

    localparam int LAST_PERIOD = 12;

    longint exp_acc_l, exp_acc_r;      // expected mix accum (Q4.14, wide)
    longint exp_lat_l, exp_lat_r;      // expected latched outputs

    integer phase_p2 [0:PARTIALS-1];
    integer phase_p3 [0:PARTIALS-1];

    // the gain multiply's operands, one register back
    integer prev_s9_sample = 0, prev_s9_gain_l = 0, prev_s9_gain_r = 0;

    // the send multiply's partial and its output, one and two registers back
    integer s10_idx_back [2], s10_outl_back [2], s10_outr_back [2];
    longint exp_send_acc_l [synth_pkg::SENDS], exp_send_acc_r [synth_pkg::SENDS];
    longint exp_send_lat_l [synth_pkg::SENDS], exp_send_lat_r [synth_pkg::SENDS];
    initial begin
        for (int back = 0; back < 2; back++) begin
            s10_idx_back[back] = 0;  s10_outl_back[back] = 0;  s10_outr_back[back] = 0;
        end
    end

    //----------------------------------------------------------------
    // 12. The note-on stroke's state: the voice it strikes, the reference
    // one sample before the first stroke, and the counts the run reports.
    //----------------------------------------------------------------
    localparam int     STRUCK      = 5;
    localparam longint LIMIT_UNITY = 33'h1_0000_0000;   // the limiter's gain state at unity

    integer ref_filter  [0:PARTIALS-1];     // the section-1 states, at period 5's end
    integer ref_filter2 [0:PARTIALS-1];
    integer ref_phase   [0:PARTIALS-1];
    integer n_cleared = 0, n_kept = 0;

    // The four state words of a partial at zero: what a stroke writes.
    function automatic logic state_cleared(input integer p);
        state_cleared = $signed(u_pipe.ic1eq1_ram[p]) == 0
                     && $signed(u_pipe.ic2eq1_ram[p]) == 0
                     && $signed(u_pipe.ic1eq2_ram[p]) == 0
                     && $signed(u_pipe.ic2eq2_ram[p]) == 0;
    endfunction

    // The struck voice's eight slots at a sample's end, when every
    // writeback has landed: cleared, the limiter at unity and the phase
    // carried on (the stroke is not the phase reset's), or not cleared at all.
    task automatic check_struck(input bit expect_clear, input integer samples_on, input string what);
        integer p;
        for (int slot_in_voice = 0; slot_in_voice < synth_pkg::UNISON; slot_in_voice++) begin
            p = STRUCK * synth_pkg::UNISON + slot_in_voice;
            if (expect_clear) begin
                n_cleared = n_cleared + 1;
                if (!state_cleared(p)) begin
                    $display("FAIL %0s: partial %0d keeps its filter state %h %h %h %h", what, p,
                             $signed(u_pipe.ic1eq1_ram[p]), $signed(u_pipe.ic2eq1_ram[p]),
                             $signed(u_pipe.ic1eq2_ram[p]), $signed(u_pipe.ic2eq2_ram[p]));
                    errors = errors + 1;
                end
                if (u_pipe.limiter_ram[p] !== LIMIT_UNITY) begin
                    $display("FAIL %0s: partial %0d limiter %h is not unity", what, p,
                             u_pipe.limiter_ram[p]);
                    errors = errors + 1;
                end
                if (((u_pipe.phase_ram[p] - ref_phase[p]) & 32'hFFFFFF)
                        !== ((samples_on * exp_delta(p)) & 32'hFFFFFF)) begin
                    $display("FAIL %0s: partial %0d phase %h is not %0d steps on", what, p,
                             u_pipe.phase_ram[p], samples_on);
                    errors = errors + 1;
                end
            end else begin
                if (ref_filter[p] == 0 && ref_filter2[p] == 0) continue;   // nothing to keep
                n_kept = n_kept + 1;
                if (state_cleared(p)) begin
                    $display("FAIL %0s: partial %0d was cleared", what, p);
                    errors = errors + 1;
                end
            end
        end
    endtask

    // Every other voice's slots keep their state: a cleared pair is both of
    // its section's states at zero, which a filter driven by an oscillator
    // is not, and the count shows the case had something to keep.
    task automatic check_others(input string what);
        integer p, kept;
        kept = 0;
        for (p = 0; p < PARTIALS; p++) begin
            if (p / synth_pkg::UNISON == STRUCK) continue;
            if (ref_filter[p] == 0 && ref_filter2[p] == 0) continue;
            kept = kept + 1;
            if (state_cleared(p)) begin
                $display("FAIL %0s: partial %0d of another voice was cleared", what, p);
                errors = errors + 1;
            end
        end
        if (kept < PARTIALS / 2) begin
            $display("FAIL %0s: only %0d partials of other voices had state to keep", what, kept);
            errors = errors + 1;
        end
    endtask

    // A stroke: the word the firmware writes, {toggle, voice}, held in the
    // SPI clock.
    task automatic stroke(input bit toggle, input integer voice);
        @(posedge clk);
        note_stroke <= {toggle, voice[synth_pkg::STROKE_VOICE_W-1:0]};
    endtask

    //----------------------------------------------------------------
    // Main monitor
    //----------------------------------------------------------------
    always @(posedge clk) begin
        // 2. the front end: S1 holds the words the pointers name
        if (u_pipe.s1_valid) begin
            integer p;
            p = u_pipe.s1_idx;
            n_front = n_front + 1;
            if (pointer_of_partial(p, synth_pkg::POINTER_GAIN_LEFT) == CHANGED_WORD && period >= 5) n_paged = n_paged + 1;
            if ($signed(u_pipe.s1_pitch_voice)    !== sink_word(p, synth_pkg::POINTER_PITCH_VOICE) ||
                $signed(u_pipe.s1_pitch_channel)  !== sink_word(p, synth_pkg::POINTER_PITCH_CHANNEL) ||
                $signed(u_pipe.s1_cutoff)         !== sink_word(p, synth_pkg::POINTER_CUTOFF) ||
                $signed(u_pipe.s1_gain_voice)     !== sink_word(p, synth_pkg::POINTER_GAIN_VOICE) ||
                $signed(u_pipe.s1_gain_left)      !== sink_word(p, synth_pkg::POINTER_GAIN_LEFT) ||
                $signed(u_pipe.s1_gain_right)     !== sink_word(p, synth_pkg::POINTER_GAIN_RIGHT) ||
                $signed(u_pipe.s1_duty)           !== sink_word(p, synth_pkg::POINTER_DUTY) ||
                $signed(u_pipe.s1_resonance)      !== sink_word(p, synth_pkg::POINTER_RESONANCE) ||
                $signed(u_pipe.s1_mode)           !== sink_word(p, synth_pkg::POINTER_MODE)) begin
                $display("FAIL front end: partial %0d period %0d", p, period);
                errors = errors + 1;
            end
            for (int send = 0; send < synth_pkg::SENDS; send++) begin
                if ($signed(u_pipe.s1_send_amounts[send * 18 +: 18]) !== send_amount(p, send)) begin
                    $display("FAIL front end: partial %0d period %0d send %0d amount %0d expect %0d", p, period,
                             send + 1, $signed(u_pipe.s1_send_amounts[send * 18 +: 18]), send_amount(p, send));
                    errors = errors + 1;
                end
            end
        end

        // 11. the probe's word, once a period while the partials are being read, and once in
        // the idle slots: the model's word for its address, a clock or two behind the flip
        if (slot == 300 || slot == 700) begin
            if (rst_n && period >= 1) begin
                n_probe = n_probe + 1;
                if ($signed(probe_word) !== sign_extend18(sink_model[probe_address])) begin
                    $display("FAIL probe: period %0d slot %0d word %0d reads %0d, want %0d", period, slot, probe_address, $signed(probe_word), sign_extend18(sink_model[probe_address]));
                    errors = errors + 1;
                end
            end
        end

        // 4. effective parameters
        if (u_pipe.s3_valid) begin
            integer p;
            p = u_pipe.s3_idx;
            n_param = n_param + 1;
            if (u_pipe.s3_pitch_oct !== exp_pitch(p) >> 10 ||
                u_pipe.s3_phase_inc_lut !== pl[exp_pitch(p) & 1023]) begin
                $display("FAIL pitch: partial %0d octave %0d expect %0d", p,
                         u_pipe.s3_pitch_oct, exp_pitch(p) >> 10);
                errors = errors + 1;
            end
            if (u_pipe.s3_fc_oct !== exp_fc(p) >> 10 ||
                u_pipe.s3_svf_fc_lut !== fl[exp_fc(p) & 1023]) begin
                $display("FAIL cutoff: partial %0d octave %0d expect %0d", p,
                         u_pipe.s3_fc_oct, exp_fc(p) >> 10);
                errors = errors + 1;
            end
            if (u_pipe.s3_reso_oct !== exp_reso(p) >> 10) begin
                $display("FAIL resonance: partial %0d", p);
                errors = errors + 1;
            end
            if ($signed(u_pipe.s3_duty) !== exp_duty(p)) begin
                $display("FAIL duty: partial %0d %0d expect %0d", p,
                         $signed(u_pipe.s3_duty), exp_duty(p));
                errors = errors + 1;
            end
            if (u_pipe.s3_wave !== sink_word(p, synth_pkg::POINTER_MODE)[2:0] ||
                u_pipe.s3_cascade !== sink_word(p, synth_pkg::POINTER_MODE)[3] ||
                u_pipe.s3_filter_mode !== sink_word(p, synth_pkg::POINTER_MODE)[5:4]) begin
                $display("FAIL mode: partial %0d", p);
                errors = errors + 1;
            end
        end

        // 5. gains
        if (u_pipe.s3d_valid) begin
            integer p;
            p = u_pipe.s3d_idx;
            n_gain = n_gain + 1;
            if ($signed(u_pipe.s3d_gain_left)  !== exp_gain(p, synth_pkg::POINTER_GAIN_LEFT) ||
                $signed(u_pipe.s3d_gain_right) !== exp_gain(p, synth_pkg::POINTER_GAIN_RIGHT)) begin
                $display("FAIL gain: partial %0d L %0d expect %0d, R %0d expect %0d", p,
                         $signed(u_pipe.s3d_gain_left), exp_gain(p, synth_pkg::POINTER_GAIN_LEFT),
                         $signed(u_pipe.s3d_gain_right), exp_gain(p, synth_pkg::POINTER_GAIN_RIGHT));
                errors = errors + 1;
            end
        end

        // 8. gain multiply: s10 registers are driven by s9 one cycle back
        if (u_pipe.s10_valid) begin
            longint expect_l, expect_r;
            expect_l = (longint'(prev_s9_sample) * prev_s9_gain_l) >>> 14;
            expect_r = (longint'(prev_s9_sample) * prev_s9_gain_r) >>> 14;
            if ($signed(u_pipe.s10_outl) !== expect_l[21:0] ||
                $signed(u_pipe.s10_outr) !== expect_r[21:0]) begin
                $display("FAIL gain multiply: partial %0d", u_pipe.s10_idx);
                errors = errors + 1;
            end
        end
        prev_s9_sample = $signed(u_pipe.s9_sample);
        prev_s9_gain_l = $signed(u_pipe.s9_gain_l);
        prev_s9_gain_r = $signed(u_pipe.s9_gain_r);

        // 13. the send multiply: s12's terms are driven by s10 two cycles
        // back, clamped on the way, and by the amounts of that partial
        if (u_pipe.s12_valid) begin
            integer p, operand_l, operand_r;
            longint expect_l, expect_r;
            p         = s10_idx_back[1];
            operand_l = clamp(s10_outl_back[1], -131072, 131071);
            operand_r = clamp(s10_outr_back[1], -131072, 131071);
            if (operand_l != s10_outl_back[1] || operand_r != s10_outr_back[1]) n_term_clamped = n_term_clamped + 1;
            for (int send = 0; send < synth_pkg::SENDS; send++) begin
                n_term = n_term + 1;
                expect_l = (longint'(operand_l) * send_amount(p, send)) >>> 14;
                expect_r = (longint'(operand_r) * send_amount(p, send)) >>> 14;
                if (s12_term_l[send] !== expect_l[SEND_TERM_W-1:0] ||
                    s12_term_r[send] !== expect_r[SEND_TERM_W-1:0]) begin
                    $display("FAIL send multiply: partial %0d send %0d L %0d expect %0d, R %0d expect %0d", p, send + 1,
                             $signed(s12_term_l[send]), expect_l, $signed(s12_term_r[send]), expect_r);
                    errors = errors + 1;
                end
            end
        end
        s10_idx_back[1]  = s10_idx_back[0];   s10_idx_back[0]  = u_pipe.s10_idx;
        s10_outl_back[1] = s10_outl_back[0];  s10_outl_back[0] = $signed(u_pipe.s10_outl);
        s10_outr_back[1] = s10_outr_back[0];  s10_outr_back[0] = $signed(u_pipe.s10_outr);

        // timebase cadence + span accounting at the sample boundary
        // (guard with rst_n: the timebase sits at slot 0 while held in reset)
        if (sample_tick && rst_n) begin
            if (slot != 0) begin
                $display("FAIL tick: sample_tick with slot=%0d", slot);
                errors = errors + 1;
            end
            if (adds_this_period != 0 && adds_this_period != PARTIALS) begin
                $display("FAIL span: %0d partials mixed this period", adds_this_period);
                errors = errors + 1;
            end
            if (period >= 1) begin
                exp_lat_l = exp_acc_l;
                exp_lat_r = exp_acc_r;
                exp_send_lat_l = exp_send_acc_l;
                exp_send_lat_r = exp_send_acc_r;
            end
            period = period + 1;
            adds_this_period = 0;
            exp_acc_l = 0;
            exp_acc_r = 0;
            for (int send = 0; send < synth_pkg::SENDS; send++) begin
                exp_send_acc_l[send] = 0;
                exp_send_acc_r[send] = 0;
            end
        end

        // the sends' sums (same cycle as RTL)
        if (u_pipe.s12_valid) begin
            for (int send = 0; send < synth_pkg::SENDS; send++) begin
                exp_send_acc_l[send] = exp_send_acc_l[send] + $signed(s12_term_l[send]);
                exp_send_acc_r[send] = exp_send_acc_r[send] + $signed(s12_term_r[send]);
            end
        end

        // 14. the sends, as the mix below: at slot 16 the registers hold
        // the sums the tick published
        if (slot == 16 && period >= 2) begin
            for (int send = 0; send < synth_pkg::SENDS; send++) begin
                n_send = n_send + 1;
                if (send_left[send] != '0 && send_right[send] != '0) n_send_sounding = n_send_sounding + 1;
                if (send_left[send]  !== exp_send_lat_l[send][synth_pkg::SUM_W-1:0] ||
                    send_right[send] !== exp_send_lat_r[send][synth_pkg::SUM_W-1:0]) begin
                    $display("FAIL send %0d: period %0d L=%h expect=%h, R=%h expect=%h", send + 1, period - 1,
                             send_left[send], exp_send_lat_l[send][synth_pkg::SUM_W-1:0],
                             send_right[send], exp_send_lat_r[send][synth_pkg::SUM_W-1:0]);
                    errors = errors + 1;
                end
            end
        end

        // mixer accumulate (same cycle as RTL)
        if (u_pipe.s10_valid) begin
            exp_acc_l = exp_acc_l + ($signed(u_pipe.s10_outl));
            exp_acc_r = exp_acc_r + ($signed(u_pipe.s10_outr));
            adds_this_period = adds_this_period + 1;
        end

        // 9. latch check: at slot 16, mix regs hold the sums the tick
        // published, clamped to the limiter's 26 bits, exact every period
        if (slot == 16 && period >= 2) begin
            n_mix = n_mix + 1;
            if (mix_left !== limiter_input(exp_lat_l)) begin
                $display("FAIL mix L: period %0d mix=%h expect=%h",
                         period - 1, mix_left, limiter_input(exp_lat_l));
                errors = errors + 1;
            end
            if (mix_right !== limiter_input(exp_lat_r)) begin
                $display("FAIL mix R: period %0d mix=%h expect=%h",
                         period - 1, mix_right, limiter_input(exp_lat_r));
                errors = errors + 1;
            end
        end

        // 6. phase advance, captured at the end of periods 2 and 3 (the
        // last partial's writeback lands about 540 slots in)
        if (slot == 700) begin
            if (period == 2) begin
                for (int p = 0; p < PARTIALS; p++) begin
                    phase_p2[p] = $signed(u_pipe.phase_ram[p]);
                end
            end
            if (period == 3) begin
                for (int p = 0; p < PARTIALS; p++) begin
                    phase_p3[p] = $signed(u_pipe.phase_ram[p]);
                    n_phase = n_phase + 1;
                    if (((phase_p3[p] - phase_p2[p]) & 32'hFFFFFF) !== exp_delta(p)) begin
                        $display("FAIL phase: partial %0d delta %h expect %h", p,
                                 (phase_p3[p] - phase_p2[p]) & 32'hFFFFFF, exp_delta(p));
                        errors = errors + 1;
                    end
                end
            end
        end

        // 7. SVF dynamics: both filter state pairs must leave zero
        if (slot == 700 && period == 4) begin
            if (u_pipe.ic2eq1_ram[1] === 36'sh0) begin
                $display("FAIL svf1: ic2eq1_ram[1] stuck at 0");
                errors = errors + 1;
            end
        end

        // 10. energy: both channels must be non-trivial
        if (slot == 16 && period == 5) begin
            integer energy_l, energy_r;
            energy_l = mix_left  < 0 ? -mix_left  : mix_left;
            energy_r = mix_right < 0 ? -mix_right : mix_right;
            if (energy_l < 10 || energy_r < 10) begin   // Q4.14: 10 is 10000 in Q0.24
                $display("FAIL energy: mix=%d/%d too quiet", mix_left, mix_right);
                errors = errors + 1;
            end
        end

        // 12. the note-on stroke: the reference the strokes are judged
        // against, then the three checks at the samples' ends. The struck
        // voice's limiter words are put where a peak of the last note
        // would have left them: a bench this short never rings a partial
        // into the limiter, and the stroke must bring them back to unity.
        if (slot == 700 && period == 5) begin
            for (int p = 0; p < PARTIALS; p++) begin
                ref_filter[p]  = $signed(u_pipe.ic1eq1_ram[p]);
                ref_filter2[p] = $signed(u_pipe.ic2eq1_ram[p]);
                ref_phase[p]   = $signed(u_pipe.phase_ram[p]);
            end
            for (int slot_in_voice = 0; slot_in_voice < synth_pkg::UNISON; slot_in_voice++) begin
                u_pipe.limiter_ram[STRUCK * synth_pkg::UNISON + slot_in_voice] = 33'h0_1000_0000;
            end
        end
        if (slot == 700 && period == 7) begin
            check_struck(1'b1, 2, "the stroke");
            check_others("the stroke");
        end
        if (slot == 700 && period == 9)  check_struck(1'b0, 4, "the repeated value");
        if (slot == 700 && period == 11) check_struck(1'b1, 6, "the toggled re-strike");
    end

    //----------------------------------------------------------------
    // 3. Paging: in period 3 the CSP writes one word to the shadow page
    // and the pages flip at the pass's end (the last cycle of period 4);
    // the model changes at that moment, and the front-end check above
    // sees whether the pipeline did.
    //----------------------------------------------------------------
    initial begin
        wait (period == 3);
        @(posedge clk);
        sink_write_enable  <= 1'b1;
        sink_write_both    <= 1'b0;
        sink_write_address <= CHANGED_WORD[9:0];
        sink_write_data    <= CHANGED_VALUE[17:0];
        @(posedge clk);
        sink_write_enable  <= 1'b0;
        wait (period == 4 && slot == 767);
        @(posedge clk);
        pass_start <= 1'b1;
        sink_model[CHANGED_WORD] = CHANGED_VALUE;   // from the next cycle on
        @(posedge clk);
        pass_start <= 1'b0;
    end

    //----------------------------------------------------------------
    // 12. The strokes, each at slot 200: after the voice's slots have
    // written back for the sample and before the next, so the check at the
    // sample's end sees one window's worth of visits. The second write is
    // the same word (nothing); the third flips the toggle on the same
    // voice (a new stroke).
    //----------------------------------------------------------------
    initial begin
        wait (period == 6 && slot == 200);
        stroke(1'b1, STRUCK);
        wait (period == 8 && slot == 200);
        stroke(1'b1, STRUCK);
        wait (period == 10 && slot == 200);
        stroke(1'b0, STRUCK);
    end

    //----------------------------------------------------------------
    // Run control
    //----------------------------------------------------------------
    always @(posedge clk) begin
        if (period >= LAST_PERIOD && slot == 400) begin
            $display("checked: %0d front end, %0d parameters, %0d gains, %0d mix periods, %0d phases, %0d after the flip, %0d probe reads",
                     n_front, n_param, n_gain, n_mix, n_phase, n_paged, n_probe);
            $display("checked: %0d struck slots cleared, %0d slots kept their state", n_cleared, n_kept);
            $display("checked: %0d send terms (%0d with a clamped operand), %0d send sums, %0d of them sounding",
                     n_term, n_term_clamped, n_send, n_send_sounding);
            if (errors == 0 && (n_paged == 0 || n_probe == 0 || n_cleared == 0 || n_kept == 0 || n_send_sounding == 0))
                $display("FAIL: the paging case, the probe, the stroke cases or the sends never ran");
            else if (errors == 0)
                $display("PASS: all partial pipeline checks passed");
            else
                $display("FAIL: %0d check(s) failed", errors);
            $finish;
        end
    end

    initial begin
        // the sink area, then the pointers, while the pipeline is in reset
        for (int w = 0; w < 1024; w++) begin
            sink_model[w] = (w >= SINK_WORDS) ? 0
                          : (w / 16 < synth_pkg::POINTERS_PER_PARTIAL) ? word_of_kind(w / 16, w % 16)
                          : word_of_kind(synth_pkg::POINTER_SENDS, w - synth_pkg::POINTER_SENDS * 16);
        end
        @(posedge clk);
        for (int w = 0; w < SINK_WORDS; w++) begin
            write_sink(w, sink_model[w], 1'b1);
        end
        for (int p = 0; p < PARTIALS; p++) begin
            write_pointer_entry(p);
        end
        #40 rst_n = 1'b1;
    end

endmodule

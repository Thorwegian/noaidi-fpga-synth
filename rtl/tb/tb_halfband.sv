//------------------------------------------------------------------------
// tb_halfband.sv — the resampler does what the table says, down and up
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The resampler is driven as the top drives it: a sample_tick every 768
// clocks, a sample_tick48 on every other one, six words to come down and
// two to go up, and its outputs read at the end of each 96 kHz sample, as a
// transmitter that takes them after the tick reads them. The bench keeps
// what it drove and computes every output from the table with the
// hardware's rounding:
//
//   1. noise on all eight words: every output of every word equals the
//      table's sum of that word, a 48 kHz sample late, and the six that
//      come down hold through the frame;
//   2. full scale, positive on one word and negative on the next: the
//      outputs saturate where the table's gain exceeds one, and do not wrap;
//   3. on the way down a 1.5 kHz sine passes within 0.02 dB, and a 30 kHz
//      sine, which would fold onto 18 kHz, comes out at least 75 dB down;
//   4. on the way up a 1.5 kHz sine and a 20 kHz sine pass within 0.02 dB,
//      and the 20 kHz sine's image at 28 kHz is at least 75 dB under it;
//   5. through all of it no row of the histories' block is read in the
//      clock it is written.
//------------------------------------------------------------------------
`timescale 1ns/1ps
`default_nettype none
module tb_halfband;
    localparam int CLOCKS_PER_SAMPLE = 768;
    localparam int DOWN       = 6;
    localparam int UP         = 2;
    localparam int WORD_W     = 32;
    localparam int TAPS       = 63;
    localparam int DOWN_SHIFT = 17;                              // the taps are Q1.17
    localparam int UP_SHIFT   = 16;                              // and the way up is twice the sum
    localparam int SAMPLES    = 8192;                            // the longest run the bench keeps
    localparam int SETTLE     = 160;                             // samples until every history is the run's own
    localparam longint WORD_MAX = (64'sd1 <<< (WORD_W - 1)) - 1;
    localparam longint WORD_MIN = -(64'sd1 <<< (WORD_W - 1));
    localparam longint AMPLITUDE = 64'sd1 <<< 29;                // the tones, −12 dBFS
    localparam int TONE = 3840;                                  // 96 kHz samples: whole periods of every tone here, at both rates

    logic clk = 1'b0;
    always #6.78 clk = ~clk;
    logic rst_n = 1'b0;
    logic sample_tick = 1'b0, sample_tick48 = 1'b0;
    logic signed [DOWN-1:0][WORD_W-1:0] down_in = '0, down_out;
    logic signed [UP-1:0][WORD_W-1:0]   up_in = '0, up_out;

    halfband_resampler #(.DOWN (DOWN), .UP (UP), .WORD_W (WORD_W), .CLOCKS_PER_SAMPLE (CLOCKS_PER_SAMPLE)) dut (
        .clk, .rst_n, .sample_tick, .sample_tick48, .down_in, .down_out, .up_in, .up_out);

    logic [17:0] table_q [64];
    initial $readmemh("dsp/halfband_lut.hex", table_q);
    function automatic longint tap(input int k);
        return longint'($signed(table_q[k]));
    endfunction
    function automatic longint hardware_round(input longint sum, input int shift);   // (s + half) >>> shift, saturated
        longint shifted;
        shifted = (sum + (64'sd1 <<< (shift - 1))) >>> shift;
        if (shifted > WORD_MAX) return WORD_MAX;
        if (shifted < WORD_MIN) return WORD_MIN;
        return shifted;
    endfunction

    // ---- the drive: a row a 96 kHz sample of what went in and of what was held through it ----
    longint down_driven [DOWN][SAMPLES], down_held [DOWN][SAMPLES];
    longint up_driven [UP][SAMPLES / 2];                         // a row a 48 kHz sample
    longint up_held [UP][SAMPLES];
    longint next_down [DOWN], next_up [UP];
    int sample_count = 0;

    task automatic sample();
        for (int word = 0; word < DOWN; word++) begin
            down_in[word] = WORD_W'(next_down[word]);
            down_driven[word][sample_count] = next_down[word];
        end
        sample_tick   = 1'b1;
        sample_tick48 = (sample_count % 2) == 0;
        if (sample_tick48) begin
            for (int word = 0; word < UP; word++) begin
                up_in[word] = WORD_W'(next_up[word]);
                up_driven[word][sample_count / 2] = next_up[word];
            end
        end
        @(posedge clk);
        sample_tick = 1'b0; sample_tick48 = 1'b0;
        repeat (CLOCKS_PER_SAMPLE - 2) @(posedge clk);
        for (int word = 0; word < DOWN; word++) down_held[word][sample_count] = longint'($signed(down_out[word]));
        for (int word = 0; word < UP; word++)   up_held[word][sample_count]   = longint'($signed(up_out[word]));
        @(posedge clk);
        sample_count++;
    endtask

    // ---- the table's outputs, from what was driven ----
    function automatic longint driven_down(input int word, input int n);
        return n < 0 ? 0 : down_driven[word][n];
    endfunction
    function automatic longint driven_up(input int word, input int m);
        return m < 0 ? 0 : up_driven[word][m];
    endfunction
    // the frame that starts at the even sample n holds the sum whose newest sample is n − 2
    function automatic longint down_expected(input int word, input int n);
        longint sum = 0;
        for (int k = 0; k < TAPS; k++) sum += tap(k) * driven_down(word, n - 2 - k);
        return hardware_round(sum, DOWN_SHIFT);
    endfunction
    // an odd sample n holds y[2m] of the 48 kHz sample m that began the sample before it, and
    // the even sample after it that m's y[2m+1]
    function automatic longint up_expected(input int word, input int n);
        longint sum = 0;
        int phase = (n % 2) == 0 ? 1 : 0;
        int m = (n - 1 - phase) / 2;
        for (int k = phase; k < TAPS; k += 2) sum += tap(k) * driven_up(word, m - (k - phase) / 2);
        return hardware_round(sum, UP_SHIFT);
    endfunction

    int errors = 0;
    real pi = 3.14159265358979;

    // every output from SETTLE on against the table's
    task automatic compare(input string what);
        int errors_at_start = errors;
        longint expected;
        for (int n = SETTLE; n < sample_count; n++) begin
            for (int word = 0; word < DOWN; word++) begin
                expected = down_expected(word, n - (n % 2));         // the odd sample is in the even one's frame
                if (down_held[word][n] != expected) begin
                    if (errors - errors_at_start < 8) $display("FAIL %s: down word %0d at sample %0d is %0d, want %0d", what, word, n, down_held[word][n], expected);
                    errors++;
                end
            end
            for (int word = 0; word < UP; word++) begin
                expected = up_expected(word, n);
                if (up_held[word][n] != expected) begin
                    if (errors - errors_at_start < 8) $display("FAIL %s: up word %0d at sample %0d is %0d, want %0d", what, word, n, up_held[word][n], expected);
                    errors++;
                end
            end
        end
        $display("%s: %s, %0d samples of %0d words down and %0d up against the table", errors == errors_at_start ? "pass" : "FAIL", what, sample_count - SETTLE, DOWN, UP);
    endtask

    // the level of one frequency in `count` of a held word's samples from SETTLE, every `stride`th, by correlation
    function automatic real level(input bit up, input int word, input real hz, input real rate, input int count, input int stride);
        real re = 0.0, im = 0.0, value;
        for (int i = 0; i < count; i++) begin
            value = up ? real'(up_held[word][SETTLE + i * stride]) : real'(down_held[word][SETTLE + i * stride]);
            re += value * $cos(2.0 * pi * hz * i / rate);
            im += value * $sin(2.0 * pi * hz * i / rate);
        end
        return 2.0 * $sqrt(re * re + im * im) / real'(count);
    endfunction

    task automatic in_range(input string what, input real db, input real low, input real high);
        if (db < low || db > high) begin
            $display("FAIL %s: %.3f dB (%.2f to %.2f)", what, db, low, high); errors++;
        end else $display("pass: %s: %.3f dB", what, db);
    endtask

    logic [63:0] noise = 64'h2545F4914F6CDD1D;
    function automatic longint random_word();
        noise ^= noise << 13; noise ^= noise >> 7; noise ^= noise << 17;   // xorshift64
        return longint'($signed(noise[WORD_W-1:0]));
    endfunction
    function automatic longint sine(input real hz, input real rate, input int n);
        return longint'($floor(real'(AMPLITUDE) * $sin(2.0 * pi * hz * n / rate) + 0.5));
    endfunction

    real passed, stopped, image;

    initial begin
        repeat (4) @(posedge clk);
        rst_n = 1'b1;

        // 1. noise on every word
        sample_count = 0;
        for (int n = 0; n < 1200; n++) begin
            for (int word = 0; word < DOWN; word++) next_down[word] = random_word();
            for (int word = 0; word < UP; word++)   next_up[word]   = random_word();
            sample();
        end
        compare("noise on every word");

        // 2. full scale, the sign alternating from word to word
        sample_count = 0;
        for (int n = 0; n < 2 * SETTLE; n++) begin
            for (int word = 0; word < DOWN; word++) next_down[word] = (word % 2) == 0 ? WORD_MAX : WORD_MIN;
            for (int word = 0; word < UP; word++)   next_up[word]   = (word % 2) == 0 ? WORD_MAX : WORD_MIN;
            sample();
        end
        compare("full scale");
        if (down_held[0][sample_count - 1] != WORD_MAX || down_held[1][sample_count - 1] != WORD_MIN
            || up_held[0][sample_count - 1] != WORD_MAX || up_held[1][sample_count - 1] != WORD_MIN) begin
            $display("FAIL full scale does not saturate: down %0d and %0d, up %0d and %0d",
                     down_held[0][sample_count - 1], down_held[1][sample_count - 1], up_held[0][sample_count - 1], up_held[1][sample_count - 1]);
            errors++;
        end else $display("pass: full scale saturates, down and up, at both signs");

        // 3 and 4. the tones: 1.5 kHz and 30 kHz on the way down, 1.5 kHz and 20 kHz on the way up
        sample_count = 0;
        for (int n = 0; n < SETTLE + TONE; n++) begin
            for (int word = 0; word < DOWN; word++) next_down[word] = 0;
            next_down[0] = sine(1500.0, 96000.0, n);
            next_down[1] = sine(30000.0, 96000.0, n);
            next_up[0]   = sine(1500.0, 48000.0, n / 2);
            next_up[1]   = sine(20000.0, 48000.0, n / 2);
            sample();
        end
        compare("the tones");
        passed  = level(1'b0, 0, 1500.0, 48000.0, TONE / 2, 2);
        in_range("1.5 kHz on the way down", 20.0 * $log10(passed / real'(AMPLITUDE)), -0.02, 0.02);
        stopped = level(1'b0, 1, 18000.0, 48000.0, TONE / 2, 2);
        in_range("30 kHz on the way down, where it would fold to 18 kHz", 20.0 * $log10(stopped / real'(AMPLITUDE) + 1e-12), -400.0, -75.0);
        passed  = level(1'b1, 0, 1500.0, 96000.0, TONE, 1);
        in_range("1.5 kHz on the way up", 20.0 * $log10(passed / real'(AMPLITUDE)), -0.02, 0.02);
        passed  = level(1'b1, 1, 20000.0, 96000.0, TONE, 1);
        image   = level(1'b1, 1, 28000.0, 96000.0, TONE, 1);
        in_range("20 kHz on the way up", 20.0 * $log10(passed / real'(AMPLITUDE)), -0.02, 0.02);
        in_range("its image at 28 kHz, against it", 20.0 * $log10(image / passed + 1e-12), -400.0, -75.0);

        if (dut.row_rule_violations != 0) begin
            $display("FAIL row rule: the histories' block counted %0d read-while-written rows", dut.row_rule_violations);
            errors++;
        end else $display("pass: no row of the histories' block read in the clock it is written");

        if (errors == 0) $display("PASS: all half-band checks passed");
        else $display("FAILURE: %0d half-band check(s) failed", errors);
        $finish;
    end
endmodule
`default_nettype wire

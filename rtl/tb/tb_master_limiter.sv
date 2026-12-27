// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//------------------------------------------------------------------------
// tb_master_limiter.sv -- bench for master_limiter.sv, the post-mix
// block: the Q12.24 stereo sum in at the tick, the limited and clipped
// Q0.24 pair out. The tick here is every 16 clocks (the walk needs 15;
// the chip's 768 are not needed to prove it).
//
// Checks, every sample: the pair is exactly sat24(round(in x second /
// 2^24)) for the second state the block held at the tick, published after
// the sixth clock and before the twelfth; the walk finished before the
// next tick; the two states are the ones the header's equations give,
// stepped here in plain arithmetic; the published gain is the second
// state's top 19 bits.
// On the stimulus: silence is zeros at unity; a step 16 dB over lands
// within 1 dB of the threshold in some 69 samples, lets its first samples
// through to the clip (some 32) and then settles the output on the
// threshold, the gain never under where it settles and with no ripple;
// the stereo link gates both channels on the louder one; the release is
// two poles toward unity (flat at first, 2/e of the deficit left after a
// time constant) and reaches unity exactly.
//------------------------------------------------------------------------
`timescale 1ns / 1ps
`default_nettype none
module tb_master_limiter;
    localparam logic signed [35:0] OVER  = 36'sd26000 <<< 10;   // 6.35 x the threshold
    localparam logic signed [35:0] UNDER = 36'sd1000 <<< 10;
    localparam longint RAIL      = 8388607;
    localparam longint UNITY     = 16777216;
    localparam longint THRESHOLD = 4096;                         // Q12.14's counts
    localparam longint ON_THRESHOLD = 4194304;                   // the threshold as an output word
    localparam int ATTACK_SH = 16, RELEASE_SH = 14, SECOND_ATTACK_SH = 4, SECOND_RELEASE_SH = 14;

    logic clk = 0, rst_n = 1;
    initial rst_n = 0;  // a real falling edge, so the async resets act before the first clock
    always #5 clk = ~clk;
    logic [3:0] phase = '0;
    always @(posedge clk) if (rst_n) phase <= phase + 1'b1;
    wire tick = rst_n && phase == 4'd0;

    logic signed [35:0] in_left = '0, in_right = '0;     // held for the sample, as the pipeline holds them
    logic signed [35:0] next_left = '0, next_right = '0; // what the next sample carries
    logic signed [23:0] out_left, out_right;
    logic        [18:0] gain_out;

    master_limiter #(
        .ATTACK_SH(ATTACK_SH), .RELEASE_SH(RELEASE_SH),
        .SECOND_ATTACK_SH(SECOND_ATTACK_SH), .SECOND_RELEASE_SH(SECOND_RELEASE_SH)
    ) dut (
        .clk(clk), .rst_n(rst_n), .sample_tick(tick),
        .in_left(in_left), .in_right(in_right),
        .out_left(out_left), .out_right(out_right), .gain_out(gain_out)
    );

    function automatic longint sat24(input longint x);
        if (x > RAIL)       return RAIL;
        if (x < -RAIL - 1)  return -RAIL - 1;
        return x;
    endfunction
    function automatic longint expected(input longint in, input longint gain);
        expected = sat24((in * gain + (UNITY >>> 1)) >>> 24);
    endfunction
    function automatic longint magnitude(input longint x);
        magnitude = x < 0 ? -x : x;
    endfunction
    function automatic real db(input real ratio);
        db = 20.0 * $log10(ratio);
    endfunction

    // The model: at the tick the sample's inputs land (as the pipeline's
    // registers do) and the gain the block will apply is the second state
    // it holds.
    longint exp_l, exp_r, prev_l, prev_r;
    integer errors = 0, samples = 0, clipped = 0, printed = 0;
    always @(posedge clk) if (tick) begin
        in_left  <= next_left;
        in_right <= next_right;
        prev_l   <= exp_l;
        prev_r   <= exp_r;
        exp_l    <= expected(longint'(next_left),  longint'(dut.second));
        exp_r    <= expected(longint'(next_right), longint'(dut.second));
        samples  <= samples + 1;
    end

    // The two states as the header's equations give them, a sample at a
    // time: what the block's walk must arrive at.
    longint ref_first = UNITY, ref_second = UNITY;
    task automatic step_states();
        longint heard_l, heard_r, level, err, cut;
        heard_l = (longint'(in_left)  * ref_first) >>> 34;
        heard_r = (longint'(in_right) * ref_first) >>> 34;
        level   = magnitude(heard_l) > magnitude(heard_r) ? magnitude(heard_l) : magnitude(heard_r);
        if (level > THRESHOLD) begin
            err = level - THRESHOLD > 131071 ? 131071 : level - THRESHOLD;
            cut = (ref_first * err) >>> ATTACK_SH;
            ref_first = ref_first - (cut > (ref_first >>> 1) ? (ref_first >>> 1) : cut);
        end else begin
            ref_first = ref_first + ((UNITY - ref_first + (1 << RELEASE_SH) - 1) >>> RELEASE_SH);
        end
        if (ref_first < ref_second) begin
            ref_second = ref_second - ((ref_second - ref_first + (1 << SECOND_ATTACK_SH) - 1) >>> SECOND_ATTACK_SH);
        end else begin
            ref_second = ref_second + ((ref_first - ref_second + (1 << SECOND_RELEASE_SH) - 1) >>> SECOND_RELEASE_SH);
        end
    endtask

    // every sample, at the phases that tell
    always @(posedge clk) if (rst_n && samples > 1) begin
        if (phase == 4'd6 && (out_left !== prev_l[23:0] || out_right !== prev_r[23:0])) begin
            $display("FAIL sample %0d: the pair changed before the seventh clock after the tick", samples);
            errors = errors + 1;
        end
        if (phase == 4'd12) begin
            if (out_left !== exp_l[23:0] || out_right !== exp_r[23:0]) begin
                $display("FAIL sample %0d: out %0d/%0d, expected %0d/%0d (in %0d/%0d second %0h)",
                         samples, out_left, out_right, exp_l, exp_r, in_left, in_right, dut.second);
                errors = errors + 1;
            end
            if (out_left == RAIL || out_left == -RAIL - 1 || out_right == RAIL || out_right == -RAIL - 1)
                clipped = clipped + 1;
            if (printed > 0) begin
                $display("  sample %0d: |out| %0d (%0.2f dBFS), gain %0.4f (%0.1f dB)",
                         printed, out_left < 0 ? -out_left : out_left,
                         db($itor(out_left < 0 ? -out_left : out_left) / 8388608.0),
                         $itor(gain_out) / 262144.0, db($itor(gain_out) / 262144.0));
                printed = printed + 1;
                if (printed > 12) printed = 0;
            end
        end
        if (phase == 4'd15) begin
            if (dut.step != dut.REST) begin
                $display("FAIL sample %0d: the walk has not finished by the next tick (step %0d)", samples, dut.step);
                errors = errors + 1;
            end
            if (longint'(dut.first) != ref_first || longint'(dut.second) != ref_second) begin
                $display("FAIL sample %0d: the states are %0h and %0h, the equations give %0h and %0h",
                         samples, dut.first, dut.second, ref_first, ref_second);
                errors = errors + 1;
            end
            if (gain_out !== dut.second[24:6]) begin
                $display("FAIL sample %0d: the published gain %0h is not the second state's top bits (%0h)", samples, gain_out, dut.second);
                errors = errors + 1;
            end
        end
    end
    // The reference steps from the first sample on, the checks from the second.
    always @(posedge clk) if (rst_n && samples > 0 && phase == 4'd13) step_states();

    task automatic run(input integer n);
        repeat (n) @(posedge clk iff tick);
    endtask

    real g0, g, lo, hi, settled;
    integer n;
    initial begin
        repeat (3) @(posedge clk); rst_n = 1;
        @(posedge clk iff tick);

        // 1) silence
        next_left = 0; next_right = 0;
        run(20);
        @(posedge clk iff phase == 4'd13);
        if (out_left !== 0 || out_right !== 0 || gain_out !== 19'h40000) begin
            $display("FAIL: silence is not zeros at unity (out %0d/%0d gain %0h)", out_left, out_right, gain_out);
            errors = errors + 1;
        end else $display("pass: silence is zeros at unity");

        // 2) the step: +OVER left, -OVER right. The first samples reach the
        //    clip; the loop then settles the output on the threshold, and
        //    the gain the sound is given never goes under where it settles.
        $display("the envelope on a step of %0d (%0.1f dB over the threshold):", OVER >>> 10, db($itor(OVER >>> 10) / 4096.0));
        clipped = 0; printed = 1;
        next_left = OVER; next_right = -OVER;
        n = 0; lo = 1.0;
        do begin
            run(1);
            @(posedge clk iff phase == 4'd13);
            n = n + 1;
        end while (out_left > ON_THRESHOLD * 1.122 && n < 1000);
        $display("attack: %0d samples to within 1 dB of the threshold", n);
        if (n < 50 || n > 90) begin
            $display("FAIL: the attack's time is off");
            errors = errors + 1;
        end else $display("pass: the attack lands in its time");
        for (n = n; n < 1500; n = n + 1) begin
            run(1);
            @(posedge clk iff phase == 4'd13);
            g = $itor(dut.second) / 16777216.0;
            if (g < lo) lo = g;
        end
        $display("clipped samples at the step: %0d", clipped);
        if (clipped < 20 || clipped > 45) begin
            $display("FAIL: the clipped run is off");
            errors = errors + 1;
        end else $display("pass: the first samples of the step clip, then the loop holds");
        settled = $itor(dut.second) / 16777216.0;
        $display("settled: |out| %0d (threshold is %0d, %0.3f dB), gain %0.4f (%0.1f dB), its lowest on the way %0.4f",
                 out_left, ON_THRESHOLD, db($itor(out_left) / $itor(ON_THRESHOLD)), settled, db(settled), lo);
        if (out_left < ON_THRESHOLD || out_left > 24'sd4290000) begin
            $display("FAIL: the output did not settle on the threshold (0 to +0.2 dB)");
            errors = errors + 1;
        end else $display("pass: the output settles on the threshold");
        if (db(settled / lo) > 0.01) begin
            $display("FAIL: the gain went %0.3f dB under where it settles", db(settled / lo));
            errors = errors + 1;
        end else $display("pass: the gain does not go under where it settles");

        // 3) no ripple: the second state's swing over 500 settled samples
        lo = 1.0; hi = 0.0;
        for (n = 0; n < 500; n = n + 1) begin
            @(posedge clk iff phase == 4'd13);
            g = $itor(dut.second) / 16777216.0;
            if (g < lo) lo = g;
            if (g > hi) hi = g;
        end
        $display("ripple: %0.4f dB over 500 samples", db(hi / lo));
        if (db(hi / lo) > 0.02) begin
            $display("FAIL: the gain ripples");
            errors = errors + 1;
        end else $display("pass: no ripple once settled");

        // 4) the stereo link: the louder channel gates both. 2000 samples:
        //    with the loud channel ignored the release would lift the
        //    gain well clear of where it stands in that time, and the
        //    loud channel's output would leave the threshold band.
        g0 = $itor(gain_out);
        next_left = UNDER; next_right = -OVER;
        run(2000);
        @(posedge clk iff phase == 4'd13);
        if (-out_right < ON_THRESHOLD || -out_right > 24'sd4290000
            || $itor(gain_out) > g0 * 1.03 || $itor(gain_out) < g0 / 1.03) begin
            $display("FAIL: with the right channel loud, |out_right| %0d, gain %0h (was %0.0f)", -out_right, gain_out, g0);
            errors = errors + 1;
        end else $display("pass: the right channel alone holds the gain (%0.1f dB) and sits on the threshold", db($itor(gain_out) / 262144.0));
        next_left = OVER; next_right = UNDER;
        run(2000);
        @(posedge clk iff phase == 4'd13);
        if (out_left < ON_THRESHOLD || out_left > 24'sd4290000
            || $itor(gain_out) > g0 * 1.03 || $itor(gain_out) < g0 / 1.03) begin
            $display("FAIL: with the left channel loud, out_left %0d, gain %0h (was %0.0f)", out_left, gain_out, g0);
            errors = errors + 1;
        end else $display("pass: the left channel alone holds the gain (%0.1f dB) and sits on the threshold", db($itor(gain_out) / 262144.0));

        // 5) the release: two poles toward unity. A sixteenth of a time
        //    constant in, the gain has hardly moved, (1 + 1/16) e^(-1/16)
        //    = 0.998 of the deficit left; a time constant in, 2/e = 0.736;
        //    then unity exactly.
        next_left = UNDER; next_right = -UNDER;
        @(posedge clk iff phase == 4'd13);
        g0 = 1.0 - $itor(dut.second) / 16777216.0;
        run(1 << (SECOND_RELEASE_SH - 4));
        @(posedge clk iff phase == 4'd13);
        g = (1.0 - $itor(dut.second) / 16777216.0) / g0;
        $display("release: deficit after a sixteenth of a time constant %0.4f of the start (0.998)", g);
        if (g < 0.99) begin
            $display("FAIL: the release does not start flat");
            errors = errors + 1;
        end else $display("pass: the release starts flat");
        run((1 << SECOND_RELEASE_SH) - (1 << (SECOND_RELEASE_SH - 4)));
        @(posedge clk iff phase == 4'd13);
        g = (1.0 - $itor(dut.second) / 16777216.0) / g0;
        $display("release: deficit after one time constant %0.3f of the start (2/e = 0.736)", g);
        if (g < 0.70 || g > 0.77) begin
            $display("FAIL: the release's time constants are off");
            errors = errors + 1;
        end else $display("pass: the release is two poles with the set time constant");
        n = 0;
        while (dut.second !== 25'h1000000 && n < 400000) begin
            run(1);
            n = n + 1;
        end
        @(posedge clk iff phase == 4'd13);
        if (dut.first !== 25'h1000000 || dut.second !== 25'h1000000 || gain_out !== 19'h40000) begin
            $display("FAIL: never back to unity (states %0h and %0h, published %0h)", dut.first, dut.second, gain_out);
            errors = errors + 1;
        end else $display("pass: back to unity exactly, published as unity (%0d more samples)", n);

        $display("checked: %0d samples", samples);
        if (errors == 0) $display("ALL PASS");
        else $display("FAILED: %0d", errors);
        $finish;
    end
endmodule
`default_nettype wire

// output_lpf.sv — one-pole 6 dB/oct lowpass on the mix (the output
// low-pass), ahead of the master limiter
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   out += (in − out) >>> SHIFT
//
// α = 1/2^SHIFT per sample → corner ≈ 2 kHz at SHIFT=3, 96 kHz — the
// warm stop, tuned by ear against >>>4 (~950 Hz, muffles a supersaw)
// and >>>2 (~4.4 kHz, too bright). A convex combination never
// overflows the word.
//
// It filters the voices' mix alone, in the mix's own word, before the
// effects return joins and the limiter takes the sum (top.sv): the
// limiter is the last thing the sound meets, so nothing after it lifts
// a peak back over its ceiling, and the return is not filtered here (the
// ESP32 filters its effects itself, app/main/effects_engine.hpp).
//
// ERROR FEEDBACK: a plain truncating >>> parks the integrator
// at a small nonzero residual when the input falls silent — updates
// smaller than 2^SHIFT truncate to nothing, so the output never
// reaches zero (visible on the digital capture path as a constant
// ~1-LSB16 DC). Keeping the truncated-away remainder and
// adding it back next sample (first-order error feedback) makes the
// accumulated step exact: the integrator converges to EXACT zero on
// silence — and to the exact input value on DC — while the passband
// is untouched (the reshaped quantization error is ~1 LSB of the word).
`default_nettype none
module output_lpf #(
    parameter int WIDTH = 26,               // the word: the mix's
    parameter int SHIFT = 3
) (
    input  wire                      clk,
    input  wire                      rst_n,
    input  wire                      tick,        // sample strobe
    input  wire signed [WIDTH-1:0]   in,
    output logic signed [WIDTH-1:0]  out
);
    // Intermediates two bits wider than the word: a difference of two
    // words needs one more, and the convex result always fits back into
    // the word — truncating is safe.
    // err is the non-negative remainder of the arithmetic shift
    // (two's-complement low bits ARE the mod-2^SHIFT remainder).
    //
    // Two clocks a sample: the tick registers the difference and the
    // error's remainder, and the clock after it adds the step to out.
    // The two adders chain (in − out) + err and out + step in one clock
    // was the worst path of the system clock (78.22 MHz, 20 December
    // 2026); split, out is ready 768 clocks before its consumers take
    // it, and the same sample comes out.
    localparam int SUM_W = WIDTH + 2;
    logic [SHIFT-1:0]        err;
    logic signed [SUM_W-1:0] sum_q;
    logic                    pending;
    wire signed [SUM_W-1:0]  sum = (SUM_W'(in) - SUM_W'(out))
                                 + SUM_W'($signed({1'b0, err}));

    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            out     <= '0;
            err     <= '0;
            sum_q   <= '0;
            pending <= 1'b0;
        end else if (tick) begin
            sum_q   <= sum;
            pending <= 1'b1;
        end else if (pending) begin
            out     <= WIDTH'(SUM_W'(out) + (sum_q >>> SHIFT));
            err     <= sum_q[SHIFT-1:0];
            pending <= 1'b0;
        end
endmodule
`default_nettype wire

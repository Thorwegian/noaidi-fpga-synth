//------------------------------------------------------------------------
// master_limiter.sv -- the master limiter and the output clip, the last
// block of the post-mix chain: the low-passed mix with the effects
// return, a Q12.24 stereo sum, in, the limited Q0.24 pair out, once a
// sample.
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A feedback peak limiter with a two-pole gain. Stereo-linked on the
// louder channel, infinite ratio. Two gain states, UQ0.24 (unity at
// 2^24), each taking one step a sample:
//
// The first is the loop's own. The loop hears the sum at this gain,
// rectified, and steps it toward the threshold:
//
//   over the threshold:  first -= (first * overshoot) >>> ATTACK_SH
//      The step is proportional to the gain AND to the overshoot, so the
//      log of the gain integrates the overshoot: the loop gain per sample
//      is THRESHOLD / 2^ATTACK_SH whatever the signal level, and the
//      attack's time constant is 2^ATTACK_SH / THRESHOLD samples. A fixed
//      step (a comparator) limit-cycles; a step proportional to the
//      overshoot alone is unstable at the rail or stalls near the
//      threshold. The step is capped at half the gain (6 dB a sample) so
//      no overshoot can take the state through zero.
//   under it:            first += (UNITY - first) >>> RELEASE_SH
//      An RC toward unity in amplitude: fast when deep, slower as it
//      nears unity. Rounded up so it reaches unity exactly.
//
// The second is the gain the sound is given. It follows the first, a pole
// behind it on either side:
//
//   first under it:      second -= (second - first) >>> SECOND_ATTACK_SH
//   first over it:       second += (first - second) >>> SECOND_RELEASE_SH
//      Both rounded up, so it arrives at the first exactly.
//
// The first state follows the rectified waveform inside a low note's
// cycle: it steps down at each peak and starts back up at once. Applied to
// the sound, that movement is heard as a growl on a loud low chord. The
// second state's way up starts flat (a pole behind a pole), so within a
// cycle it stays where the peaks put it, and its way down rounds the
// first's steps. The loop does not hear the second state: with it inside
// the loop the first would go on stepping down while the second lags, and
// the gain would dive past where it settles. As it is, the loop is of the
// first order and settles without overshoot.
//
// The first samples of a big step get through before the loop has pulled
// the gain down; sat24 under the product is the guaranteed catch.
//
// The words. The sum is Q12.24 with full scale at a half, so that one of
// its steps is one step of the output's 24-bit word: at unity the sum goes
// out bit for bit. The output is the whole product of the sum and the
// second state, rounded to the word and clipped; nothing over full scale
// is kept on the way out, the clip being there. The loop takes its level
// in the counts of Q12.14 (the product cut by 34 bits), in which THRESHOLD
// is given and the overshoot fits its 17 bits.
//
// One 36 x 26 multiplier does a sample's five products in turn (the sum's
// two channels at each state's gain, and the first state times the
// overshoot), its operands and its product in registers of their own with
// no enable and no reset, as the DSP block has them.
//
// The walk after the tick, one operation class a step (the silicon
// timing rule), within the 768 cycles a sample has. An operand pair set
// in one step is a product two steps on:
//   LEFT_HEARD     operands: left, first
//   RIGHT_HEARD    operands: right, first
//   LEFT_GIVEN     operands: left, second;   left as the loop hears it
//   RIGHT_GIVEN    operands: right, second;  right as the loop hears it
//   MAGNITUDES     |L|, |R|;  the left word rounded
//   LEVEL          the louder channel;  the right word rounded;  left out
//   OVERSHOOT      over?, the overshoot (clamped), the deficit;  right out
//   STEP_OPERANDS  operands: overshoot, first
//   STEP_PRODUCT   the product forms
//   CANDIDATES     the attack step (capped) and the release step
//   FIRST          the first state
//   GAPS           how far the second is from it, and on which side
//   FOLLOW         the second's step down and its step up
//   SECOND         the second state: the gain for the next sample
// Every consumer latches out_* at the next tick. The second state is
// published linear (UQ0.18) for the diagnostics; the firmware takes the
// log.
//
// Threshold 4096 is -6 dBFS (full scale is 8192 of those counts, one
// octave over it). Attack 2^16 / 4096 = 16 samples (0.17 ms) in the loop
// and 2^4 = 16 samples in the second state; release 2^14 samples (171 ms)
// in both. Parameters until the firmware sets them.
//------------------------------------------------------------------------
`default_nettype none
module master_limiter #(
    parameter logic [25:0] THRESHOLD         = 26'd4096,   // the level the loop holds the sum at, in Q12.14's counts
    parameter int          ATTACK_SH         = 16,         // the loop's attack:  tau = 2^ATTACK_SH / THRESHOLD samples
    parameter int          RELEASE_SH        = 14,         // the loop's release: tau = 2^RELEASE_SH samples
    parameter int          SECOND_ATTACK_SH  = 4,          // the second state's way down: tau = 2^SECOND_ATTACK_SH samples
    parameter int          SECOND_RELEASE_SH = 14          // the second state's way up:   tau = 2^SECOND_RELEASE_SH samples
) (
    input  wire                clk,
    input  wire                rst_n,
    input  wire                sample_tick,
    input  wire  signed [35:0] in_left,      // Q12.24, held for the sample
    input  wire  signed [35:0] in_right,
    output logic signed [23:0] out_left,     // Q0.24, published within 8 cycles of the tick
    output logic signed [23:0] out_right,
    output logic        [18:0] gain_out      // the applied gain, UQ0.18 (unity 19'h40000): the second state's top bits, for the diagnostics
);
    localparam logic [24:0] UNITY = 25'h1000000;
    localparam int ERR_W     = 17;           // the overshoot, clamped
    localparam int COUNT_SH  = 34;           // a product of the sum and a gain, to Q12.14's counts
    localparam int WORD_SH   = 24;           // the same product, to the output's word
    localparam int PRODUCT_W = 36 + 26;
    localparam int ROUNDED_W = PRODUCT_W - WORD_SH;
    localparam int STEP_W    = PRODUCT_W - ATTACK_SH;

    typedef enum logic [3:0] {
        REST, LEFT_HEARD, RIGHT_HEARD, LEFT_GIVEN, RIGHT_GIVEN, MAGNITUDES, LEVEL, OVERSHOOT,
        STEP_OPERANDS, STEP_PRODUCT, CANDIDATES, FIRST, GAPS, FOLLOW, SECOND
    } step_t;
    step_t step;

    function automatic logic signed [23:0] sat24(input logic signed [ROUNDED_W-1:0] x);
        if (x > ROUNDED_W'(24'sh7FFFFF)) begin
            sat24 = 24'sh7FFFFF;
        end else if (x < ROUNDED_W'(24'sh800000)) begin
            sat24 = 24'sh800000;
        end else begin
            sat24 = x[23:0];
        end
    endfunction

    logic [24:0] first, second;              // the two gain states, UQ0.24
    assign gain_out = second[24:6];

    // The multiplier. Its operands follow the step, and are anything at
    // all in the steps that set none: nobody reads the product they make.
    logic signed [35:0]          operand_sum;    // the sum, or the overshoot
    logic signed [25:0]          operand_gain;   // a gain state, as a signed operand
    logic signed [PRODUCT_W-1:0] product;
    logic [ERR_W-1:0]            err;            // the overshoot, clamped
    always_ff @(posedge clk) begin
        case (step)
            RIGHT_HEARD, RIGHT_GIVEN: operand_sum <= in_right;
            STEP_OPERANDS:            operand_sum <= 36'(err);
            default:                  operand_sum <= in_left;
        endcase
        case (step)
            LEFT_GIVEN, RIGHT_GIVEN: operand_gain <= {1'b0, second};
            default:                 operand_gain <= {1'b0, first};
        endcase
        product <= operand_sum * operand_gain;
    end

    // What the loop hears, and what the outputs are given.
    logic signed [25:0]          heard_left, heard_right;   // Q12.14's counts
    logic        [25:0]          abs_left, abs_right, level;
    logic signed [ROUNDED_W-1:0] rounded_left, rounded_right;
    wire  signed [PRODUCT_W-1:0] product_rounded = product + (PRODUCT_W'(1) <<< (WORD_SH - 1));

    // The loop's step (OVERSHOOT .. CANDIDATES).
    logic        over;
    logic [24:0] deficit;                    // UNITY - first
    logic [24:0] attack_c, release_c;        // the two candidates for the first state
    wire  [25:0]       err_c     = level - THRESHOLD;
    wire  [STEP_W-1:0] step_full = STEP_W'(product >>> ATTACK_SH);
    wire  [24:0]       step_cap  = first >> 1;
    wire  [24:0]       astep     = (step_full > STEP_W'(step_cap)) ? step_cap : step_full[24:0];
    wire  [24:0]       rstep     = (deficit + 25'((1 << RELEASE_SH) - 1)) >> RELEASE_SH;

    // The second state's step (GAPS .. SECOND).
    logic        falling;                    // the first state is under the second
    logic [24:0] gap_down, gap_up;
    logic [24:0] down_c, up_c;               // the two candidates for the second state

    always_ff @(posedge clk) begin
        case (step)
            LEFT_GIVEN:  heard_left  <= 26'(product >>> COUNT_SH);
            RIGHT_GIVEN: heard_right <= 26'(product >>> COUNT_SH);
            MAGNITUDES: begin
                abs_left     <= heard_left[25]  ? (~heard_left + 26'd1)  : heard_left;
                abs_right    <= heard_right[25] ? (~heard_right + 26'd1) : heard_right;
                rounded_left <= ROUNDED_W'(product_rounded >>> WORD_SH);
            end
            LEVEL: begin   // stereo link: the louder channel gates both
                level         <= (abs_left > abs_right) ? abs_left : abs_right;
                rounded_right <= ROUNDED_W'(product_rounded >>> WORD_SH);
            end
            OVERSHOOT: begin
                over    <= level > THRESHOLD;
                err     <= (err_c > 26'({ERR_W{1'b1}})) ? {ERR_W{1'b1}} : err_c[ERR_W-1:0];
                deficit <= UNITY - first;
            end
            CANDIDATES: begin
                attack_c  <= first - astep;
                release_c <= first + rstep;
            end
            GAPS: begin
                falling  <= first < second;
                gap_down <= second - first;
                gap_up   <= first - second;
            end
            FOLLOW: begin
                down_c <= second - ((gap_down + 25'((1 << SECOND_ATTACK_SH) - 1)) >> SECOND_ATTACK_SH);
                up_c   <= second + ((gap_up + 25'((1 << SECOND_RELEASE_SH) - 1)) >> SECOND_RELEASE_SH);
            end
            default: ;
        endcase
    end

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            step      <= REST;
            first     <= UNITY;
            second    <= UNITY;
            out_left  <= '0;
            out_right <= '0;
        end else begin
            case (step)
                REST:          if (sample_tick) step <= LEFT_HEARD;
                LEFT_HEARD:    step <= RIGHT_HEARD;
                RIGHT_HEARD:   step <= LEFT_GIVEN;
                LEFT_GIVEN:    step <= RIGHT_GIVEN;
                RIGHT_GIVEN:   step <= MAGNITUDES;
                MAGNITUDES:    step <= LEVEL;
                LEVEL: begin
                    out_left <= sat24(rounded_left);
                    step     <= OVERSHOOT;
                end
                OVERSHOOT: begin
                    out_right <= sat24(rounded_right);
                    step      <= STEP_OPERANDS;
                end
                STEP_OPERANDS: step <= STEP_PRODUCT;
                STEP_PRODUCT:  step <= CANDIDATES;
                CANDIDATES:    step <= FIRST;
                FIRST: begin
                    first <= over ? attack_c : release_c;
                    step  <= GAPS;
                end
                GAPS:          step <= FOLLOW;
                FOLLOW:        step <= SECOND;
                SECOND: begin
                    second <= falling ? down_c : up_c;
                    step   <= REST;
                end
                default:       step <= REST;
            endcase
        end
    end

endmodule
`default_nettype wire

//--------------------------------------------------------------------
// timebase.sv — timing core of the time-division-multiplexed (TDM) pipeline
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Single timebase for the whole synth: a free-running counter wrapping
// every CYCLES_PER_SAMPLE sysclk cycles (768 = 73.728 MHz / 96 kHz).  All
// time-multiplexed operations are scheduled against this counter —
// there is no other sample-rate timing source in the design.
//
//   sample_tick : high during slot 0 of each sample period.
//                 "A new sample is ready": consumers latch the mix
//                 output and the mix accumulators are cleared on it.
//   slot_issue  : high during the NUM_ISSUE_SLOTS slots in which the
//                 partial pipeline takes partials (slot 0..511: two
//                 cycles a partial, 256 partials).
//   cell_tick   : high during the first slot of every CELL_DIV — the
//                 SPDIF cell boundary (768 = 128 cells × 6). Counted
//                 from the same reset and realigned at every wrap
//                 (CYCLES % CELL_DIV == 0), so it coincides with
//                 sample_tick by construction; this module really is the
//                 sole timebase, output stages included.
//   slot        : current time slot (scheduling / debug).
//   sample_tick24 : the sample tick at QUARTER rate, the CSP's pass (#268):
//                 one pass every four samples, 3072 cycles.
//   sample_tick48 / cell_tick48 : the same pair at HALF rate for the
//                 48 kHz S/PDIF output, the lab's: sample boundary
//                 every second wrap (1536 sysclk), cell boundary every
//                 second cell (12 sysclk). Derived from the same
//                 counters, so 1536 = 128 cells × 12 and sample_tick48
//                 coincides with a cell_tick48 by construction — this
//                 module stays the sole timebase.
//--------------------------------------------------------------------
`default_nettype none
module timebase #(
    parameter int CYCLES    = synth_pkg::CYCLES_PER_SAMPLE,
    parameter int NUM_ISSUE_SLOTS = synth_pkg::CYCLES_PER_PARTIAL * synth_pkg::NUM_PARTIALS,
    parameter int CELLDIV   = synth_pkg::CELL_DIV
) (
    input  logic                   clk,
    input  logic                   rst_n,

    output logic                   sample_tick,
    output logic                   slot_issue,
    output logic                   cell_tick,
    output logic                   sample_tick48,
    output logic                   cell_tick48,
    output logic                   sample_tick24,
    output logic [$clog2(CYCLES)-1:0] slot
);

    localparam int SLOT_W = $clog2(CYCLES);

    logic [SLOT_W-1:0] slot_r;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n)
            slot_r <= '0;
        else
            slot_r <= (slot_r == CYCLES - 1) ? '0 : slot_r + 1'b1;
    end

    logic [$clog2(CELLDIV)-1:0] cell_cnt;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n)
            cell_cnt <= '0;
        else if (slot_r == CYCLES - 1)          // realign at wrap (no-op
            cell_cnt <= '0;                     // while CYCLES % CELLDIV == 0)
        else
            cell_cnt <= (cell_cnt == CELLDIV - 1) ? '0 : cell_cnt + 1'b1;
    end

    // ── 48 kHz derivation: two half toggles ──
    // odd_sample48: which CYCLES-long period of the 48 kHz frame this is
    // (0 = first). odd_cell48: which CELLDIV-long cell of the
    // doubled cell this is (0 = first). Both flip at their boundary;
    // the wrap realign is a no-op while the ratios divide evenly,
    // same defensive style as cell_cnt above.
    logic odd_sample48, odd_cell48;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n)
            odd_sample48 <= 1'b0;
        else if (slot_r == CYCLES - 1)
            odd_sample48 <= ~odd_sample48;
    end

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n)
            odd_cell48 <= 1'b0;
        else if (slot_r == CYCLES - 1)
            odd_cell48 <= odd_sample48 ? 1'b0 : ~odd_cell48;
        else if (cell_cnt == CELLDIV - 1)
            odd_cell48 <= ~odd_cell48;
    end

    // ── 24 kHz derivation: one more half toggle, on the 48 kHz tick ──
    // The CSP's pass (#268): every fourth sample. odd_sample24 is which
    // 48 kHz period of the 24 kHz frame this is (0 = first).
    logic odd_sample24;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n)
            odd_sample24 <= 1'b0;
        else if (slot_r == CYCLES - 1 && odd_sample48)
            odd_sample24 <= ~odd_sample24;
    end

    assign slot          = slot_r;
    assign sample_tick   = (slot_r == '0);
    assign slot_issue    = (slot_r < NUM_ISSUE_SLOTS);
    assign cell_tick     = (cell_cnt == '0);
    assign sample_tick48 = sample_tick && !odd_sample48;
    assign cell_tick48   = cell_tick   && !odd_cell48;
    assign sample_tick24 = sample_tick48 && !odd_sample24;

endmodule

//------------------------------------------------------------------------
// csp_dmem_block.sv — one block of the data memory: 1024 words of one bank, behind its own pin registers
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A DPX9B of 1024 × 18 (docs/csp2_architecture.md section 2). Port A is the
// write, port B the read, both on the system clock; a read is in the
// block's output register the clock after its row (bypass mode).
//
// The write arrives as the W stage's next values and lands a clock later,
// from a register of the block's own, beside nothing but its pins: the
// enable, the row and the word, kept apart (`keep`) from every other
// block's, or yosys merges them into one register fanning out to all the
// blocks' pins across the chip — the first revision's dropped address bits
// (docs/gowin_oss_notes.md), and this revision's once more, when the core's
// one register drove all six: one boot in eight wrote a voice's level 0x400
// low (issue #238). The place-and-route tool times no path into a block's
// pin, so the register must be the pin's alone; nothing else is in front of
// it.
//
// The two ports never meet on a row (UG285-1.4E p6, note 1): a block reads
// the row on its address pins on every clock, so the caller parks a read
// port that nothing uses on a row nothing writes (csp_dmem.sv). The read
// row is a register of the caller's, decoded and parked beforehand.
//
// In simulation a read and a write to one row in the same clock is counted
// in row_rule_violations, which a bench asserts is zero.
//------------------------------------------------------------------------
`default_nettype none
module csp_dmem_block (
    input  wire                                clk,
    input  wire                                reset_n,
    // the write, the W stage's next values
    input  wire                                write_enable,
    input  wire [csp_pkg::BANK_INDEX_W-1:0]    write_index,
    input  wire [csp_pkg::WORD_W-1:0]          write_data,
    // the read: the row, the parked row when the block is not read
    input  wire [csp_pkg::BANK_INDEX_W-1:0]    read_index,
    output logic [csp_pkg::WORD_W-1:0]         read_word       // the clock after
);
    // the write register: the pins' own. The `keep` goes on the process: identical flip-flops
    // with identical inputs are one flip-flop to yosys, a `keep` on the signal notwithstanding
    // (docs/gowin_oss_notes.md; the pin audit tells).
    logic                             enable_q;
    logic [csp_pkg::BANK_INDEX_W-1:0] index_q;
    logic [csp_pkg::WORD_W-1:0]       data_q;
    (* keep *) always_ff @(posedge clk or negedge reset_n) begin
        if (!reset_n) enable_q <= 1'b0;
        else          enable_q <= write_enable;
    end
    (* keep *) always_ff @(posedge clk) begin
        index_q <= write_index;
        data_q  <= write_data;
    end

`ifdef SYNTHESIS
    // An 18-bit word's address is AD[13:4]; the low two bits of ADA are the
    // write's lane enables, both on.
    DPX9B #(
        .READ_MODE0 (1'b0), .READ_MODE1 (1'b0), .WRITE_MODE0 (2'b00), .WRITE_MODE1 (2'b00),
        .BIT_WIDTH_0 (18), .BIT_WIDTH_1 (18), .BLK_SEL_0 (3'b000), .BLK_SEL_1 (3'b000),
        .RESET_MODE ("SYNC")
    ) u_block (
        .CLKA (clk), .CLKB (clk), .CEA (1'b1), .CEB (1'b1), .OCEA (1'b1), .OCEB (1'b1),
        .RESETA (1'b0), .RESETB (1'b0), .BLKSELA (3'b000), .BLKSELB (3'b000),
        .WREA (enable_q), .WREB (1'b0),
        .ADA ({index_q, 4'b0011}), .ADB ({read_index, 4'b0000}),
        .DIA (data_q), .DIB (18'd0), .DOA (), .DOB (read_word)
    );
`else
    logic [csp_pkg::WORD_W-1:0] rows [1 << csp_pkg::BANK_INDEX_W];
    int row_rule_violations;
    initial begin
        row_rule_violations = 0;
        for (int index = 0; index < (1 << csp_pkg::BANK_INDEX_W); index++) rows[index] = '0;
    end
    always_ff @(posedge clk) begin
        if (enable_q) rows[index_q] <= data_q;
        read_word <= rows[read_index];
        // the row rule: one row of the block, read and written in the same clock
        if (enable_q && read_index == index_q) row_rule_violations <= row_rule_violations + 1;
    end
`endif
endmodule
`default_nettype wire

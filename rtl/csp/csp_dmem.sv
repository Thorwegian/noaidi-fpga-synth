//------------------------------------------------------------------------
// csp_dmem.sv — one read copy of the data memory: 3072 words, an even and an odd bank of two blocks each
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// One read copy of DMEM (docs/csp2_architecture.md section 2): four blocks
// of 1024 × 18 (csp_dmem_block.sv). The even registers are in one bank and
// the odd in the other, so that a word write touches one bank and a dword
// access reads the aligned pair from both at one row. A bank is a block for
// each file: the low file's, registers 0x000–0x7FF, and the high file's,
// 0xC00–0xFFF, above the sink area. A register's row is its address's bits
// 10:1 in either block and its block is bit 11, so the high file lies in
// its block's upper half and nothing is added or shifted to find a row.
// The core instantiates three copies (R, X and Y), every one taking every
// write.
//
// A block reads the row on its address pins on every clock, so a read port
// that nothing uses is parked on the row of PARK_REGISTER
// (csp_pkg::PARK_INDEX): in the low file's blocks the inputs, which the
// program never writes, and in the high file's a row of the lower half,
// which no address reaches. A word read parks the bank it does not need: a
// read of an even register reads the even bank only, since the odd bank's
// row beside it could meet a write to the odd register and lose it. A read
// parks the other file's block of its own bank likewise. The pass's
// schedule keeps the window's writes and the probe's read apart
// (csp_pass.sv) and the assembler's keeps an instruction's read away from
// the write it depends on.
//
// The read rows are registers of the caller's, decoded and parked
// beforehand, one register a port, a bank and a block. Every block's pair
// goes out as it is, from the blocks' output registers: the caller takes
// each into a register of its own and picks the pair of the block it read
// after that, so that a block's output pin feeds nothing but a flip-flop.
// Register 0 reads zero: its writes are dropped by the caller before they
// reach the pins.
//
// In simulation a read and a write to one row of one block in the same
// clock is counted in row_rule_violations, which a bench asserts is zero.
//------------------------------------------------------------------------
`default_nettype none
module csp_dmem (
    input  wire                                                         clk,
    input  wire                                                         reset_n,
    // the write, the W stage's next values: a block's enable in each bank, one row, a word for each bank
    input  wire [csp_pkg::DMEM_BLOCKS-1:0]                              write_even_enable,
    input  wire [csp_pkg::DMEM_BLOCKS-1:0]                              write_odd_enable,
    input  wire [csp_pkg::BANK_INDEX_W-1:0]                             write_index,
    input  wire [csp_pkg::WORD_W-1:0]                                   write_even_data,
    input  wire [csp_pkg::WORD_W-1:0]                                   write_odd_data,
    // the read: each block's row, the parked row when the block is not read
    input  wire [csp_pkg::DMEM_BLOCKS-1:0][csp_pkg::BANK_INDEX_W-1:0]   read_even_index,
    input  wire [csp_pkg::DMEM_BLOCKS-1:0][csp_pkg::BANK_INDEX_W-1:0]   read_odd_index,
    output logic [csp_pkg::DMEM_BLOCKS-1:0][csp_pkg::DWORD_W-1:0]       read_pair       // each block's {even, odd} the clock after
);
    logic [csp_pkg::DMEM_BLOCKS-1:0][csp_pkg::WORD_W-1:0] even_word, odd_word;
`ifndef SYNTHESIS
    int block_violations [csp_pkg::DMEM_BLOCKS];
`endif
    for (genvar block = 0; block < csp_pkg::DMEM_BLOCKS; block++) begin : g_block
        csp_dmem_block u_even (
            .clk (clk), .reset_n (reset_n),
            .write_enable (write_even_enable[block]), .write_index (write_index), .write_data (write_even_data),
            .read_index (read_even_index[block]), .read_word (even_word[block])
        );
        csp_dmem_block u_odd (
            .clk (clk), .reset_n (reset_n),
            .write_enable (write_odd_enable[block]), .write_index (write_index), .write_data (write_odd_data),
            .read_index (read_odd_index[block]), .read_word (odd_word[block])
        );
        assign read_pair[block] = {even_word[block], odd_word[block]};
`ifndef SYNTHESIS
        assign block_violations[block] = u_even.row_rule_violations + u_odd.row_rule_violations;
`endif
    end

`ifndef SYNTHESIS
    int row_rule_violations;
    always_comb begin
        row_rule_violations = 0;
        for (int block = 0; block < csp_pkg::DMEM_BLOCKS; block++) row_rule_violations += block_violations[block];
    end
`endif
endmodule
`default_nettype wire

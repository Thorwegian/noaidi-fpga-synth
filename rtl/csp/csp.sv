//------------------------------------------------------------------------
// csp.sv — the CSP: the core, DMEM's three read copies and the pass
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// What top.sv and the co-simulation bench instantiate beside IMEM, the
// decode ROM and the write FIFO (which the SPI link loads and reads on its
// own clock): csp_core for the instructions, three copies of DMEM (R, X and
// Y, each taking every write, so an instruction reads three words in a cycle),
// and csp_pass for the cycle count, the firmware's write window and the
// probe. The one write port and the one probe read are shared in time, not
// in space: the core's writes end at cycle 1484 (the last row's A is at most
// 1475, its W nine later) and the window's begin at 1485, and both go
// through the core's own write registers, which take the pass's write when it
// has one; likewise the probe asks for the R copy's read registers at the
// pass's end, while the core is idle. DMEM's pins are all registers.
//------------------------------------------------------------------------
`default_nettype none
module csp (
    input  wire                              clk,
    input  wire                              reset_n,
    input  wire                              pass_start,
    input  wire                              held,

    // IMEM and the decode ROM
    output logic [csp_pkg::PROGRAM_W-1:0]    fetch_next,     // the program counter's next value: IMEM's slices register it
    input  wire  [csp_pkg::ROW_W-1:0]        fetch_row,
    output logic [csp_pkg::ROM_ADDRESS_W-1:0] rom_op,
    input  wire  [csp_pkg::ROM_W-1:0]        control_word,

    // the write FIFO's head
    output logic                             fifo_pop,
    input  wire                              fifo_committed,
    input  wire                              fifo_head_valid,
    input  wire  [csp_pkg::DWORD_W-1:0]      fifo_head_dword,

    // the probe: the firmware's register, or with probe_sweep every register in turn, one a pass
    // (the data stream's dump of the register file); the pair, and the register it was read at
    input  wire  [csp_pkg::ADDRESS_W-1:0]    probe_address,
    input  wire                              probe_sweep,        // the sweep's register is the probe's
    input  wire                              probe_step,         // and it moves on at this pass's start
    output logic [csp_pkg::DWORD_W-1:0]       probe_pair,
    output logic [csp_pkg::ADDRESS_W-1:0]    probe_register,

    // the write trap (#238): a write of the core's or the pass's to this register or sink word, named by
    // its address, latches the pass's cycle and the word, with a count of hits — a stray write's source
    // row follows from the cycle its W stage falls in. 0 watches nothing.
    input  wire  [csp_pkg::ADDRESS_W-1:0]    trap_address,
    output logic [csp_pkg::DWORD_W-1:0]      trap_capture,       // {hits[5:0], from the pass, cycle[10:0], word[17:0]}

    output logic [csp_pkg::CYCLE_W-1:0]      cycle,
    output logic [31:0]                      pass_counter,

    // the sink area (#236)
    output logic                             sink_write_enable,
    output logic                             sink_write_both,    // the firmware's word: both pages
    output logic [csp_pkg::SINK_WORD_W-1:0]  sink_write_address,
    output logic [csp_pkg::WORD_W-1:0]       sink_write_data
);

    // the core's ports: DMEM's pins are the core's registers
    logic [csp_pkg::DMEM_BLOCKS-1:0][csp_pkg::BANK_INDEX_W-1:0] read_r_even_index, read_r_odd_index, read_x_even_index,
                                                                read_x_odd_index, read_y_even_index, read_y_odd_index;
    logic [csp_pkg::DMEM_BLOCKS-1:0][csp_pkg::DWORD_W-1:0] read_r_pair, read_x_pair, read_y_pair;
    logic [csp_pkg::DMEM_BLOCKS-1:0]   write_even_enable, write_odd_enable;
    logic [csp_pkg::BANK_INDEX_W-1:0] write_index;
    logic [csp_pkg::WORD_W-1:0]       write_even_data, write_odd_data;

    // the pass: the window's writes, the counter's, and the probe's request
    logic                             pass_write_enable, probe_request;
    logic [csp_pkg::ADDRESS_W-1:0]    pass_write_address;
    logic [csp_pkg::WORD_W-1:0]       pass_write_word;

    // the probe's register: the sweep's counter, stepped a register a pass through the low file and
    // the high file and past the sink area between them, or the firmware's
    logic [csp_pkg::ADDRESS_W-1:0] sweep_register;
    wire  [csp_pkg::ADDRESS_W-1:0] sweep_next = sweep_register + 1'b1;
    always_ff @(posedge clk or negedge reset_n) begin
        if (!reset_n) begin
            sweep_register <= '0;
        end else if (pass_start && probe_step) begin
            sweep_register <= sweep_next == csp_pkg::ADDRESS_W'(csp_pkg::SINK_BASE) ? csp_pkg::ADDRESS_W'(csp_pkg::SINK_BASE + csp_pkg::SINK_COUNT)
                                                                                    : sweep_next;
        end
    end
    wire [csp_pkg::ADDRESS_W-1:0] probe_register_asked = probe_sweep ? sweep_register : probe_address;
    logic [csp_pkg::DWORD_W-1:0]  probe_read_pair;

    csp_core u_core (
        .clk                 (clk),
        .reset_n             (reset_n),
        .pass_start          (pass_start),
        .held                (held),
        .cycle               (cycle),
        .fetch_next          (fetch_next),
        .fetch_row           (fetch_row),
        .rom_op              (rom_op),
        .control_word        (control_word),
        .read_r_even_index   (read_r_even_index),
        .read_r_odd_index    (read_r_odd_index),
        .read_r_pair         (read_r_pair),
        .read_x_even_index   (read_x_even_index),
        .read_x_odd_index    (read_x_odd_index),
        .read_x_pair         (read_x_pair),
        .read_y_even_index   (read_y_even_index),
        .read_y_odd_index    (read_y_odd_index),
        .read_y_pair         (read_y_pair),
        .probe_request       (probe_request),
        .probe_address       (probe_register_asked),
        .probe_read_pair     (probe_read_pair),
        .write_even_enable   (write_even_enable),
        .write_odd_enable    (write_odd_enable),
        .write_index         (write_index),
        .write_even_data     (write_even_data),
        .write_odd_data      (write_odd_data),
        .extra_write_enable  (pass_write_enable),
        .extra_write_address (pass_write_address),
        .extra_write_word    (pass_write_word),
        .sink_write_enable   (sink_write_enable),
        .sink_write_both     (sink_write_both),
        .sink_write_address  (sink_write_address),
        .sink_write_data     (sink_write_data)
    );

    csp_pass u_pass (
        .clk                (clk),
        .reset_n            (reset_n),
        .pass_start         (pass_start),
        .held               (held),
        .cycle              (cycle),
        .pass_counter       (pass_counter),
        .fifo_pop           (fifo_pop),
        .fifo_committed     (fifo_committed),
        .fifo_head_valid    (fifo_head_valid),
        .fifo_head_dword    (fifo_head_dword),
        .dmem_write_enable  (pass_write_enable),
        .dmem_write_address (pass_write_address),
        .dmem_write_word    (pass_write_word),
        .probe_request      (probe_request),
        .probe_register_in  (probe_register_asked),
        .dmem_read_pair     (probe_read_pair),
        .probe_pair         (probe_pair),
        .probe_register     (probe_register)
    );

    // DMEM's three copies: every one takes every write, into a register of each bank's own; the R copy
    // is the probe's while the core is idle
    csp_dmem u_dmem_r (
        .clk (clk), .reset_n (reset_n),
        .write_even_enable (write_even_enable), .write_odd_enable (write_odd_enable), .write_index (write_index),
        .write_even_data (write_even_data), .write_odd_data (write_odd_data),
        .read_even_index (read_r_even_index), .read_odd_index (read_r_odd_index), .read_pair (read_r_pair)
    );
    csp_dmem u_dmem_x (
        .clk (clk), .reset_n (reset_n),
        .write_even_enable (write_even_enable), .write_odd_enable (write_odd_enable), .write_index (write_index),
        .write_even_data (write_even_data), .write_odd_data (write_odd_data),
        .read_even_index (read_x_even_index), .read_odd_index (read_x_odd_index), .read_pair (read_x_pair)
    );
    csp_dmem u_dmem_y (
        .clk (clk), .reset_n (reset_n),
        .write_even_enable (write_even_enable), .write_odd_enable (write_odd_enable), .write_index (write_index),
        .write_even_data (write_even_data), .write_odd_data (write_odd_data),
        .read_even_index (read_y_even_index), .read_odd_index (read_y_odd_index), .read_pair (read_y_pair)
    );

    // ---- the write trap -------------------------------------------------------------------------
    logic [5:0]                    trap_hits;
    logic [csp_pkg::CYCLE_W-1:0]    trap_cycle;
    logic [csp_pkg::WORD_W-1:0]     trap_word;
    logic                          trap_from_pass;
    logic [csp_pkg::ADDRESS_W-1:0]  trap_address_prev;
    // a new target clears the capture: the latch holds only on a match and resets only on reset_n,
    // so without this a read of a register the program never writes returns the last matched
    // register's capture, not zero (#238). Re-aim through 0 (off) to re-measure the same register.
    wire trap_rearmed = trap_address != trap_address_prev;
    wire trap_armed = trap_address != '0;
    // a sink word's address has bits 11:10 at 10; a register's block is its bit 11, in either file
    wire trap_is_sink = trap_address[11:10] == 2'b10;
    wire trap_even  = write_even_enable[trap_address[11]] && !trap_is_sink && {write_index, 1'b0} == trap_address[csp_pkg::REGISTER_W-1:0];
    wire trap_odd   = write_odd_enable[trap_address[11]]  && !trap_is_sink && {write_index, 1'b1} == trap_address[csp_pkg::REGISTER_W-1:0];
    wire trap_sink  = sink_write_enable && trap_is_sink && sink_write_address == trap_address[csp_pkg::SINK_WORD_W-1:0];
    always_ff @(posedge clk or negedge reset_n) begin
        if (!reset_n) begin
            trap_address_prev <= '0;
            trap_hits         <= '0;
            trap_cycle        <= '0;
            trap_word         <= '0;
            trap_from_pass    <= 1'b0;
        end else begin
            trap_address_prev <= trap_address;
            if (trap_rearmed) begin
                trap_hits      <= '0;
                trap_cycle     <= '0;
                trap_word      <= '0;
                trap_from_pass <= 1'b0;
            end else if (trap_armed && (trap_even || trap_odd || trap_sink)) begin
                trap_hits      <= trap_hits + 1'b1;   // a count that wraps, not a total
                trap_cycle     <= cycle;
                trap_word      <= trap_sink ? sink_write_data : trap_even ? write_even_data : write_odd_data;
                trap_from_pass <= trap_sink ? sink_write_both : pass_write_enable;
            end
        end
    end
    assign trap_capture = {trap_hits, trap_from_pass, 11'(trap_cycle), trap_word};

endmodule
`default_nettype wire

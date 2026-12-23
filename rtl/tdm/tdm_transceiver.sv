//--------------------------------------------------------------------
// tdm_transceiver.sv — TDM bus controller: a bit clock, a word select,
// data lines out and data lines in
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The bus is I2S with more than two words a line: the timing of the I2S
// bus specification (NXP UM11732) with SLOTS words of SLOT_BITS bits
// between two falls of the word select, which is the Philips format of
// ESP-IDF's TDM mode (i2s_tdm.h, I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG).
// This block is the controller and the only one: it makes the clock and
// the word select, sends on every line out and reads every line in.
//
//                 ____      ____      ____      ____
//   bit_clock  __|    |____|    |____|    |____|    |__
//              ___                 _________ ... ______
//   word_select   |_______________|        (half a frame low, half high)
//                           ___________________
//   serial     ------------X__MSB of slot 0____X__bit 30 ...
//
//   - a line changes when the bit clock falls and is read when it rises
//   - the word select changes when the bit clock falls, one bit before
//     the MSB of slot 0 (its fall) and of slot SLOTS/2 (its rise)
//   - a slot's word goes MSB first, and the slots follow each other
//     with no bit between them
//
// Every flip-flop runs on the system clock. The caller's bit_tick is the
// bit's boundary, CLOCKS_PER_BIT system clocks apart, and its sample_tick
// the frame's, CLOCKS_PER_FRAME apart: a pair of the timebase's ticks, as
// for the S/PDIF transmitters (the bus to the ESP32 runs on the 48 kHz
// pair, a bit of 12 clocks, 6.144 MHz). The bit clock is a register that
// falls at the boundary and rises CLOCKS_PER_BIT/2 clocks on, and it
// clocks nothing in this chip.
//
// The circuits are the specification's (section 6, figures 5 and 6) with
// their clock replaced by an enable at the same edge, and extended in one
// place each. The transmitter is figure 5's shift register, loaded in
// parallel and shifted at the falling edge: its load pulse comes at every
// slot's first bit from the slot counter, where the figure's comes at
// each change of the word select, and it picks among SLOTS words, not
// two. The receiver takes a bit at every rising edge into a shift
// register, where figure 6 has a counter that enables one latch a bit:
// with a full word in every slot the two hold the same bits, and the
// word is stored a slot at a time, as the figure stores a channel.
//
// A slot's word out is read once, at its load: slot s of every line
// CLOCKS_PER_BIT * (1 + s * SLOT_BITS) clocks after the sample tick. A
// frame out is one sample's when every word changes between the last
// slot's load and the next frame's first, as a register written at the
// sample tick does. A frame in is whole from received_strobe, which is
// high CLOCKS_PER_BIT + 1 clocks after sample_tick is, until the next
// slot 0 is stored SLOT_BITS bits later.
//
// A line in is read by one flip-flop, RECEIVE_PHASE clocks after the bit
// clock falls: at its rising edge when RECEIVE_PHASE is CLOCKS_PER_BIT/2.
// A sender that lags (its own delay, and the bit clock's and the line's
// way there and back) is met by a later phase.
//--------------------------------------------------------------------
`default_nettype none
module tdm_transceiver #(
    parameter int SLOTS          = 4,
    parameter int SLOT_BITS      = 32,
    parameter int TRANSMIT_LINES = 2,
    parameter int RECEIVE_LINES  = 1,
    parameter int CLOCKS_PER_BIT   = synth_pkg::CELL_DIV,
    parameter int CLOCKS_PER_FRAME = synth_pkg::CYCLES_PER_SAMPLE,
    parameter int RECEIVE_PHASE    = CLOCKS_PER_BIT / 2
) (
    input  logic clk,
    input  logic rst_n,
    input  logic sample_tick,   // the frame's boundary: a sample tick of the timebase's
    input  logic bit_tick,      // the bit's boundary: the cell tick that goes with it

    input  logic [TRANSMIT_LINES-1:0][SLOTS-1:0][SLOT_BITS-1:0] transmit_words,
    output logic [RECEIVE_LINES-1:0][SLOTS-1:0][SLOT_BITS-1:0]  received_words,
    output logic                                                received_strobe,   // a frame in is whole

    output logic                      bit_clock,
    output logic                      word_select,
    output logic [TRANSMIT_LINES-1:0] serial_out,
    input  logic [RECEIVE_LINES-1:0]  serial_in
);
    localparam int PHASE_W    = $clog2(CLOCKS_PER_BIT);
    localparam int SLOT_W     = $clog2(SLOTS);
    localparam int POSITION_W = $clog2(SLOT_BITS);

    localparam logic [SLOT_W-1:0]     LAST_SLOT     = SLOT_W'(SLOTS - 1);
    localparam logic [SLOT_W-1:0]     HALF_SLOT     = SLOT_W'(SLOTS / 2 - 1);   // the last slot of the frame's first half
    localparam logic [POSITION_W-1:0] LAST_POSITION = POSITION_W'(SLOT_BITS - 1);

    if (SLOTS < 2 || SLOTS % 2 != 0)
        $error("tdm_transceiver: the word select halves the frame, so SLOTS is even");
    if (CLOCKS_PER_BIT < 2 || CLOCKS_PER_BIT % 2 != 0)
        $error("tdm_transceiver: the bit clock is half low and half high, so CLOCKS_PER_BIT is even");
    if (SLOTS * SLOT_BITS * CLOCKS_PER_BIT != CLOCKS_PER_FRAME)
        $error("tdm_transceiver: a frame is one sample of the bus");
    if (RECEIVE_PHASE < 1 || RECEIVE_PHASE >= CLOCKS_PER_BIT)
        $error("tdm_transceiver: a line in is read inside its bit");

    //----------------------------------------------------------------
    // Where the bus is: the bit on the lines (its slot, and its position
    // in the slot, the MSB at 0) and the clocks since that bit began.
    // The sample tick begins the frame's last bit, the LSB of the last
    // slot, with which the word select falls.
    //----------------------------------------------------------------
    logic [PHASE_W-1:0]    phase;
    logic [SLOT_W-1:0]     slot, next_slot;
    logic [POSITION_W-1:0] position, next_position;

    always_comb begin
        next_slot     = slot;
        next_position = position + 1'b1;
        if (sample_tick) begin
            next_slot     = LAST_SLOT;
            next_position = LAST_POSITION;
        end else if (position == LAST_POSITION) begin
            next_slot     = (slot == LAST_SLOT) ? '0 : slot + 1'b1;
            next_position = '0;
        end
    end

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            phase    <= '0;
            slot     <= '0;
            position <= '0;
        end else if (bit_tick) begin
            phase    <= '0;
            slot     <= next_slot;
            position <= next_position;
        end else begin
            phase <= phase + 1'b1;
        end
    end

    //----------------------------------------------------------------
    // The bit clock and the word select
    //----------------------------------------------------------------
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            bit_clock <= 1'b0;
        end else if (bit_tick) begin
            bit_clock <= 1'b0;
        end else if (phase == PHASE_W'(CLOCKS_PER_BIT / 2 - 1)) begin
            bit_clock <= 1'b1;
        end
    end

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            word_select <= 1'b0;
        end else if (bit_tick && next_position == LAST_POSITION) begin
            if (next_slot == LAST_SLOT) begin
                word_select <= 1'b0;
            end else if (next_slot == HALF_SLOT) begin
                word_select <= 1'b1;
            end
        end
    end

    //----------------------------------------------------------------
    // The lines out: a shift register each, loaded with the slot's word
    // at the slot's first bit and shifted at every other, the MSB on the
    // line
    //----------------------------------------------------------------
    for (genvar line = 0; line < TRANSMIT_LINES; line++) begin : g_transmit
        logic [SLOT_BITS-1:0] shift_register;
        always_ff @(posedge clk) begin
            if (bit_tick) begin
                if (next_position == '0) begin
                    shift_register <= transmit_words[line][next_slot];
                end else begin
                    shift_register <= {shift_register[SLOT_BITS-2:0], 1'b0};
                end
            end
        end
        assign serial_out[line] = shift_register[SLOT_BITS-1];
    end

    //----------------------------------------------------------------
    // The lines in: the line's bit into a shift register at the receive
    // phase, and the register into the slot's word at the boundary after
    // the slot's last bit
    //----------------------------------------------------------------
    wire receive = phase == PHASE_W'(RECEIVE_PHASE - 1);
    wire store   = bit_tick && position == LAST_POSITION;

    for (genvar line = 0; line < RECEIVE_LINES; line++) begin : g_receive
        logic [SLOT_BITS-1:0] shift_register;
        always_ff @(posedge clk) begin
            if (receive) begin
                shift_register <= {shift_register[SLOT_BITS-2:0], serial_in[line]};
            end
            if (store) begin
                received_words[line][slot] <= shift_register;
            end
        end
    end

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            received_strobe <= 1'b0;
        end else begin
            received_strobe <= store && slot == LAST_SLOT;
        end
    end

endmodule
`default_nettype wire

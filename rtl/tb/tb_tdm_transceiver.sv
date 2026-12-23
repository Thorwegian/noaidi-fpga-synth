// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//------------------------------------------------------------------------
// tb_tdm_transceiver.sv — the TDM bus, as three receivers see it
//
// The transceiver as the bus instantiates it (two lines out, one in, four
// 32-bit slots a line) on the timebase's 48 kHz ticks, its first line out looped
// back to its line in through LAG system clocks of delay, as a sender
// that answers the bit clock late would be. Every word out is a register
// written at the sample tick. Over NFRAMES frames:
//
//   1. the bit clock: every period CLOCKS_PER_BIT system clocks, half of
//      them high
//   2. the edges: the lines out and the word select move only where the
//      bit clock falls, and the word select falls with the sample tick
//   3. the frame, read at the bit clock's rising edges by a decoder of the
//      bench's own: FRAME_BITS bit clocks between two falls of the word
//      select, its rise half a frame in, every slot's MSB one bit clock
//      after the slot before ends and slot 0's one after the fall, and
//      every slot of both lines the word of the tick the frame began at,
//      frame after frame with no tick skipped
//   4. the line in: at every received_strobe the four words are the first
//      line's of the frame before, a strobe a sample, and they hold still
//      for a slot's length from it
//   5. the witness: i2s_rx, the I2S receiver, on the first line reads
//      slot 0 as its left word and slot SLOTS/2 as its right, both of one
//      frame: the line is I2S to a receiver that knows no slots
//
// The words: the two's-complement extremes, ±1 and zero walking through
// the slots from tick to tick, and a counter under the slot's own number
// in the rest, so no two words of a frame are alike and a slot or a line
// taken for another shows.
//------------------------------------------------------------------------
`timescale 1ns / 1ps
`default_nettype none
module tb_tdm_transceiver;

    logic clk = 0;
    logic rst_n = 1;  // driven to 0 at time 0: a real falling edge for the async resets
    always #5 clk = ~clk;    // ratios are all internal; absolute rate is moot

    localparam int SLOTS = 4, SLOT_BITS = 32, TRANSMIT_LINES = 2, RECEIVE_LINES = 1;
    localparam int CLOCKS_PER_BIT   = 2 * synth_pkg::CELL_DIV;            // the 48 kHz cell
    localparam int CLOCKS_PER_FRAME = 2 * synth_pkg::CYCLES_PER_SAMPLE;   // the 48 kHz sample
    localparam int FRAME_BITS     = SLOTS * SLOT_BITS;
    localparam int NFRAMES        = 200;
    localparam int SETTLE         = 3;     // frames before every register on the bus is the bus's own
    localparam int LAG            = 2;     // system clocks from the line out to the line in

    logic sample_tick, cell_tick;
    timebase u_timebase (
        .clk(clk), .rst_n(rst_n),
        .sample_tick(), .cell_tick(), .slot(),
        .slot_issue(), .sample_tick48(sample_tick), .cell_tick48(cell_tick), .sample_tick24()
    );

    // ---- the words, a new set at every tick ------------------------------
    function automatic logic [SLOT_BITS-1:0] word_of(input integer n, input integer line, input integer slot);
        case ((n + line * SLOTS + slot) % 8)
            0: word_of = 32'h7FFFFFFF;        // the positive extreme
            1: word_of = 32'h80000000;        // the negative extreme
            2: word_of = 32'h00000001;
            3: word_of = 32'hFFFFFFFF;        // -1
            4: word_of = 32'h00000000;
            default: word_of = {8'(line * SLOTS + slot + 1), 24'(n * 24'h01357 + 24'h100)};
        endcase
    endfunction

    // Registers written at the sample tick: from tick n to the next they
    // hold tick n's words, which the frame that begins at tick n carries.
    logic [TRANSMIT_LINES-1:0][SLOTS-1:0][SLOT_BITS-1:0] transmit_words = '0;
    integer tick_n = 0;      // ticks seen since reset
    always_ff @(posedge clk) begin
        if (rst_n && sample_tick) begin
            tick_n <= tick_n + 1;
            for (int line = 0; line < TRANSMIT_LINES; line++) begin
                for (int slot = 0; slot < SLOTS; slot++) begin
                    transmit_words[line][slot] <= word_of(tick_n + 1, line, slot);
                end
            end
        end
    end

    // ---- the bus ---------------------------------------------------------
    wire                                               bit_clock, word_select, received_strobe;
    wire [TRANSMIT_LINES-1:0]                          serial_out;
    wire [RECEIVE_LINES-1:0]                           serial_in;
    wire [RECEIVE_LINES-1:0][SLOTS-1:0][SLOT_BITS-1:0] received_words;

    tdm_transceiver #(
        .SLOTS(SLOTS), .SLOT_BITS(SLOT_BITS), .TRANSMIT_LINES(TRANSMIT_LINES), .RECEIVE_LINES(RECEIVE_LINES),
        .CLOCKS_PER_BIT(CLOCKS_PER_BIT), .CLOCKS_PER_FRAME(CLOCKS_PER_FRAME)
    ) u_bus (
        .clk(clk), .rst_n(rst_n), .sample_tick(sample_tick), .bit_tick(cell_tick),
        .transmit_words(transmit_words), .received_words(received_words), .received_strobe(received_strobe),
        .bit_clock(bit_clock), .word_select(word_select), .serial_out(serial_out), .serial_in(serial_in)
    );

    logic [LAG-1:0] lagging = '0;
    always_ff @(posedge clk) lagging <= LAG'({lagging, serial_out[0]});
    assign serial_in[0] = lagging[LAG-1];

    wire signed [SLOT_BITS-1:0] witness_left, witness_right;
    wire                        witness_valid;
    i2s_rx #(.BITS(SLOT_BITS)) u_witness (
        .sck(bit_clock), .ws(word_select), .sd(serial_out[0]),
        .data_left(witness_left), .data_right(witness_right), .data_valid(witness_valid)
    );

    // ---- the checks, in the system clock's domain ------------------------
    integer errors = 0;

    logic                      bit_clock_q = 0, word_select_q = 0, tick_q = 0, witness_valid_q = 0;
    logic [TRANSMIT_LINES-1:0] serial_out_q = '0;
    wire                       bit_clock_rose = bit_clock && !bit_clock_q;
    wire                       bit_clock_fell = !bit_clock && bit_clock_q;

    integer period_clocks = 0, high_clocks = 0, periods = 0;

    // the decoder: rising edges since the word select was seen to fall,
    // -1 before the first; the frame that began there
    integer                rising_edge   = -1;
    logic                  select_seen   = 0;
    integer                decoded_frame = -1;
    integer                frames_decoded = 0;
    logic [SLOT_BITS-1:0]  decoder [TRANSMIT_LINES];
    logic [SLOT_BITS-1:0]  decoder_next [TRANSMIT_LINES];

    // the line in
    integer received_frame = -1, frames_received = 0, since_strobe = 0;

    // the witness
    integer witness_frame = -1, frames_witnessed = 0;

    task automatic check_slot(input integer frame, input integer slot);
        if (frame >= SETTLE) begin
            for (int line = 0; line < TRANSMIT_LINES; line++) begin
                if (decoder_next[line] !== word_of(frame, line, slot)) begin
                    $display("FAIL frame %0d, line %0d, slot %0d: %h on the line, expect %h",
                             frame, line, slot, decoder_next[line], word_of(frame, line, slot));
                    errors++;
                end
            end
        end
    endtask

    always @(posedge clk) begin
        bit_clock_q     <= bit_clock;
        word_select_q   <= word_select;
        serial_out_q    <= serial_out;
        tick_q          <= sample_tick;
        witness_valid_q <= rst_n && witness_valid;

        if (rst_n && decoded_frame >= SETTLE) begin
            // 2. the edges
            if ((serial_out !== serial_out_q || word_select !== word_select_q) && !bit_clock_fell) begin
                $display("FAIL edges: a line or the word select moved where the bit clock did not fall");
                errors++;
            end
            if (word_select_q && !word_select && !tick_q) begin
                $display("FAIL edges: the word select fell away from the sample tick");
                errors++;
            end
        end

        // 1. the bit clock
        period_clocks <= period_clocks + 1;
        high_clocks   <= high_clocks + (bit_clock ? 1 : 0);
        if (rst_n && bit_clock_rose) begin
            if (periods > 0 && (period_clocks != CLOCKS_PER_BIT || high_clocks != CLOCKS_PER_BIT / 2)) begin
                $display("FAIL bit clock: a period of %0d system clocks, %0d high (expect %0d, %0d)",
                         period_clocks, high_clocks, CLOCKS_PER_BIT, CLOCKS_PER_BIT / 2);
                errors++;
            end
            periods       <= periods + 1;
            period_clocks <= 1;
            high_clocks   <= 1;

            // 3. the frame
            for (int line = 0; line < TRANSMIT_LINES; line++) begin
                decoder_next[line] = {decoder[line][SLOT_BITS-2:0], serial_out[line]};
                decoder[line]     <= decoder_next[line];
            end
            select_seen <= word_select;
            if (select_seen && !word_select) begin
                // the fall: this edge reads the LSB of the last slot of the frame before
                if (rising_edge >= 0 && rising_edge != FRAME_BITS) begin
                    $display("FAIL frame %0d: %0d bit clocks long (expect %0d)", decoded_frame, rising_edge, FRAME_BITS);
                    errors++;
                end
                if (decoded_frame >= 0) begin
                    check_slot(decoded_frame, SLOTS - 1);
                    if (tick_n != decoded_frame + 1) begin
                        $display("FAIL frame: tick %0d's follows tick %0d's", tick_n, decoded_frame);
                        errors++;
                    end
                    if (decoded_frame >= SETTLE) frames_decoded <= frames_decoded + 1;
                end
                decoded_frame <= tick_n;
                rising_edge   <= 1;
            end else if (rising_edge >= 1) begin
                if (!select_seen && word_select && rising_edge != FRAME_BITS / 2) begin
                    $display("FAIL frame %0d: the word select rose at bit clock %0d (expect %0d)",
                             decoded_frame, rising_edge, FRAME_BITS / 2);
                    errors++;
                end
                if (rising_edge % SLOT_BITS == 0) check_slot(decoded_frame, rising_edge / SLOT_BITS - 1);
                rising_edge <= rising_edge + 1;
            end
        end

        // 4. the line in
        since_strobe <= since_strobe + 1;
        if (rst_n && received_strobe) begin
            if (received_frame >= 0 && since_strobe != CLOCKS_PER_FRAME) begin
                $display("FAIL line in: %0d system clocks between two strobes (expect %0d)",
                         since_strobe, CLOCKS_PER_FRAME);
                errors++;
            end
            since_strobe   <= 1;
            received_frame <= tick_n - 1;
            if (tick_n - 1 >= SETTLE) frames_received <= frames_received + 1;
        end
        if (rst_n && (received_strobe ? tick_n - 1 >= SETTLE
                                      : received_frame >= SETTLE && since_strobe < SLOT_BITS * CLOCKS_PER_BIT)) begin
            integer frame;
            frame = received_strobe ? tick_n - 1 : received_frame;
            for (int slot = 0; slot < SLOTS; slot++) begin
                if (received_words[0][slot] !== word_of(frame, 0, slot)) begin
                    $display("FAIL line in: frame %0d, slot %0d: %h received %0d system clocks after the strobe, expect %h",
                             frame, slot, received_words[0][slot], received_strobe ? 0 : since_strobe, word_of(frame, 0, slot));
                    errors++;
                end
            end
        end

        // 5. the witness
        if (rst_n && witness_valid && !witness_valid_q) begin
            integer frame;
            frame = -1;
            for (int back = 0; back <= 3; back++) begin
                if (tick_n - back >= 0 && word_of(tick_n - back, 0, 0) === witness_left) frame = tick_n - back;
            end
            if (tick_n > SETTLE + 3) begin
                if (frame < 0) begin
                    $display("FAIL witness: its left word %h is slot 0 of no recent frame (tick %0d now)", witness_left, tick_n);
                    errors++;
                end else begin
                    if (witness_right !== word_of(frame, 0, SLOTS / 2)) begin
                        $display("FAIL witness: frame %0d, its right word %h, expect slot %0d's %h",
                                 frame, witness_right, SLOTS / 2, word_of(frame, 0, SLOTS / 2));
                        errors++;
                    end
                    if (witness_frame >= 0 && frame != witness_frame + 1) begin
                        $display("FAIL witness: frame %0d follows frame %0d", frame, witness_frame);
                        errors++;
                    end
                    frames_witnessed <= frames_witnessed + 1;
                end
                witness_frame <= frame;
            end
        end
    end

    initial begin
        rst_n = 0;
        repeat (8) @(posedge clk);
        @(negedge clk);
        rst_n = 1;

        wait (frames_decoded >= NFRAMES && frames_received >= NFRAMES && frames_witnessed >= NFRAMES);
        @(posedge clk);
        $display("");
        $display("%0d frames on %0d lines out, %0d slots of %0d bits; %0d frames in over the loop, %0d system clocks late; %0d frames by the I2S receiver",
                 frames_decoded, TRANSMIT_LINES, SLOTS, SLOT_BITS, frames_received, LAG, frames_witnessed);
        if (errors == 0) $display("ALL PASS");
        else             $display("%0d FAILURE(S)", errors);
        $finish;
    end

    initial begin
        #((NFRAMES + 20) * CLOCKS_PER_FRAME * 10 * 2);
        $display("TIMEOUT: %0d frames decoded, %0d received, %0d by the I2S receiver", frames_decoded, frames_received, frames_witnessed);
        $finish;
    end

endmodule
`default_nettype wire

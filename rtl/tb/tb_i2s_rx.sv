// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//------------------------------------------------------------------------
// tb_i2s_rx.sv — the I2S receiver on the transmitter's bus
//
// The two blocks of the I2S bus specification's figures joined by their
// three lines, as a receiver and a transmitter are on a board: i2s_tx
// drives the bit clock, the word select and the data from the timebase's
// sample_tick, as top.sv wires it, and i2s_rx takes all three. The bench
// reads the receiver's outputs in the system clock's domain and checks,
// over NFRAMES frames:
//
//   1. the frame: at every rise of data_valid the left and the right word
//      are the pair one sample_tick latched into the transmitter, and the
//      pair of the tick after the frame before: no sample skipped, none
//      received twice, no half of one frame beside a half of another
//   2. the window: both words hold still for as long as data_valid is
//      high, which is VALID_BCLKS bit clocks of every frame
//   3. the delay: a frame is out of the receiver within two samples of
//      the tick that latched it
//
// The words: a counter in the left channel; the two's-complement
// extremes, ±1, zero and the counter's negative in the right, so the
// sign, the MSB and the LSB all cross the bus.
//------------------------------------------------------------------------
`timescale 1ns / 1ps
`default_nettype none
module tb_i2s_rx;

    logic clk = 0;
    logic rst_n = 1;  // driven to 0 at time 0: a real falling edge for the async resets
    always #5 clk = ~clk;    // ratios are all internal; absolute rate is moot

    localparam integer BCLK_DIV = 12, BCLK_PER_WS = 64, BITS = 24;
    localparam integer NFRAMES     = 300;
    localparam integer SETTLE      = 3;                       // frames before the receiver's registers are all its own
    localparam integer VALID_BCLKS = BCLK_PER_WS / 2 - 2;     // the left half, less WSD's two delays
    localparam integer MAX_DELAY   = 2;                       // samples from the tick to the frame

    logic       sample_tick;
    timebase u_timebase (
        .clk(clk), .rst_n(rst_n),
        .sample_tick(sample_tick), .slot(),
        .slot_issue(), .cell_tick(), .sample_tick48(), .cell_tick48(), .sample_tick24()
    );

    // ---- the words, a new pair at every tick ----------------------------
    function automatic logic signed [BITS-1:0] left_word(input integer n);
        left_word = 24'(n * 24'sh01357 + 24'sh100);
    endfunction
    function automatic logic signed [BITS-1:0] right_word(input integer n);
        case (n % 8)
            0: right_word = 24'sh7FFFFF;        // the positive extreme
            1: right_word = 24'sh800000;        // the negative extreme
            2: right_word = 24'sh000001;
            3: right_word = 24'shFFFFFF;        // -1
            4: right_word = 24'sh000000;
            5: right_word = 24'sh400000;
            6: right_word = 24'shC00000;
            default: right_word = -left_word(n);
        endcase
    endfunction

    // The transmitter latches at a tick the pair driven since the tick
    // before, so the pair of tick n is left_word(n), right_word(n).
    logic signed [BITS-1:0] data_left  = 24'sd0;
    logic signed [BITS-1:0] data_right = 24'sd0;
    integer                 tick_n     = 0;      // ticks seen since reset
    always_ff @(posedge clk) begin
        if (rst_n && sample_tick) begin
            data_left  <= left_word(tick_n + 1);
            data_right <= right_word(tick_n + 1);
            tick_n     <= tick_n + 1;
        end
    end

    // ---- the bus --------------------------------------------------------
    wire sck, ws, sd;
    i2s_tx #(.BITS(BITS), .BCLK_DIV(BCLK_DIV), .BCLK_PER_WS(BCLK_PER_WS)) u_tx (
        .sysclk(clk), .rst_n(rst_n), .sample_tick(sample_tick),
        .data_left(data_left), .data_right(data_right),
        .i2s_bclk(sck), .i2s_lrclk(ws), .sd(sd)
    );

    wire signed [BITS-1:0] received_left, received_right;
    wire                   data_valid;
    i2s_rx #(.BITS(BITS)) u_rx (
        .sck(sck), .ws(ws), .sd(sd),
        .data_left(received_left), .data_right(received_right), .data_valid(data_valid)
    );

    // ---- the reader, in the system clock's domain ------------------------
    integer errors        = 0;
    integer frames_seen   = 0;       // rises of data_valid since reset
    integer frames_done   = 0;       // of them checked
    integer frame_n       = -1;      // the tick whose pair the last frame was
    integer valid_sysclks = 0;       // data_valid high, this frame
    integer worst_delay   = 0;
    logic   valid_q       = 0;
    logic signed [BITS-1:0] frame_left, frame_right;

    // the tick whose left word this is, among the last few: -1 if none
    function automatic integer tick_of(input logic signed [BITS-1:0] left);
        tick_of = -1;
        for (int back = 0; back <= MAX_DELAY + 1; back++) begin
            if (tick_n - back >= 0 && left_word(tick_n - back) === left) tick_of = tick_n - back;
        end
    endfunction

    always @(posedge clk) begin
        valid_q <= rst_n && data_valid;
        if (rst_n && data_valid && !valid_q) begin
            // 1. a frame
            frames_seen <= frames_seen + 1;
            frame_left  <= received_left;
            frame_right <= received_right;
            valid_sysclks <= 1;
            if (frames_seen >= SETTLE) begin
                integer n;
                n = tick_of(received_left);
                if (n < 0) begin
                    $display("FAIL left word: %h is no recent tick's (tick %0d now)", received_left, tick_n);
                    errors++;
                end else begin
                    if (received_right !== right_word(n)) begin
                        $display("FAIL right word: got %h, expect %h (tick %0d)", received_right, right_word(n), n);
                        errors++;
                    end
                    if (frame_n >= 0 && n != frame_n + 1) begin
                        $display("FAIL frame: tick %0d follows tick %0d", n, frame_n);
                        errors++;
                    end
                    // 3. the delay
                    if (tick_n - n > MAX_DELAY) begin
                        $display("FAIL delay: tick %0d's frame is out at tick %0d", n, tick_n);
                        errors++;
                    end
                    if (tick_n - n > worst_delay) worst_delay <= tick_n - n;
                    frame_n <= n;
                end
                frames_done <= frames_done + 1;
            end
        end else if (rst_n && data_valid) begin
            // 2. the window: the words hold still
            valid_sysclks <= valid_sysclks + 1;
            if (frames_seen > SETTLE && (received_left !== frame_left || received_right !== frame_right)) begin
                $display("FAIL window: a word moved while data_valid was high (frame of tick %0d)", frame_n);
                errors++;
            end
        end else if (rst_n && valid_q && frames_seen > SETTLE) begin
            // 2. the window's length, at its end
            if (valid_sysclks != VALID_BCLKS * BCLK_DIV) begin
                $display("FAIL window: data_valid high for %0d sysclks (expect %0d)", valid_sysclks, VALID_BCLKS * BCLK_DIV);
                errors++;
            end
        end
    end

    initial begin
        rst_n = 0;
        repeat (8) @(posedge clk);
        @(negedge clk);
        rst_n = 1;

        wait (frames_done == NFRAMES);
        @(posedge clk);
        $display("");
        $display("%0d frames received: both words of one tick, a tick a frame, at most %0d sample(s) after it; data_valid for %0d of %0d bit clocks",
                 NFRAMES, worst_delay, VALID_BCLKS, BCLK_PER_WS);
        if (errors == 0) $display("ALL PASS");
        else             $display("%0d FAILURE(S)", errors);
        $finish;
    end

    initial begin
        #(NFRAMES * 768 * 10 * 2);
        $display("TIMEOUT: only %0d frames received", frames_done);
        $finish;
    end

endmodule
`default_nettype wire

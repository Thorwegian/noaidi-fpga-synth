//--------------------------------------------------------------------
// top.sv — Noaidi Flex Synthesizer Top Level
// Tang Nano 20K — GW2AR-LV18QN88C8/I7
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The second revision, built up issue by issue. This top carries
// the link and the pipe and the CSP's memories under the row rule:
// the SPI control plane in nines, the test tone, the S/PDIF data
// stream on the 48 kHz output, and IMEM, the decode ROM, the write FIFO,
// DMEM and the pass with its write window and probe; the core;
// the sink area, the partial pipeline and the output; and the
// TDM bus to the ESP32, which carries the output and the effects sends
// there and the effects return back.
//
// Timing: timebase.sv owns every timebase — the sample boundary
//         (768 sysclk = 1 sample), the S/PDIF cell boundary
//         (6 sysclk = 1 cell), and their half-rate 48 kHz
//         counterparts — all counted from one reset.
// Clock:  sysclk = MS5351 CLK0 on pkg pin 10, 73.728 MHz = 768×96 kHz
//         (per-board setup: pll_clk O0=73728K -s on the BL616). The
//         clock is the audio timebase: 1536 cycles a 48 kHz sample (the CSP's pass is two of them, 3072), and
//         the S/PDIF bit clock is sysclk / 6.
//--------------------------------------------------------------------
`default_nettype none
module top (
    input  logic        sysclk,
    input  logic        rst,

    output logic [5:0]  led,

    input  logic        sclk,
    input  logic        cs,
    input  logic        mosi,
    output logic        miso,

    output logic        i2s_bclk,
    output logic        i2s_lrclk,
    output logic        i2s_data,

    output logic        spdif_out,
    output logic        spdif48_out,

    output logic        tdm_bck,
    output logic        tdm_ws,
    output logic [1:0]  tdm_apu_d,
    input  logic        tdm_esp_d0
);

    wire rst_n = ~rst;

    //----------------------------------------------------------------
    // Timebase — the single source of sample and slot timing
    //----------------------------------------------------------------
    logic       sample_tick, slot_issue, cell_tick;
    logic       sample_tick48, cell_tick48;
    logic       sample_tick24;                  // the CSP's pass: every fourth sample
    logic [9:0] slot;

    timebase u_timebase (
        .clk           (sysclk),
        .rst_n         (rst_n),
        .sample_tick   (sample_tick),
        .slot_issue    (slot_issue),
        .cell_tick     (cell_tick),
        .sample_tick48 (sample_tick48),
        .cell_tick48   (cell_tick48),
        .sample_tick24 (sample_tick24),
        .slot          (slot)
    );

    //----------------------------------------------------------------
    // CTRL's levels and the probe's address, from the SPI clock into the
    // system clock: single bits through two flip-flops each; the probe
    // address is quasi-static and read a pass later.
    //----------------------------------------------------------------
    logic       csp_held_sclk, test_tone_sclk, data_stream_sclk;
    logic [synth_pkg::STREAM_SOURCE_W-1:0] stream_source_sclk;
    logic [synth_pkg::MONITOR_W-1:0]       monitor_sclk;
    logic [csp_pkg::ADDRESS_W-1:0]  probe_address_sclk;
    logic [csp_pkg::ADDRESS_W-1:0]  trap_address_sclk, trap_address_meta, trap_address_sync;   // the write trap
    logic [synth_pkg::SPI_DWORD_W-1:0] trap_capture;
    logic       csp_held_meta, csp_held_sync;
    logic       test_tone_meta, test_tone_sync;
    logic       data_stream_meta, data_stream_sync;
    logic [synth_pkg::STREAM_SOURCE_W-1:0] stream_source_meta, stream_source_sync;
    logic [synth_pkg::MONITOR_W-1:0]       monitor_meta, monitor_sync;
    logic [csp_pkg::ADDRESS_W-1:0]  probe_address_meta, probe_address_sync;
    always_ff @(posedge sysclk or negedge rst_n)
        if (!rst_n) begin
            {csp_held_meta, csp_held_sync}           <= 2'b11;     // held until released
            {test_tone_meta, test_tone_sync}         <= 2'b00;
            {data_stream_meta, data_stream_sync}     <= 2'b00;
            {stream_source_meta, stream_source_sync} <= '0;
            {monitor_meta, monitor_sync}             <= {2{synth_pkg::MONITOR_MIX}};
            {probe_address_meta, probe_address_sync} <= '0;
            {trap_address_meta, trap_address_sync}   <= '0;
        end else begin
            {csp_held_meta, csp_held_sync}           <= {csp_held_sclk, csp_held_meta};
            {test_tone_meta, test_tone_sync}         <= {test_tone_sclk, test_tone_meta};
            {data_stream_meta, data_stream_sync}     <= {data_stream_sclk, data_stream_meta};
            {stream_source_meta, stream_source_sync} <= {stream_source_sclk, stream_source_meta};
            {monitor_meta, monitor_sync}             <= {monitor_sclk, monitor_meta};
            {probe_address_meta, probe_address_sync} <= {probe_address_sclk, probe_address_meta};
            {trap_address_meta, trap_address_sync}   <= {trap_address_sclk, trap_address_meta};
        end

    //----------------------------------------------------------------
    // The CSP's memories (rtl/csp): IMEM and the decode ROM loaded over
    // the SPI clock while the CSP is held, the write FIFO from the door,
    // DMEM written by the pass's window and read by the probe.
    //----------------------------------------------------------------
    logic                               fifo_write_enable, fifo_swap, fifo_full;
    logic [synth_pkg::SPI_DWORD_W-1:0]              fifo_write_dword;
    logic [15:0]                        fifo_dropped;
    logic                               fifo_pop, fifo_committed, fifo_head_valid;
    logic [synth_pkg::SPI_DWORD_W-1:0]              fifo_head_dword;
    logic [csp_pkg::FIFO_POINTER_W-1:0] fifo_read_gray;

    csp_write_fifo u_fifo (
        .sclk              (sclk),
        .sclk_reset_n      (rst_n),
        .write_enable      (fifo_write_enable),
        .write_dword        (fifo_write_dword),
        .swap              (fifo_swap),
        .full              (fifo_full),
        .dropped           (fifo_dropped),
        .clk               (sysclk),
        .reset_n           (rst_n),
        .pop               (fifo_pop),
        .committed         (fifo_committed),
        .head_valid        (fifo_head_valid),
        .head_dword         (fifo_head_dword),
        .read_pointer_gray (fifo_read_gray)
    );

    logic                              imem_load_enable, imem_upper;
    logic [csp_pkg::PROGRAM_W-1:0]     imem_row, fetch_next;
    logic [synth_pkg::SPI_DWORD_W-1:0]             imem_load_dword, imem_read_dword;
    logic [csp_pkg::ROW_W-1:0]         fetch_row;

    csp_imem u_imem (
        .sclk          (sclk),
        .load_enable   (imem_load_enable),
        .load_row      (imem_row),
        .load_upper    (imem_upper),
        .load_dword     (imem_load_dword),
        .read_row      (imem_row),
        .read_upper    (imem_upper),
        .read_dword     (imem_read_dword),
        .clk           (sysclk),
        .fetch_next (fetch_next),
        .fetch_row     (fetch_row)
    );

    logic                              rom_load_enable;
    logic [csp_pkg::ROM_ADDRESS_W-1:0] rom_row;
    logic [csp_pkg::ROM_ADDRESS_W-1:0] rom_op;
    logic [csp_pkg::ROM_W-1:0]         rom_load_word, rom_read_word, control_word;

    csp_decode_rom u_rom (
        .sclk         (sclk),
        .load_enable  (rom_load_enable),
        .load_row     (rom_row),
        .load_word    (rom_load_word),
        .read_row     (rom_row),
        .read_word    (rom_read_word),
        .clk          (sysclk),
        .op           (rom_op),
        .control_word (control_word)
    );

    logic [csp_pkg::CYCLE_W-1:0] cycle;
    logic [31:0]                 pass_counter;
    logic [csp_pkg::DWORD_W-1:0]  probe_pair;
    logic [csp_pkg::ADDRESS_W-1:0] probe_register;    // the register the pair was read at
    // the stream's dump source walks DMEM's two files: the probe takes every register in turn,
    // moving on only when the stream's word two samples on will carry it (not a header's)
    wire probe_sweep = data_stream_sync && stream_source_sync == synth_pkg::STREAM_SOURCE_DUMP;
    logic stream_carries_in_two;
    wire probe_step  = probe_sweep && stream_carries_in_two;
    logic                        sink_write_enable, sink_write_both;
    logic [csp_pkg::SINK_WORD_W-1:0] sink_write_address;
    logic [csp_pkg::WORD_W-1:0]  sink_write_data;

    // the CSP: the core, DMEM's three copies and the pass (the sinks' writes wait for the write window)
    csp u_csp (
        .clk                (sysclk),
        .reset_n            (rst_n),
        .pass_start         (sample_tick24),
        .held               (csp_held_sync),
        .fetch_next      (fetch_next),
        .fetch_row          (fetch_row),
        .rom_op             (rom_op),
        .control_word       (control_word),
        .fifo_pop           (fifo_pop),
        .fifo_committed     (fifo_committed),
        .fifo_head_valid    (fifo_head_valid),
        .fifo_head_dword    (fifo_head_dword),
        .probe_address      (probe_address_sync),
        .trap_address       (trap_address_sync),
        .trap_capture       (trap_capture),
        .probe_sweep        (probe_sweep),
        .probe_step         (probe_step),
        .probe_pair         (probe_pair),
        .probe_register     (probe_register),
        .cycle              (cycle),
        .pass_counter       (pass_counter),
        .sink_write_enable  (sink_write_enable),
        .sink_write_both    (sink_write_both),
        .sink_write_address (sink_write_address),
        .sink_write_data    (sink_write_data)
    );

    //----------------------------------------------------------------
    // The sink area: what the pass published, the pages flipping
    // with the pass, read by the partial pipeline through its pointers
    //----------------------------------------------------------------
    // the partial pipeline's six read ports; the data stream's view of the sink word at the
    // probe address's low ten bits, as the partials would read it, is read by the
    // pipeline in its last port's idle clocks
    logic [synth_pkg::SINK_READ_PORTS-1:0][csp_pkg::SINK_WORD_W-1:0] sink_read_address;
    logic [synth_pkg::SINK_READ_PORTS-1:0][csp_pkg::WORD_W-1:0]      sink_read_data;
    logic [csp_pkg::WORD_W-1:0] probe_sink_word;

    // the partial pipeline's pointers from the bus (sclk domain, an entry at a time), its
    // note-on stroke (sclk domain, {toggle, voice}; the pipeline takes it through two flops),
    // its mix out
    logic        pointer_write_enable;
    logic [7:0]  pointer_write_index;
    logic [synth_pkg::POINTER_ENTRY_W-1:0] pointer_write_data;
    logic [synth_pkg::STROKE_W-1:0]        note_stroke_sclk;
    logic signed [25:0] mix_left, mix_right;         // Q4.14 + guard: the raw sum
    logic signed [synth_pkg::SENDS-1:0][synth_pkg::SUM_W-1:0] send_left, send_right;   // the effects sends' sums, Q18.14
    logic signed [23:0] sample_left, sample_right;   // Q0.24: the limited mix, or the sum the monitor names
    logic signed [synth_pkg::SUM_W-1:0] return_left, return_right;   // the effects return from the bus, Q18.14
    localparam int WORD_W = 32;
    logic signed [1:0][WORD_W-1:0] playback_48;   // the sound card's pair, the output's format
    wire signed [15:0] playback_left_sample  = playback_48[0][WORD_W-1 -: 16];
    wire signed [15:0] playback_right_sample = playback_48[1][WORD_W-1 -: 16];
    logic signed [1:0][15:0] playback_48_previous, playback_48_current;
    logic signed [15:0] playback_48_left;   // left held one frame to meet the right's slot
    logic signed [1:0][23:0] playback_96;   // 24-bit samples at 96 kHz
    logic [1:0] playback_prime;
    logic [18:0] master_gain;                        // the master limiter's applied gain, UQ0.18

    csp_sink_area u_sink_area (
        .clk           (sysclk),
        .reset_n       (rst_n),
        .write_enable  (sink_write_enable),
        .write_both    (sink_write_both),
        .write_address (sink_write_address),
        .write_data    (sink_write_data),
        .pass_start    (sample_tick24),
        .read_address  (sink_read_address),
        .read_data     (sink_read_data)
    );

    //----------------------------------------------------------------
    // The 256-partial pipeline: its pointers and its note-on stroke from
    // the bus, its words from the sink area, its mix out
    //----------------------------------------------------------------
    partial_pipeline u_partial_pipeline (
        .clk                  (sysclk),
        .rst_n                (rst_n),
        .slot                 (slot),
        .slot_issue           (slot_issue),
        .sample_tick          (sample_tick),
        .sclk                 (sclk),
        .pointer_write_enable (pointer_write_enable),
        .pointer_write_index  (pointer_write_index),
        .pointer_write_data   (pointer_write_data),
        .note_stroke          (note_stroke_sclk),
        .sink_read_address    (sink_read_address),
        .sink_read_data       (sink_read_data),
        .probe_address        (probe_address_sync[csp_pkg::SINK_WORD_W-1:0]),
        .probe_word           (probe_sink_word),
        .mix_left             (mix_left),
        .mix_right            (mix_right),
        .send_left            (send_left),
        .send_right           (send_right)
    );

    //----------------------------------------------------------------
    // The post-mix chain: the output low-pass on the voices' mix
    // (output_lpf.sv: one-pole 6 dB/oct, corner ≈ 2 kHz, settling to
    // exact zero on silence), then the effects return joins at the
    // master limiter's input, then the limiter with the output clip
    // (master_limiter.sv), each taking and publishing a stereo sample
    // at the tick. The limiter is last, so its ceiling holds at the
    // outputs.
    //
    // The return has the sends' format (Q18.14); the mix is Q4.14 +
    // guard, the same 14 fraction bits, before the low-pass and after
    // it, so the two add as they stand and the limiter clamps the sum
    // with the dry mix. The sum is registered at the tick, so the add
    // and the clamp end in a flop of their own and not in the limiter's
    // multiplier: the low-pass is a sample and the register one more
    // through the post-mix chain for the dry mix, and the return meets
    // the register alone. The return line carries what the ESP32 adds,
    // its effects' output and the USB sound card's playback; the mix is
    // never on it, and the low-pass is not on the return: the ESP32
    // filters its effects itself.
    //
    // The limiter takes its sum as Q12.24, whose step is the step of the
    // outputs' 24-bit word. The sum here has 14 bits of fraction and goes
    // in with ten zeros under them: the place of the bits a finer mix
    // will bring.
    //----------------------------------------------------------------
    logic signed [25:0] filtered_left, filtered_right;
    output_lpf #(.WIDTH(26), .SHIFT(3)) u_lpf_l (.clk (sysclk), .rst_n (rst_n), .tick (sample_tick), .in (mix_left),  .out (filtered_left));
    output_lpf #(.WIDTH(26), .SHIFT(3)) u_lpf_r (.clk (sysclk), .rst_n (rst_n), .tick (sample_tick), .in (mix_right), .out (filtered_right));

    wire signed [synth_pkg::SUM_W:0] mixed_left  = (synth_pkg::SUM_W + 1)'(filtered_left) + (synth_pkg::SUM_W + 1)'(return_left);
    wire signed [synth_pkg::SUM_W:0] mixed_right = (synth_pkg::SUM_W + 1)'(filtered_right) + (synth_pkg::SUM_W + 1)'(return_right);
    logic signed [25:0] master_left, master_right;
    always_ff @(posedge sysclk or negedge rst_n) begin
        if (!rst_n) begin
            master_left  <= '0;
            master_right <= '0;
        end else if (sample_tick) begin
            master_left  <= synth_pkg::limiter_input(mixed_left);
            master_right <= synth_pkg::limiter_input(mixed_right);
        end
    end

    logic signed [23:0] limited_left, limited_right;
    master_limiter u_master_limiter (
        .clk         (sysclk),
        .rst_n       (rst_n),
        .sample_tick (sample_tick),
        .in_left     ({master_left, 10'b0}),
        .in_right    ({master_right, 10'b0}),
        .out_left    (limited_left),
        .out_right   (limited_right),
        .gain_out    (master_gain)
    );

    //----------------------------------------------------------------
    // The sum the outputs carry: the limited mix, or the effects send
    // CTRL names in its place, for the lab: a send has no other way to
    // the ear. A send meets neither the output low-pass nor the master
    // limiter, so it goes round both: the sample's full scale is the sum's 8.0, a partial's own
    // rail, with every bit of the sum's fraction, and it is clipped
    // there. That is sixteen times the mix's full scale, so a send is
    // heard 24 dB under its part in the mix. The effects return, which
    // has a send's format and joins the mix at the limiter's input
    // above, is heard the same way when the monitor names it.
    //----------------------------------------------------------------
    localparam int SEND_OUTPUT_SHIFT = 6;       // Q18.14's 8.0 to Q0.24's 1.0
    localparam int SEND_OUTPUT_W     = synth_pkg::SUM_W + SEND_OUTPUT_SHIFT;
    localparam logic signed [23:0] SAMPLE_MAX = 24'sh7FFFFF;
    localparam logic signed [23:0] SAMPLE_MIN = 24'sh800000;
    function automatic logic signed [23:0] send_sample(input logic signed [synth_pkg::SUM_W-1:0] sum);
        logic signed [SEND_OUTPUT_W-1:0] scaled;
        scaled = SEND_OUTPUT_W'(sum) <<< SEND_OUTPUT_SHIFT;
        if (scaled > SEND_OUTPUT_W'(SAMPLE_MAX)) begin
            send_sample = SAMPLE_MAX;
        end else if (scaled < SEND_OUTPUT_W'(SAMPLE_MIN)) begin
            send_sample = SAMPLE_MIN;
        end else begin
            send_sample = scaled[23:0];
        end
    endfunction

    always_comb begin
        sample_left  = limited_left;
        sample_right = limited_right;
        for (int send = 0; send < synth_pkg::SENDS; send++) begin
            if (monitor_sync == synth_pkg::MONITOR_SEND_1 + synth_pkg::MONITOR_W'(send)) begin
                sample_left  = send_sample(send_left[send]);
                sample_right = send_sample(send_right[send]);
            end
        end
        if (monitor_sync == synth_pkg::MONITOR_RETURN) begin
            sample_left  = send_sample(return_left);
            sample_right = send_sample(return_right);
        end
    end

    //----------------------------------------------------------------
    // Test tone (audio-chain purity check): 1500 Hz sine,
    // 64-sample period at 96 kHz (phase step 2^18 = 262144 EXACTLY),
    // ~0 dBFS (sine LUT peak << 8 = 8388352 of 8388607, −0.0003 dB).
    // Midband deliberately: coupling caps in an analog chain
    // attenuate low tones, and 1500 Hz measures flat. Enabled by
    // CTRL bit 2 (the firmware's SysEx op 0x30); it replaces the mix at both
    // outputs. At 48 kHz capture the tone
    // lands exactly on bin 32 of a 1024-point FFT — coherent, no
    // window, harmonics on exact bins (64, 96, ...).
    //----------------------------------------------------------------
    logic [23:0] tone_phase;
    always_ff @(posedge sysclk or negedge rst_n)
        if (!rst_n)           tone_phase <= '0;
        else if (sample_tick) tone_phase <= tone_phase + 24'd262144;

    // The sine straight from the oscillator's table (block RAM, read on
    // the clock: a clock late against the phase, nothing at 768 clocks
    // a sample). Q2.16 spans ±32767, which fits 16 signed bits exactly,
    // so the concat IS the <<8 with the sign landing at bit 23.
    reg signed [15:0] tone_sine_lut [0:1023];
    initial $readmemh("dsp/sine_lut.hex", tone_sine_lut);
    logic signed [15:0] tone_sine;
    always_ff @(posedge sysclk) tone_sine <= tone_sine_lut[tone_phase[23:14]];
    wire signed [23:0] tone_sample = {tone_sine, 8'b0};

    // Sound-card playback joins the outputs after the limiter: it is not
    // limited and does not enter the capture pair.
    function automatic logic signed [23:0] add_playback(
            input logic signed [23:0] synth,
            input logic signed [23:0] playback);
        logic signed [24:0] sum;
        sum = {synth[23], synth} + {playback[23], playback};
        if (sum[24] != sum[23]) begin
            add_playback = sum[24] ? SAMPLE_MIN : SAMPLE_MAX;
        end else begin
            add_playback = sum[23:0];
        end
    endfunction

    // Linear interpolation from 48 to 96 kHz: the midpoint of two
    // neighbouring 16-bit samples, its sum shifted into the 24-bit sample.
    function automatic logic signed [23:0] average_sample(
            input logic signed [15:0] a,
            input logic signed [15:0] b);
        logic signed [16:0] sum;
        sum = {a[15], a} + {b[15], b};
        average_sample = {sum, 7'b0};
    endfunction

    // The 48 kHz output word carries the 24-bit sample at the top of 32
    // bits with the filter's fraction below; the playback sample fills its
    // 24 bits from the 16-bit sample.
    function automatic logic signed [WORD_W-1:0] add_playback_48(
            input logic signed [WORD_W-1:0] output_word,
            input logic signed [23:0] playback);
        logic signed [23:0] base;
        logic signed [24:0] sum;
        base = output_word[WORD_W-1 -: 24];
        sum = {base[23], base} + {playback[23], playback};
        if (sum[24] != sum[23]) begin
            add_playback_48 = sum[24] ? {24'sh800000, 8'b0} : {24'sh7FFFFF, 8'b0};
        end else begin
            add_playback_48 = {sum[23:0], output_word[7:0]};
        end
    endfunction

    logic signed [23:0] clean_left, clean_right;       // the outputs' pair without playback
    logic signed [23:0] program_left, program_right;   // the outputs' pair with playback
    always_comb begin
        program_left = test_tone_sync ? tone_sample
                                       : add_playback(sample_left, playback_96[0]);
        program_right = test_tone_sync ? tone_sample
                                        : add_playback(sample_right, playback_96[1]);
    end
    always_ff @(posedge sysclk or negedge rst_n) begin
        if (!rst_n) begin
            clean_left  <= '0;
            clean_right <= '0;
        end else if (sample_tick) begin
            clean_left  <= test_tone_sync ? tone_sample : sample_left;
            clean_right <= test_tone_sync ? tone_sample : sample_right;
        end
    end

    // The outputs' pair: the sum above, or the test tone in its place,
    // registered at the tick. The limiter publishes its pair some clocks
    // after the tick, and the resampler takes the words that go down
    // from the second clock after it (halfband_resampler.sv, Schedule),
    // at one clock after a 96 kHz tick and at another after a 48 kHz
    // one: the register holds the pair for the sample, a sample late.
    logic signed [23:0] out_left, out_right;
    always_ff @(posedge sysclk or negedge rst_n) begin
        if (!rst_n) begin
            out_left  <= '0;
            out_right <= '0;
        end else if (sample_tick) begin
            out_left  <= program_left;
            out_right <= program_right;
        end
    end

    //----------------------------------------------------------------
    // 96 kHz S/PDIF transmitter (pin 27, the listening path) and the I2S master
    //----------------------------------------------------------------
    spdif_tx u_spdif (
        .clk         (sysclk),
        .rst_n       (rst_n),
        .sample_tick (sample_tick),
        .cell_tick   (cell_tick),
        .audio_l     (out_left),
        .audio_r     (out_right),
        .spdif_out   (spdif_out)
    );

    i2s_tx #(.BITS(24)) u_i2s_tx (
        .sysclk      (sysclk),
        .rst_n       (rst_n),
        .sample_tick (sample_tick),
        .data_left   (out_left),
        .data_right  (out_right),
        .i2s_bclk    (i2s_bclk),
        .i2s_lrclk   (i2s_lrclk),
        .sd          (i2s_data)
    );

    //----------------------------------------------------------------
    // The 48 kHz side (dsp/halfband_resampler.sv). What leaves the
    // chip at 48 kHz, the output's pair and the sends' pairs, comes
    // down from 96 kHz, and the effects return, which arrives at
    // 48 kHz, goes up to it: all through one 63-tap half-band FIR, flat
    // to 20 kHz and 78 dB down from 28 kHz, on one multiplier. The
    // words are the bus's 32 bits: the output with its 24 bits at the
    // top, a send and the return as their sums stand, Q18.14. A word is
    // one 48 kHz sample on its way, down or up.
    //----------------------------------------------------------------
    localparam int WORDS_DOWN = 2 + 2 * synth_pkg::SENDS;   // the output's pair, then each send's
    localparam int WORDS_UP   = 2;                          // the return's pair

    if (synth_pkg::SUM_W != WORD_W)
        $error("top: a send's sum is a word of the 48 kHz side");

    logic signed [WORDS_DOWN-1:0][WORD_W-1:0] words_96, words_48;
    logic signed [WORDS_UP-1:0][WORD_W-1:0]   return_48, return_96;
    always_comb begin
        words_96[0] = {clean_left, 8'b0};
        words_96[1] = {clean_right, 8'b0};
        for (int send = 0; send < synth_pkg::SENDS; send++) begin
            words_96[2 + 2 * send]     = send_left[send];
            words_96[2 + 2 * send + 1] = send_right[send];
        end
    end

    halfband_resampler #(
        .DOWN   (WORDS_DOWN),
        .UP     (WORDS_UP),
        .WORD_W (WORD_W)
    ) u_resampler (
        .clk           (sysclk),
        .rst_n         (rst_n),
        .sample_tick   (sample_tick),
        .sample_tick48 (sample_tick48),
        .down_in       (words_96),
        .down_out      (words_48),
        .up_in         (return_48),
        .up_out        (return_96)
    );
    assign return_left  = return_96[0];
    assign return_right = return_96[1];

    always_ff @(posedge sysclk or negedge rst_n) begin
        if (!rst_n) begin
            playback_48_previous <= '0;
            playback_48_current  <= '0;
            playback_48_left     <= '0;
            playback_96          <= '0;
            playback_prime       <= '0;
        end else begin
            if (sample_tick48) begin
                playback_48_left <= playback_left_sample;
                if (playback_prime != 2'd3) begin
                    playback_prime       <= playback_prime + 1'b1;
                    playback_48_previous <= '0;
                    playback_48_current  <= '0;
                end else begin
                    playback_48_previous <= playback_48_current;
                    playback_48_current[0] <= playback_48_left;
                    playback_48_current[1] <= playback_right_sample;
                end
            end
            if (sample_tick) begin
                for (int channel = 0; channel < 2; channel++) begin
                    if (playback_prime != 2'd3) begin
                        playback_96[channel] <= '0;
                    end else if (sample_tick48) begin
                        playback_96[channel] <= {playback_48_current[channel], 8'b0};
                    end else begin
                        playback_96[channel] <= average_sample(
                                playback_48_previous[channel],
                                playback_48_current[channel]);
                    end
                end
            end
        end
    end

    // The 48 kHz output path gets the playback raw, after the resampler;
    // the clean pair goes to capture.
    logic signed [WORD_W-1:0] output48_left, output48_right;
    always_comb begin
        output48_left  = add_playback_48(words_48[0], {playback_48_left, 8'b0});
        output48_right = add_playback_48(words_48[1], {playback_right_sample, 8'b0});
    end

    //----------------------------------------------------------------
    // The TDM bus to the ESP32 (tdm/tdm_transceiver.sv): a frame a
    // 48 kHz sample, four 32-bit slots a line, two lines out and one
    // in, this chip making the bit clock (6.144 MHz) and the word
    // select.
    //
    //   slot              0             1             2              3
    //   tdm_apu_d[0]   output left   send 1 left   output right   send 1 right
    //   tdm_apu_d[1]   send 2 left   capture left  send 2 right   capture right
    //   tdm_esp_d0     return left   playback left return right   playback right
    //
    // A stereo pair has its left word in the frame's first half and its
    // right in the second, in the slots an I2S receiver reads, so each
    // line is also an I2S stream of its first pair. The words are the
    // resamplers': the output is the sample the 48 kHz S/PDIF output
    // carries in its top 24 bits, with the filter's own fraction in the 8
    // below; a send is its sum, Q18.14, and the return has the sends'
    // format. The playback pair has the output's format (the sample in the
    // top bits). The capture pair is the limited output without
    // the playback, for the USB sound card's capture.
    //
    // The words out change at the 48 kHz tick and hold for the frame,
    // and the transceiver takes slot 0 a bit after the tick. The return's
    // pair is read at the tick, when slots 0 and 2 are both the frame's
    // that ends there.
    //----------------------------------------------------------------
    localparam int TDM_SLOTS     = 4;
    localparam int TDM_SLOT_BITS = WORD_W;
    localparam int TDM_LINES_OUT = 2;
    localparam int TDM_LINES_IN  = 1;

    if (synth_pkg::SENDS != 2)
        $error("top: the TDM bus's slots are laid out for two sends");

    logic [TDM_LINES_OUT-1:0][TDM_SLOTS-1:0][TDM_SLOT_BITS-1:0] tdm_words_out;
    logic [TDM_LINES_IN-1:0][TDM_SLOTS-1:0][TDM_SLOT_BITS-1:0]  tdm_words_in;
    always_comb begin
        tdm_words_out       = '0;
        tdm_words_out[0][0] = output48_left;
        tdm_words_out[0][1] = words_48[2];
        tdm_words_out[0][2] = output48_right;
        tdm_words_out[0][3] = words_48[3];
        tdm_words_out[1][0] = words_48[4];
        tdm_words_out[1][1] = words_48[0];
        tdm_words_out[1][2] = words_48[5];
        tdm_words_out[1][3] = words_48[1];
    end
    assign return_48[0]   = tdm_words_in[0][0];
    assign return_48[1]   = tdm_words_in[0][2];
    assign playback_48[0] = tdm_words_in[0][1];
    assign playback_48[1] = tdm_words_in[0][3];

    tdm_transceiver #(
        .SLOTS            (TDM_SLOTS),
        .SLOT_BITS        (TDM_SLOT_BITS),
        .TRANSMIT_LINES   (TDM_LINES_OUT),
        .RECEIVE_LINES    (TDM_LINES_IN),
        .CLOCKS_PER_BIT   (2 * synth_pkg::CELL_DIV),
        .CLOCKS_PER_FRAME (2 * synth_pkg::CYCLES_PER_SAMPLE),
        // The return line's sample point: 9 system clocks into the bit
        // (122 of its 163 ns). The ESP32 sends as a slave and its data
        // arrives late: measured with a bit of 6 clocks, the return words
        // read 3 clocks in (41 ns) carried a 1261 Hz disturbance and read
        // 5 clocks in (68 ns) they were clean. So a bit is on the line from
        // about 5 clocks after the bit clock falls until that long after
        // its next fall, 12 clocks on: 9 is well inside both ends.
        .RECEIVE_PHASE    (9)
    ) u_tdm (
        .clk             (sysclk),
        .rst_n           (rst_n),
        .sample_tick     (sample_tick48),
        .bit_tick        (cell_tick48),
        .transmit_words  (tdm_words_out),
        .received_words  (tdm_words_in),
        .received_strobe (),
        .bit_clock       (tdm_bck),
        .word_select     (tdm_ws),
        .serial_out      (tdm_apu_d),
        .serial_in       (tdm_esp_d0)
    );

    //----------------------------------------------------------------
    // 48 kHz S/PDIF — the lab's path: pin 86 feeds the TOSLINK into the
    // lab computer's ICUSBAUDIO7D optical input, whose receiver follows
    // this clock and keeps 16 bits of each channel (measured bit-perfect;
    // the 96 kHz stream on pin 27 is the listening path).
    // Two things can be on it:
    //
    //  - the audio: the resampler's output pair, the top 24 bits of its
    //    words;
    //  - the data stream (CTRL[3]): one 32-bit word a sample, the left
    //    channel's top 16 bits its high half and the right's its low
    //    half, straight onto the transmitter, unfiltered.
    //----------------------------------------------------------------
    wire signed [23:0] dec48_l = output48_left[WORD_W-1 -: 24];
    wire signed [23:0] dec48_r = output48_right[WORD_W-1 -: 24];

    logic [31:0] stream_word;
    logic [15:0] stream_frames;
    spdif_stream u_stream (
        .clk            (sysclk),
        .reset_n        (rst_n),
        .sample_tick    (sample_tick48),
        .source         (stream_source_sync),
        .sample_counter (pass_counter),
        .probe_pair     (probe_pair),
        .probe_register (probe_register),
        .sink_word      (probe_sink_word),
        .mix_left       (sample_left),
        .mix_right      (sample_right),
        .word           (stream_word),
        .frames_sent    (stream_frames),
        .carries_in_two (stream_carries_in_two)
    );

    wire signed [23:0] spdif48_l = data_stream_sync ? {stream_word[31:16], 8'b0} : dec48_l;
    wire signed [23:0] spdif48_r = data_stream_sync ? {stream_word[15:0],  8'b0} : dec48_r;

    spdif_tx #(.CS_FREQ(8'h02)) u_spdif48 (   // 0x02 = 48 kHz
        .clk         (sysclk),
        .rst_n       (rst_n),
        .sample_tick (sample_tick48),
        .cell_tick   (cell_tick48),
        .audio_l     (spdif48_l),
        .audio_r     (spdif48_r),
        .spdif_out   (spdif48_out)
    );

    //----------------------------------------------------------------
    // SPI control plane — the docs/memory_map.md wire protocol in nines.
    // The status dwords cross from the system clock through two flip-flops
    // each; they are not coherent across bits, so a reader takes two reads
    // and compares. The FIFO's own figures are on the SPI clock already.
    //----------------------------------------------------------------
    logic [31:0] passes_meta, passes_sync;
    logic [15:0] frames_meta, frames_sync;
    logic [csp_pkg::DWORD_W-1:0] probe_meta, probe_sync;
    always_ff @(posedge sclk or negedge rst_n)
        if (!rst_n) begin
            {passes_meta, passes_sync} <= '0;
            {frames_meta, frames_sync} <= '0;
            {probe_meta, probe_sync}   <= '0;
        end else begin
            {passes_meta, passes_sync} <= {pass_counter, passes_meta};
            {frames_meta, frames_sync} <= {stream_frames, frames_meta};
            {probe_meta, probe_sync}   <= {probe_pair, probe_meta};
        end

    // The build's own name: rtl/Makefile passes the synthesis's time
    // and the source commit it read; a bench passes neither and builds as
    // zero, which is what a take's reader must treat as unidentified.
`ifndef BUILD_TIME
`define BUILD_TIME 32'd0
`endif
`ifndef BUILD_HASH
`define BUILD_HASH 32'd0
`endif

    logic [synth_pkg::MAP_SYSTEM_DWORDS-synth_pkg::MAP_STORED_DWORDS-1:0][synth_pkg::SPI_DWORD_W-1:0] status;
    always_comb begin
        status = '0;
        status[synth_pkg::MAP_DIAG_PASS    - synth_pkg::MAP_STORED_DWORDS] = synth_pkg::SPI_DWORD_W'(passes_sync);
        status[synth_pkg::MAP_DIAG_QUEUE   - synth_pkg::MAP_STORED_DWORDS] = synth_pkg::SPI_DWORD_W'({fifo_full, fifo_read_gray});
        status[synth_pkg::MAP_DIAG_DROPPED - synth_pkg::MAP_STORED_DWORDS] = synth_pkg::SPI_DWORD_W'(fifo_dropped);
        status[synth_pkg::MAP_DIAG_LIMITER - synth_pkg::MAP_STORED_DWORDS] = synth_pkg::SPI_DWORD_W'(master_gain);
        status[synth_pkg::MAP_PROBE_EVEN   - synth_pkg::MAP_STORED_DWORDS] = synth_pkg::SPI_DWORD_W'(probe_sync[csp_pkg::DWORD_W-1:csp_pkg::WORD_W]);
        status[synth_pkg::MAP_PROBE_ODD    - synth_pkg::MAP_STORED_DWORDS] = synth_pkg::SPI_DWORD_W'(probe_sync[csp_pkg::WORD_W-1:0]);
        status[synth_pkg::MAP_DIAG_STREAM  - synth_pkg::MAP_STORED_DWORDS] = synth_pkg::SPI_DWORD_W'(frames_sync);
        status[synth_pkg::MAP_BUILD_TIME   - synth_pkg::MAP_STORED_DWORDS] = synth_pkg::SPI_DWORD_W'(`BUILD_TIME);
        status[synth_pkg::MAP_BUILD_HASH   - synth_pkg::MAP_STORED_DWORDS] = synth_pkg::SPI_DWORD_W'(`BUILD_HASH);
    end

    spi_bus u_spi (
        .sclk               (sclk),
        .cs                 (cs),
        .mosi               (mosi),
        .miso               (miso),
        .swap               (fifo_swap),
        .csp_held           (csp_held_sclk),
        .test_tone_enable   (test_tone_sclk),
        .data_stream_enable (data_stream_sclk),
        .stream_source      (stream_source_sclk),
        .monitor            (monitor_sclk),
        .probe_address      (probe_address_sclk),
        .trap_address       (trap_address_sclk),
        .trap_capture       (trap_capture),
        .note_stroke        (note_stroke_sclk),
        .status             (status),
        .fifo_write_enable  (fifo_write_enable),
        .fifo_write_dword    (fifo_write_dword),
        .imem_load_enable   (imem_load_enable),
        .imem_row           (imem_row),
        .imem_upper         (imem_upper),
        .imem_load_dword     (imem_load_dword),
        .imem_read_dword     (imem_read_dword),
        .rom_load_enable    (rom_load_enable),
        .rom_row            (rom_row),
        .rom_load_word      (rom_load_word),
        .rom_read_word      (rom_read_word),
        .pointer_write_enable (pointer_write_enable),
        .pointer_write_index  (pointer_write_index),
        .pointer_write_data   (pointer_write_data)
    );

    //----------------------------------------------------------------
    // led[0]: 1 Hz clock-sanity blink, toggled every 48000 sample ticks
    // (0.5 s at 96 kHz). A correct sysclk blinks once a second; a wrong
    // MS5351 setting is visibly off. led[1]: lit while reset is held.
    // led[2]: lit while the data stream is on. led[3]: lit while the CSP
    // is held. Others off.
    //----------------------------------------------------------------
    logic [15:0] blink_div;
    logic        blink;
    always_ff @(posedge sysclk or negedge rst_n)
        if (!rst_n) begin
            blink_div <= '0;
            blink     <= 1'b0;
        end else if (sample_tick) begin
            if (blink_div == 16'd47999) begin
                blink_div <= '0;
                blink     <= ~blink;
            end else begin
                blink_div <= blink_div + 1'b1;
            end
        end

    assign led = {2'b11, ~csp_held_sync, ~data_stream_sync, ~rst, ~blink};

endmodule
`default_nettype wire

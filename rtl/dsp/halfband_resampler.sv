//------------------------------------------------------------------------
// halfband_resampler.sv — every change of rate at the mix, 96 ↔ 48 kHz,
// through one half-band FIR, one multiply at a time
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The chip makes its sound at 96 kHz and its 48 kHz buses carry it at half
// that: what leaves for them comes down by two and what comes back from
// them goes up by two, all of it through the same 63-tap half-band FIR
// (scripts/gen_halfband.py: passband to 20 kHz within 0.001 dB, stopband
// from 28 kHz 78 dB down, every second tap zero and the centre one half).
//
//   down, a word a 48 kHz sample from the 96 kHz words x, n the even sample:
//       y[m]    = Σ_k h[k] · x[n − k],          k = 0 … 62
//   up, two words a 48 kHz sample from the 48 kHz words u:
//       y[2m]   = 2 · Σ_j h[2j]   · u[m − j],   j = 0 … 31
//       y[2m+1] = 2 · Σ_j h[2j+1] · u[m − j],   j = 0 … 30   (= u[m − 15])
//
// The up pair is the filter over u with a zero between its samples, and
// twice it, which keeps the level: the terms that meet a zero are left out.
// Without the filter the pair would be a sample and its repeat, or a
// sample and a mean of two, whose images above 24 kHz are not 78 dB down.
//
// Sized against the primitives: a 48 kHz sample is 1,536 clocks and
// a word is 32 bits, which is two operands of an 18 × 18 multiplier: its
// top 18 bits, and the 14 below them as a number that is never negative.
// The DOWN words take 2 × 63 products each and the UP words 2 × (32 + 31),
// about 1,010 clocks with six down and two up, so ONE multiplier does all
// of it in a run that starts at the 48 kHz tick and is over before the
// next. Every word has its history in the shadow SRAM (shadow_ram.sv): 64
// rows for a word that comes down, 32 for one that goes up. The taps are in
// LUTs (64 × 18 bits). No block RAM.
//
// Schedule. Every 96 kHz sample_tick writes the DOWN words at the write
// pointer, and the sample_tick48 the UP words at theirs. The sample_tick48
// starts the run: the UP words' two outputs each, then the DOWN words, an
// output at a time, the word's top bits and then its low bits, a tap a
// clock. A pipeline (the address, the read's two clocks, the word, the
// operand, the product, the sum) accumulates, and an output's last sum is
// rounded, saturated and kept. The outputs change at the ticks:
//
//   - down_out at the sample_tick48 after the run, and holds for the frame;
//   - up_out at the next 96 kHz tick (y[2m]) and at the sample_tick48 after
//     it (y[2m+1]).
//
// So a word is a 48 kHz sample late on its way down, as on its way up. A
// write and the run never meet on a history: the run reads a DOWN word's 63
// newest rows, and the 96 kHz tick inside the run writes the 64th.
//
// Pins (docs/gowin_oss_notes.md): the multiplier's operands are the
// operand register and the coefficient register, each feeding the
// multiplier alone; its product lands in a register before the adder. A
// history's address pins come from that history's own copy of the run's
// row and of the write pointer, so no address net reaches more than one
// memory's banks.
//
// Only the control registers have a reset: the pointers, the run's
// state, the pipeline's flags and the outputs. The histories have none, so
// the outputs stay silent after a reset until every row a run reads has
// been written since: 33 frames. The rest is plain flip-flops.
//------------------------------------------------------------------------
`default_nettype none
module halfband_resampler #(
    parameter int DOWN             = 6,           // words that come down: 96 kHz in, 48 kHz out
    parameter int UP               = 2,           // words that go up: 48 kHz in, 96 kHz out
    parameter int WORD_W           = 32,
    parameter int CLOCKS_PER_SAMPLE = synth_pkg::CYCLES_PER_SAMPLE
) (
    input  wire                                clk,
    input  wire                                rst_n,
    input  wire                                sample_tick,      // the 96 kHz sample: down_in is the new words
    input  wire                                sample_tick48,    // every other sample_tick: up_in is the new words
    input  wire  signed [DOWN-1:0][WORD_W-1:0] down_in,
    output logic signed [DOWN-1:0][WORD_W-1:0] down_out,
    input  wire  signed [UP-1:0][WORD_W-1:0]   up_in,
    output logic signed [UP-1:0][WORD_W-1:0]   up_out
);

    localparam int TAPS       = 63;
    localparam int TAP_W      = 6;                // 64 coefficient rows
    localparam int OPERAND_W  = 18;               // what the multiplier takes of a word at a time
    localparam int LOW_W      = WORD_W - OPERAND_W;   // the word's bits below its top 18
    localparam int COEF_W     = 18;               // Q1.17
    localparam int PRODUCT_W  = OPERAND_W + COEF_W;
    localparam int ACC_W      = WORD_W + COEF_W + 6;   // 63 terms of a word by a tap, no overflow
    localparam int DOWN_SHIFT = COEF_W - 1;       // the taps' 17 fraction bits
    localparam int UP_SHIFT   = COEF_W - 2;       // and twice the sum
    localparam int DOWN_ROW_W = TAP_W;            // 64 rows: the 63 the run reads and the one the next sample takes
    localparam int UP_ROW_W   = TAP_W - 1;        // 32 rows, the taps that meet a sample
    localparam int SOURCES    = UP + DOWN;        // the histories: the UP words', then the DOWN words'
    localparam int SOURCE_W   = $clog2(SOURCES);
    localparam int OUTPUTS    = 2 * UP + DOWN;    // an UP word's two, y[2m] then y[2m+1], then the DOWN words'
    localparam int OUTPUT_W   = $clog2(OUTPUTS + 1);
    localparam int STAGES     = 7;                // from a tap's issue to its sum
    localparam int WORD_CLOCKS = 2 * TAPS;        // a word's products: two operands by 63 taps, down or up
    localparam int PRIME_FRAMES = (1 << UP_ROW_W) + 1;   // 48 kHz ticks until a run reads only rows written since the reset
    localparam int PRIME_W      = $clog2(PRIME_FRAMES + 1);

    if (LOW_W < 1 || LOW_W >= OPERAND_W)
        $error("halfband_resampler: a word is two operands, its top 18 bits and fewer than 18 below them");
    if (SOURCES * WORD_CLOCKS + STAGES + 4 > 2 * CLOCKS_PER_SAMPLE)
        $error("halfband_resampler: the run is over before the next 48 kHz tick");
    if (UP * WORD_CLOCKS + STAGES + 4 > CLOCKS_PER_SAMPLE)
        $error("halfband_resampler: the UP words' outputs are ready at the 96 kHz tick inside the run");

    function automatic logic is_up(input logic [OUTPUT_W-1:0] index);
        is_up = index < OUTPUT_W'(2 * UP);
    endfunction

    // ---- the coefficients, in LUTs ----
    (* rom_style = "logic", ram_style = "logic" *) logic [COEF_W-1:0] coef_rom [1 << TAP_W];
    initial $readmemh("dsp/halfband_lut.hex", coef_rom);

    // ---- the histories: a shadow RAM a word, each with its own copy of the address pins ----
    logic [DOWN_ROW_W-1:0] down_pointer, down_newest;   // the row the next sample takes, and the newest at the run's start
    logic [UP_ROW_W-1:0]   up_pointer,   up_newest;
    logic [DOWN_ROW_W-1:0] row;                         // the row the run reads: an UP word's is its low bits
    logic [SOURCES-1:0][WORD_W-1:0] history;

    for (genvar source = 0; source < SOURCES; source++) begin : g_history
        if (source < UP) begin : g_up
            logic [UP_ROW_W-1:0] write_address_q, read_address_q;
            (* keep *)
            always_ff @(posedge clk) begin
                write_address_q <= up_pointer;
                read_address_q  <= row[UP_ROW_W-1:0];
            end
            shadow_ram #(.WIDTH (WORD_W), .DEPTH (1 << UP_ROW_W)) u_ram (
                .clk (clk), .write_enable (sample_tick48), .write_address (write_address_q),
                .write_data (up_in[source]), .read_address (read_address_q), .read_data (history[source]));
        end else begin : g_down
            logic [DOWN_ROW_W-1:0] write_address_q, read_address_q;
            (* keep *)
            always_ff @(posedge clk) begin
                write_address_q <= down_pointer;
                read_address_q  <= row;
            end
            shadow_ram #(.WIDTH (WORD_W), .DEPTH (1 << DOWN_ROW_W)) u_ram (
                .clk (clk), .write_enable (sample_tick), .write_address (write_address_q),
                .write_data (down_in[source - UP]), .read_address (read_address_q), .read_data (history[source]));
        end
    end

    // ---- the run: an output at a time, the word's top bits then its low bits, a tap a clock ----
    logic                start;                   // the 48 kHz tick, a clock later: its writes are on their way
    logic                running;
    logic [OUTPUT_W-1:0] index;                   // the output the run is on
    logic                low;                     // 0 the word's top bits, 1 its low bits
    logic [TAP_W-1:0]    tap;

    wire [TAP_W-1:0] step     = is_up(index) ? TAP_W'(2) : TAP_W'(1);   // an UP word meets every second tap
    wire             last_tap = tap >= TAP_W'(TAPS) - step;
    wire             final_tap = last_tap && low;                       // the output's last product
    wire [OUTPUT_W-1:0] next_index = final_tap ? index + 1'b1 : index;  // the output of the pass after this one

    function automatic logic [TAP_W-1:0] first_tap(input logic [OUTPUT_W-1:0] of_index);
        first_tap = is_up(of_index) ? TAP_W'(of_index[0]) : '0;         // y[2m] from tap 0, y[2m+1] from tap 1
    endfunction
    function automatic logic [DOWN_ROW_W-1:0] newest_row(input logic [OUTPUT_W-1:0] of_index);
        newest_row = is_up(of_index) ? DOWN_ROW_W'(up_newest) : down_newest;
    endfunction
    function automatic logic [SOURCE_W-1:0] source_of(input logic [OUTPUT_W-1:0] of_index);
        source_of = is_up(of_index) ? SOURCE_W'(of_index >> 1) : SOURCE_W'(of_index - OUTPUT_W'(UP));
    endfunction

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            down_pointer <= '0;
            down_newest  <= '0;
            up_pointer   <= '0;
            up_newest    <= '0;
            start        <= 1'b0;
            running      <= 1'b0;
            index        <= '0;
            low          <= 1'b0;
            tap          <= '0;
            row          <= '0;
        end else begin
            if (sample_tick) begin
                down_pointer <= down_pointer + 1'b1;
            end
            if (sample_tick48) begin
                up_pointer  <= up_pointer + 1'b1;
                down_newest <= down_pointer;      // the rows this tick's words take
                up_newest   <= up_pointer;
            end
            start <= sample_tick48;
            if (running) begin
                if (last_tap) begin
                    low   <= ~low;
                    index <= next_index;
                    tap   <= first_tap(next_index);
                    row   <= newest_row(next_index);
                    if (final_tap && index == OUTPUT_W'(OUTPUTS - 1)) begin
                        running <= 1'b0;
                    end
                end else begin
                    tap <= tap + step;
                    row <= row - 1'b1;
                end
            end else if (start) begin
                running <= 1'b1;
                index   <= '0;
                low     <= 1'b0;
                tap     <= first_tap('0);
                row     <= newest_row('0);
            end
        end
    end

    // ---- the pipeline ----
    // a tap issued at clock c: its history's address copy at c+1, the bank's at c+2, the
    // word out of the memory at c+3, the word chosen among the histories at c+4, the
    // operand and the coefficient at c+5, the product at c+6, the sum at c+7. x_d[i] is
    // the issue's x, i clocks later.
    logic [STAGES:1]               valid_d, final_d;
    logic [STAGES:1]               low_d;
    logic [STAGES:1][OUTPUT_W-1:0] index_d;
    logic [3:1][SOURCE_W-1:0]      source_d;
    logic [4:1][TAP_W-1:0]         tap_d;
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            valid_d <= '0;
            final_d <= '0;
        end else begin
            valid_d <= {valid_d[STAGES-1:1], running};
            final_d <= {final_d[STAGES-1:1], running && final_tap};
        end
    end
    always_ff @(posedge clk) begin
        low_d    <= {low_d[STAGES-1:1], low};
        index_d  <= {index_d[STAGES-1:1], index};
        source_d <= {source_d[2:1], source_of(index)};
        tap_d    <= {tap_d[3:1], tap};
    end

    logic signed [WORD_W-1:0]    word_q;          // c+4
    logic signed [OPERAND_W-1:0] operand_q;       // c+5
    logic signed [COEF_W-1:0]    coef_q;          // c+5
    logic signed [PRODUCT_W-1:0] product_q;       // c+6
    always_ff @(posedge clk) begin
        word_q    <= history[source_d[3]];
        operand_q <= low_d[4] ? OPERAND_W'({1'b0, word_q[LOW_W-1:0]}) : word_q[WORD_W-1 -: OPERAND_W];
        coef_q    <= coef_rom[tap_d[4]];
        product_q <= operand_q * coef_q;
    end

    // the sum: an output's first product starts it from the rounding's half, so the last
    // sum is the output but for its shift. The top bits' products count 2^LOW_W.
    logic signed [ACC_W-1:0] accumulator;         // c+7
    logic                    restart;             // the next product is an output's first
    wire signed [ACC_W-1:0] addend = low_d[6] ? ACC_W'(product_q) : ACC_W'(product_q) <<< LOW_W;
    wire signed [ACC_W-1:0] half   = is_up(index_d[6]) ? ACC_W'(1) <<< (UP_SHIFT - 1) : ACC_W'(1) <<< (DOWN_SHIFT - 1);
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            restart <= 1'b1;
        end else if (valid_d[6]) begin
            restart <= final_d[6];
        end
    end
    always_ff @(posedge clk) begin
        if (valid_d[6]) begin
            accumulator <= (restart ? half : accumulator) + addend;
        end
    end

    // an output: its sum, shifted and saturated (the table's gain is 1.000015, so a
    // full-scale word can just exceed it)
    wire signed [ACC_W-1:0] scaled = is_up(index_d[7]) ? accumulator >>> UP_SHIFT : accumulator >>> DOWN_SHIFT;
    function automatic logic signed [WORD_W-1:0] saturate(input logic signed [ACC_W-1:0] x);
        // in range when the bits above the word all equal its sign
        logic [ACC_W-WORD_W:0] head;
        head = x[ACC_W-1 -: ACC_W-WORD_W+1];
        if (head == '0 || head == '1) saturate = x[WORD_W-1:0];
        else                          saturate = x[ACC_W-1] ? {1'b1, {(WORD_W-1){1'b0}}} : {1'b0, {(WORD_W-1){1'b1}}};
    endfunction

    logic signed [OUTPUTS-1:0][WORD_W-1:0] result;   // the run's outputs, as they end
    logic [PRIME_W-1:0] frames;                      // 48 kHz ticks since the reset, as far as PRIME_FRAMES
    wire                primed = frames == PRIME_W'(PRIME_FRAMES);
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            result   <= '0;
            frames   <= '0;
            down_out <= '0;
            up_out   <= '0;
        end else begin
            if (final_d[7]) begin
                result[index_d[7]] <= saturate(scaled);
            end
            if (sample_tick48 && !primed) begin
                frames <= frames + 1'b1;
            end
            if (primed) begin
                if (sample_tick48) begin
                    for (int word = 0; word < DOWN; word++) down_out[word] <= result[2 * UP + word];
                    for (int word = 0; word < UP; word++)   up_out[word]   <= result[2 * word + 1];
                end else if (sample_tick) begin
                    for (int word = 0; word < UP; word++)   up_out[word]   <= result[2 * word];
                end
            end
        end
    end

endmodule
`default_nettype wire

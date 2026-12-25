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
// next. The words' histories share ONE block RAM (an SDPX9B, 512 × 36):
// 64 rows a word, of which a word that goes up uses 32. In the shadow SRAM
// the same rows are 224 cells, and a cell takes six flip-flop sites with it
// (docs/csp2_architecture.md, the budget): more than the fabric has to
// spare. The taps are in LUTs (64 × 18 bits).
//
// Schedule. A tick moves the pointers, and its words go into the block
// through the one write port, a word a clock, from the second clock after
// the tick: by then the caller's words are the new sample's (what the tick
// registers), and they hold for the sample. The UP words are written
// after a sample_tick48, the DOWN words after every sample_tick, so a
// DOWN word is taken two clocks later after a sample_tick48 than after
// the tick between: a word that moved in between would go down as a
// sample and its repeat. The sample_tick48 also starts the run:
// the UP words' two outputs each, then the DOWN words, an output at a time,
// the word's top bits and then its low bits, a tap a clock. A pipeline (the
// row, the block's two clocks, the word, the operand, the product, the sum)
// accumulates, and an output's last sum is rounded, saturated and kept. The
// outputs change at the ticks:
//
//   - down_out at the sample_tick48 after the run, and holds for the frame;
//   - up_out at the next 96 kHz tick (y[2m]) and at the sample_tick48 after
//     it (y[2m+1]).
//
// So a word is a 48 kHz sample late on its way down, as on its way up.
//
// The block's two ports never meet on a row (UG285-1.4E p6, note 1). The
// run's first read is the first UP word's newest row, the clock after that
// row is written, and the other writes of that tick are to other words'
// rows while the run is on the first. The 96 kHz tick inside the run
// writes each DOWN word's 64th row, and the run reads its 63 newest. The
// block reads the row on its pins on every clock, so between runs the read
// is parked on a row nothing writes, in the half of the first UP word's 64
// that it does not use. In simulation a read and a write of one row in the
// same clock is counted in row_rule_violations, which a bench asserts is
// zero.
//
// Pins (docs/gowin_oss_notes.md): the multiplier's operands are the
// operand register and the coefficient register, each feeding the
// multiplier alone; its product lands in a register before the adder. The
// block's write enable, write row, word in and read row each come from a
// register that feeds that pin alone, and its word out lands in a register.
//
// Only the control registers have a reset: the pointers, the run's
// state, the pipeline's flags and the outputs. The block has none, so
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
    input  wire                                sample_tick,      // the 96 kHz sample: down_in is the new words two clocks on
    input  wire                                sample_tick48,    // every other sample_tick: up_in likewise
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
    localparam int ROW_W      = TAP_W;            // a word's 64 rows: the 63 the run reads and the one the next sample takes
    localparam int UP_ROW_W   = TAP_W - 1;        // of which an UP word uses 32, the taps that meet a sample
    localparam int SOURCES    = UP + DOWN;        // the histories: the UP words', then the DOWN words'
    localparam int SOURCE_W   = $clog2(SOURCES);
    localparam int OUTPUTS    = 2 * UP + DOWN;    // an UP word's two, y[2m] then y[2m+1], then the DOWN words'
    localparam int OUTPUT_W   = $clog2(OUTPUTS + 1);
    localparam int LEAD       = 2;                // clocks from the 48 kHz tick to the run's first tap
    localparam int STAGES     = 7;                // from a tap's issue to its sum
    localparam int WORD_CLOCKS = 2 * TAPS;        // a word's products: two operands by 63 taps, down or up
    localparam int PRIME_FRAMES = (1 << UP_ROW_W) + 1;   // 48 kHz ticks until a run reads only rows written since the reset
    localparam int PRIME_W      = $clog2(PRIME_FRAMES + 1);
    localparam int BLOCK_ROW_W  = 9;              // the block: 512 rows
    localparam int BLOCK_WORD_W = 36;             // of 36 bits

    if (LOW_W < 1 || LOW_W >= OPERAND_W)
        $error("halfband_resampler: a word is two operands, its top 18 bits and fewer than 18 below them");
    if (WORD_W > BLOCK_WORD_W || SOURCE_W + ROW_W > BLOCK_ROW_W)
        $error("halfband_resampler: the histories are 64 rows a word in one block of 512 × 36");
    if (UP < 1)
        $error("halfband_resampler: the read is parked in the rows an UP word leaves unused");
    if (LEAD + SOURCES * WORD_CLOCKS + STAGES >= 2 * CLOCKS_PER_SAMPLE)
        $error("halfband_resampler: the run is over before the next 48 kHz tick");
    if (LEAD + UP * WORD_CLOCKS + STAGES >= CLOCKS_PER_SAMPLE)
        $error("halfband_resampler: the UP words' outputs are ready at the 96 kHz tick inside the run");

    function automatic logic is_up(input logic [OUTPUT_W-1:0] index);
        is_up = index < OUTPUT_W'(2 * UP);
    endfunction

    // ---- the coefficients, in LUTs ----
    (* rom_style = "logic", ram_style = "logic" *) logic [COEF_W-1:0] coef_rom [1 << TAP_W];
    initial $readmemh("dsp/halfband_lut.hex", coef_rom);

    // ---- the histories' rows: a block row is the word and its row ----
    logic [ROW_W-1:0]    down_pointer, down_newest;   // the row of the newest sample, and of the newest at the run's start
    logic [UP_ROW_W-1:0] up_pointer;                  // likewise: it moves only at the tick that starts a run

    function automatic logic [BLOCK_ROW_W-1:0] block_row(input logic [SOURCE_W-1:0] source, input logic [ROW_W-1:0] of_row);
        block_row = BLOCK_ROW_W'({source, source < SOURCE_W'(UP) ? ROW_W'(of_row[UP_ROW_W-1:0]) : of_row});
    endfunction
    localparam logic [BLOCK_ROW_W-1:0] PARKED_ROW = BLOCK_ROW_W'(1 << UP_ROW_W);   // the first UP word's row 32, which nothing writes

    // ---- the writes: a tick's words, one a clock, from the second clock after it ----
    wire [SOURCES-1:0][WORD_W-1:0] source_in = {down_in, up_in};
    logic                tick_q, tick48_q;        // the ticks, a clock later
    logic                writing;
    logic [SOURCE_W-1:0] write_source;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            tick_q       <= 1'b0;
            tick48_q     <= 1'b0;
            writing      <= 1'b0;
            write_source <= '0;
        end else begin
            tick_q   <= sample_tick;
            tick48_q <= sample_tick48;
            if (tick_q) begin
                writing      <= 1'b1;
                write_source <= tick48_q ? '0 : SOURCE_W'(UP);
            end else if (writing) begin
                write_source <= write_source + 1'b1;
                if (write_source == SOURCE_W'(SOURCES - 1)) begin
                    writing <= 1'b0;
                end
            end
        end
    end

    // the block's pins, each from a register of its own
    logic                    write_enable_q;
    logic [BLOCK_ROW_W-1:0]  write_row_q, read_row_q;
    logic [BLOCK_WORD_W-1:0] write_word_q;
    logic [BLOCK_WORD_W-1:0] block_word;          // the word at read_row_q, two clocks after

    // ---- the run: an output at a time, the word's top bits then its low bits, a tap a clock ----
    logic                start;                   // the 48 kHz tick, two clocks later: its first write is on its way
    logic                running;
    logic [OUTPUT_W-1:0] index;                   // the output the run is on
    logic                low;                     // 0 the word's top bits, 1 its low bits
    logic [TAP_W-1:0]    tap;
    logic [ROW_W-1:0]    row;                     // the row the run reads: an UP word's is its low bits

    wire [TAP_W-1:0] step     = is_up(index) ? TAP_W'(2) : TAP_W'(1);   // an UP word meets every second tap
    wire             last_tap = tap >= TAP_W'(TAPS) - step;
    wire             final_tap = last_tap && low;                       // the output's last product
    wire [OUTPUT_W-1:0] next_index = final_tap ? index + 1'b1 : index;  // the output of the pass after this one

    function automatic logic [TAP_W-1:0] first_tap(input logic [OUTPUT_W-1:0] of_index);
        first_tap = is_up(of_index) ? TAP_W'(of_index[0]) : '0;         // y[2m] from tap 0, y[2m+1] from tap 1
    endfunction
    function automatic logic [ROW_W-1:0] newest_row(input logic [OUTPUT_W-1:0] of_index);
        newest_row = is_up(of_index) ? ROW_W'(up_pointer) : down_newest;
    endfunction
    function automatic logic [SOURCE_W-1:0] source_of(input logic [OUTPUT_W-1:0] of_index);
        source_of = is_up(of_index) ? SOURCE_W'(of_index >> 1) : SOURCE_W'(of_index - OUTPUT_W'(UP));
    endfunction

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            down_pointer <= '0;
            down_newest  <= '0;
            up_pointer   <= '0;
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
                down_newest <= down_pointer + 1'b1;   // the rows this tick's words take
            end
            start <= tick48_q;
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

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) write_enable_q <= 1'b0;
        else        write_enable_q <= writing;
    end
    always_ff @(posedge clk) begin
        write_row_q  <= block_row(write_source, write_source < SOURCE_W'(UP) ? ROW_W'(up_pointer) : down_pointer);
        write_word_q <= BLOCK_WORD_W'(source_in[write_source]);
        read_row_q   <= running ? block_row(source_of(index), row) : PARKED_ROW;
    end

`ifdef SYNTHESIS
    // A 36-bit word's address is AD[13:5] (UG285-1.4E p4, table 2-2); the
    // four low bits of ADA are the write's lane enables, all on.
    SDPX9B #(
        .READ_MODE   (1'b1),         // pipeline: the block's output register
        .BIT_WIDTH_0 (36),
        .BIT_WIDTH_1 (36),
        .BLK_SEL_0   (3'b000),
        .BLK_SEL_1   (3'b000),
        .RESET_MODE  ("SYNC")
    ) u_histories (
        .CLKA    (clk),
        .CEA     (write_enable_q),
        .RESETA  (1'b0),
        .ADA     ({write_row_q, 1'b0, 4'b1111}),
        .DI      (write_word_q),
        .BLKSELA (3'b000),
        .CLKB    (clk),
        .CEB     (1'b1),
        .RESETB  (1'b0),
        .OCE     (1'b1),
        .ADB     ({read_row_q, 5'b00000}),
        .BLKSELB (3'b000),
        .DO      (block_word)
    );
`else
    // The block as the benches see it: the array, the read at the row's
    // register and the pipeline register after it. The rows start
    // undefined, as they are after a reset that is not a power-up.
    logic [BLOCK_WORD_W-1:0] rows [1 << BLOCK_ROW_W];
    logic [BLOCK_WORD_W-1:0] read_stage;
    int row_rule_violations;
    initial row_rule_violations = 0;
    always_ff @(posedge clk) begin
        if (write_enable_q) rows[write_row_q] <= write_word_q;
        read_stage <= rows[read_row_q];
        block_word <= read_stage;
        // the row rule: one row of the block, read and written in the same clock
        if (write_enable_q && read_row_q == write_row_q) row_rule_violations <= row_rule_violations + 1;
    end
`endif

    // ---- the pipeline ----
    // a tap issued at clock c: its row's register at c+1, the block's two clocks to the
    // word at its pins at c+3, the word at c+4, the operand and the coefficient at c+5,
    // the product at c+6, the sum at c+7. x_d[i] is the issue's x, i clocks later.
    logic [STAGES:1]               valid_d, final_d;
    logic [STAGES:1]               low_d;
    logic [STAGES:1][OUTPUT_W-1:0] index_d;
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
        low_d   <= {low_d[STAGES-1:1], low};
        index_d <= {index_d[STAGES-1:1], index};
        tap_d   <= {tap_d[3:1], tap};
    end

    logic signed [WORD_W-1:0]    word_q;          // c+4
    logic signed [OPERAND_W-1:0] operand_q;       // c+5
    logic signed [COEF_W-1:0]    coef_q;          // c+5
    logic signed [PRODUCT_W-1:0] product_q;       // c+6
    always_ff @(posedge clk) begin
        word_q    <= block_word[WORD_W-1:0];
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

//--------------------------------------------------------------------
// i2s_rx.sv — I2S receiver
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The receiver the I2S bus specification draws (NXP UM11732, section 6.2,
// figure 6), clocked by the bus's own SCK as the figure is: it takes the
// clock, the word select and the data of a bus another block drives, and
// has no clock of its own and no reset.
//
// The word select is latched on the rising edge (WSD), and a change of it
// makes a pulse one clock long (WSP). WSP resets the bit counter on the
// falling edge; from then every rising edge latches the data line into the
// next bit, the MSB first, one clock after the word select changed, until
// the word is full: bits past the LSB are ignored. The next WSP stores the
// word as the left sample (word select low) or the right.
//
// Where it departs from the figure: the bits are not cleared at WSP. A
// word is then whole only when the bus sends at least BITS bits a channel,
// which a slot of 32 does for any BITS up to 32.
//--------------------------------------------------------------------
`default_nettype none
module i2s_rx #(
    parameter int BITS = 24
) (
    input  logic                   sck,
    input  logic                   ws,
    input  logic                   sd,

    // A frame's two words, both stable and of the same frame while
    // data_valid is high.
    output logic signed [BITS-1:0] data_left,
    output logic signed [BITS-1:0] data_right,
    output logic                   data_valid
);
    localparam int COUNT_W = $clog2(BITS + 1);

    // 1. The word select as the rising edge saw it (WSD), and the pulse at
    //    each change of it (WSP)
    logic wsd, wsd_d1, wsd_d2;
    always_ff @(posedge sck) begin
        wsd    <= ws;
        wsd_d1 <= wsd;
        wsd_d2 <= wsd_d1;
    end

    wire wsp = wsd ^ wsd_d1;

    assign data_valid = ~(wsd | wsd_d2);

    // 2. The counter, reset by WSP on the falling edge and stopped once the
    //    word is full
    logic [COUNT_W-1:0] bit_count;
    always_ff @(negedge sck) begin
        if (wsp) begin
            bit_count <= '0;
        end else if (bit_count < COUNT_W'(BITS)) begin
            bit_count <= bit_count + 1'b1;
        end
    end

    // 3. The bits (B1 to Bn), each latched on the rising edge its count
    //    enables: B1 is the MSB
    logic [BITS-1:0] word;
    always_ff @(posedge sck) begin
        if (bit_count < COUNT_W'(BITS)) begin
            word[COUNT_W'(BITS - 1) - bit_count] <= sd;
        end
    end

    // 4. The word stored at WSP, to the channel the word select named
    //    while it was sent
    always_ff @(posedge sck) begin
        if (wsp) begin
            if (!wsd_d1) begin
                data_left <= word;
            end else begin
                data_right <= word;
            end
        end
    end

endmodule
`default_nettype wire

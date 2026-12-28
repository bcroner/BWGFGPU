`timescale 1ns/1ps

module ddg_core (
    input  logic        clk,
    input  logic        rst_n,

    input  logic        start,
    input  logic [15:0] mode,
    input  logic [31:0] elem_count,
    output logic        done,

    output logic [17:0] sram_raddr,
    input  logic [63:0] sram_rdata,
    output logic        sram_we,
    output logic [17:0] sram_waddr,
    output logic [63:0] sram_wdata
);

    localparam logic signed [31:0] TWO_PI_Q16 = 32'sd411775;

    typedef enum logic [2:0] {
        IDLE, READ_HE, WAIT_HE, COMPUTE_K, WRITE_OUT, FINISH
    } state_t;

    state_t state;
    logic [31:0] idx;
    logic signed [31:0] angle_sum_q16, gauss_k_q16;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state <= IDLE; done <= 1'b0; sram_raddr <= 18'd0;
            sram_we <= 1'b0; sram_waddr <= 18'd0; sram_wdata <= 64'd0;
            idx <= 32'd0; angle_sum_q16 <= 32'sd0; gauss_k_q16 <= 32'sd0;
        end else begin
            done <= 1'b0; sram_we <= 1'b0;
            case (state)
                IDLE: if (start) begin
                    idx <= 32'd0;
                    state <= (elem_count == 32'd0) ? FINISH : READ_HE;
                end
                READ_HE: begin
                    sram_raddr <= idx[17:0];
                    state <= WAIT_HE;
                end
                WAIT_HE: begin
                    angle_sum_q16 <= $signed(sram_rdata[31:0]);
                    state <= COMPUTE_K;
                end
                COMPUTE_K: begin
                    gauss_k_q16 <= (mode == 16'd0) ? (TWO_PI_Q16 - angle_sum_q16) : (angle_sum_q16 >>> 1);
                    state <= WRITE_OUT;
                end
                WRITE_OUT: begin
                    sram_we <= 1'b1;
                    sram_waddr <= 18'h04000 + idx[17:0];
                    sram_wdata <= {32'd0, gauss_k_q16};
                    if (idx + 32'd1 >= elem_count) state <= FINISH;
                    else begin idx <= idx + 32'd1; state <= READ_HE; end
                end
                FINISH: begin done <= 1'b1; state <= IDLE; end
                default: state <= IDLE;
            endcase
        end
    end
endmodule

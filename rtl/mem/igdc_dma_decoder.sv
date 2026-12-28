`timescale 1ns/1ps

module igdc_dma_decoder (
    input  logic        clk,
    input  logic        rst_n,
    input  logic        start,
    input  logic [63:0] src_addr,
    input  logic [31:0] dst_sram_offset,
    input  logic [23:0] comp_byte_len,
    output logic        done,
    output logic        err,
    output logic        dma_rd_req,
    output logic [63:0] dma_rd_addr,
    input  logic        dma_rd_valid,
    input  logic [63:0] dma_rd_data,
    output logic        sram_we,
    output logic [17:0] sram_waddr,
    output logic [63:0] sram_wdata
);

    typedef enum logic [2:0] { IDLE, FETCH_TOKEN, WAIT_TOKEN, EXPAND_RUN, FINISH } state_t;
    state_t state;
    logic [63:0] cur_src, pattern_word;
    logic [17:0] cur_dst_word;
    logic [23:0] bytes_rem;
    logic [7:0]  run_rem;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state <= IDLE; done <= 1'b0; err <= 1'b0; dma_rd_req <= 1'b0;
            dma_rd_addr <= 64'd0; sram_we <= 1'b0; sram_waddr <= 18'd0;
            sram_wdata <= 64'd0; cur_src <= 64'd0; cur_dst_word <= 18'd0;
            bytes_rem <= 24'd0; run_rem <= 8'd0; pattern_word <= 64'd0;
        end else begin
            done <= 1'b0; err <= 1'b0; dma_rd_req <= 1'b0; sram_we <= 1'b0;
            case (state)
                IDLE: if (start) begin
                    if (comp_byte_len == 24'd0) done <= 1'b1;
                    else begin
                        cur_src <= src_addr; cur_dst_word <= dst_sram_offset[20:3];
                        bytes_rem <= comp_byte_len; state <= FETCH_TOKEN;
                    end
                end
                FETCH_TOKEN: begin
                    if (bytes_rem == 24'd0) state <= FINISH;
                    else begin dma_rd_req <= 1'b1; dma_rd_addr <= cur_src; state <= WAIT_TOKEN; end
                end
                WAIT_TOKEN: if (dma_rd_valid) begin
                    cur_src <= cur_src + 64'd8;
                    bytes_rem <= (bytes_rem >= 24'd8) ? (bytes_rem - 24'd8) : 24'd0;
                    if (dma_rd_data[63:56] == 8'h01) begin
                        run_rem <= dma_rd_data[55:48]; pattern_word <= {16'd0, dma_rd_data[47:0]};
                        state <= EXPAND_RUN;
                    end else if (dma_rd_data[63:56] == 8'hFF) begin
                        err <= 1'b1; state <= IDLE;
                    end else begin
                        sram_we <= 1'b1; sram_waddr <= cur_dst_word; sram_wdata <= dma_rd_data;
                        cur_dst_word <= cur_dst_word + 18'd1; state <= FETCH_TOKEN;
                    end
                end
                EXPAND_RUN: begin
                    if (run_rem == 8'd0) state <= FETCH_TOKEN;
                    else begin
                        sram_we <= 1'b1; sram_waddr <= cur_dst_word; sram_wdata <= pattern_word;
                        cur_dst_word <= cur_dst_word + 18'd1; run_rem <= run_rem - 8'd1;
                    end
                end
                FINISH: begin done <= 1'b1; state <= IDLE; end
                default: state <= IDLE;
            endcase
        end
    end
endmodule

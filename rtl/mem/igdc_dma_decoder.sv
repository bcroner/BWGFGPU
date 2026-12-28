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
    typedef enum logic [2:0] { IDLE, FETCH, WAIT_DMA, EMIT_RLE, FINISH } state_t;
    state_t state;
    logic [63:0] cur_src, rle_val;
    logic [23:0] bytes_rem;
    logic [17:0] wr_ptr;
    logic [15:0] rle_cnt;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state <= IDLE; done <= 0; err <= 0; dma_rd_req <= 0; sram_we <= 0;
            cur_src <= 0; bytes_rem <= 0; wr_ptr <= 0; rle_cnt <= 0; rle_val <= 0;
        end else begin
            done <= 0; dma_rd_req <= 0; sram_we <= 0;
            case (state)
                IDLE: if (start) begin
                    err <= 0; cur_src <= src_addr; bytes_rem <= comp_byte_len;
                    wr_ptr <= dst_sram_offset[20:3];
                    state <= (comp_byte_len == 24'd0) ? FINISH : FETCH;
                end
                FETCH: begin
                    if (bytes_rem == 24'd0) state <= FINISH;
                    else begin dma_rd_req <= 1'b1; dma_rd_addr <= cur_src; state <= WAIT_DMA; end
                end
                WAIT_DMA: if (dma_rd_valid) begin
                    cur_src   <= cur_src + 64'd8;
                    bytes_rem <= (bytes_rem >= 24'd8) ? (bytes_rem - 24'd8) : 24'd0;
                    if (dma_rd_data[63:56] == 8'h00) begin
                        sram_we <= 1'b1; sram_waddr <= wr_ptr; sram_wdata <= {8'd0, dma_rd_data[55:0]};
                        wr_ptr <= wr_ptr + 18'd1; state <= FETCH;
                    end else if (dma_rd_data[63:56] == 8'h01) begin
                        rle_cnt <= dma_rd_data[55:40];
                        rle_val <= {24'd0, dma_rd_data[39:0]};
                        state   <= EMIT_RLE;
                    end else begin
                        err <= 1'b1; state <= FINISH;
                    end
                end
                EMIT_RLE: begin
                    if (rle_cnt == 16'd0) state <= FETCH;
                    else begin
                        sram_we <= 1'b1; sram_waddr <= wr_ptr; sram_wdata <= rle_val;
                        wr_ptr <= wr_ptr + 18'd1; rle_cnt <= rle_cnt - 16'd1;
                    end
                end
                FINISH: begin done <= 1'b1; state <= IDLE; end
                default: state <= IDLE;
            endcase
        end
    end
endmodule

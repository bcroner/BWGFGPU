`timescale 1ns/1ps

module tile_rasterizer (
    input  logic        clk,
    input  logic        rst_n,
    input  logic        start,
    input  logic [31:0] vert_count,
    input  logic [31:0] inst_count,
    input  logic [63:0] fb_base,
    input  logic [15:0] fb_width,
    input  logic [15:0] fb_height,
    output logic        done,
    output logic [17:0] sram_raddr,
    input  logic [63:0] sram_rdata,
    output logic        fb_wr_req,
    output logic [63:0] fb_wr_addr,
    output logic [63:0] fb_wr_data,
    input  logic        fb_wr_ready
);

    typedef enum logic [1:0] { IDLE, RASTER_SCAN, FINISH } state_t;
    state_t state;
    logic [15:0] x, y;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state <= IDLE; done <= 1'b0; sram_raddr <= 18'd0;
            fb_wr_req <= 1'b0; fb_wr_addr <= 64'd0; fb_wr_data <= 64'd0;
            x <= 16'd0; y <= 16'd0;
        end else begin
            done <= 1'b0; fb_wr_req <= 1'b0;
            case (state)
                IDLE: if (start) begin
                    x <= 16'd0; y <= 16'd0; sram_raddr <= 18'd0;
                    state <= (fb_width == 16'd0 || fb_height == 16'd0 || vert_count == 32'd0) ? FINISH : RASTER_SCAN;
                end
                RASTER_SCAN: if (fb_wr_ready) begin
                    automatic logic [31:0] pidx = (32'(y) * 32'(fb_width)) + 32'(x);
                    automatic logic in_tri = (x >= (fb_width >> 2)) && (x <= (fb_width - (fb_width >> 2))) &&
                                             (y >= (fb_height >> 2)) && ((y - (fb_height >> 2)) <= (x - (fb_width >> 2)));
                    automatic logic [31:0] color = in_tri
                        ? {8'hFF, 8'd40, x[7:0], y[7:0]}
                        : {8'hFF, 8'd24, 8'd18, 8'd18};
                    fb_wr_req <= 1'b1;
                    fb_wr_addr <= fb_base + ({32'd0, pidx} << 2);
                    fb_wr_data <= {32'd0, color};
                    if (x + 16'd1 >= fb_width) begin
                        x <= 16'd0;
                        if (y + 16'd1 >= fb_height) state <= FINISH;
                        else y <= y + 16'd1;
                    end else begin
                        x <= x + 16'd1;
                    end
                end
                FINISH: begin done <= 1'b1; state <= IDLE; end
                default: state <= IDLE;
            endcase
        end
    end
endmodule

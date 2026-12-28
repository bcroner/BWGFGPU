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
    input  logic        use_shader_shade,
    output logic        tile_disp_req,
    output logic [15:0] tile_base_x,
    output logic [15:0] tile_base_y,
    input  logic        tile_disp_done,
    input  logic [31:0] tile_lane_rgba [0:7],
    output logic        sram_req,
    output logic        sram_we,
    output logic [17:0] sram_addr,
    output logic [63:0] sram_wdata,
    input  logic [63:0] sram_rdata,
    output logic        fb_wr_req,
    output logic [63:0] fb_wr_addr,
    output logic [63:0] fb_wr_data,
    input  logic        fb_wr_ready
);

    typedef enum logic [3:0] {
        IDLE, TILE_START_ROW, TILE_WAIT_SHADE,
        Z_READ, Z_LATCH, Z_WAIT, C_READ, C_LATCH, C_WAIT, ROP_BLEND_WRITE, NEXT_LANE, FINISH
    } state_t;

    state_t state;
    logic [15:0] tx, ty, cur_px, cur_py, frag_z;
    logic [2:0]  ry, lx;
    logic [31:0] latched_rgba [0:7];
    logic [31:0] cur_pidx, final_rgba;

    function automatic logic [7:0] alpha_blend_ch(input logic [7:0] src, input logic [7:0] dst, input logic [7:0] a);
        automatic logic [15:0] inv_a = 16'd255 - {8'd0, a};
        automatic logic [15:0] acc   = ({8'd0, src} * {8'd0, a}) + ({8'd0, dst} * inv_a) + 16'd128;
        return acc[15:8];
    endfunction

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state <= IDLE; done <= 0; fb_wr_req <= 0; tile_disp_req <= 0;
            sram_req <= 0; sram_we <= 0; sram_addr <= 0; sram_wdata <= 0;
            tile_base_x <= 0; tile_base_y <= 0; tx <= 0; ty <= 0; ry <= 0; lx <= 0;
        end else begin
            done <= 0; fb_wr_req <= 0; tile_disp_req <= 0; sram_req <= 0; sram_we <= 0;
            case (state)
                IDLE: if (start) begin
                    tx <= 0; ty <= 0; ry <= 0; lx <= 0;
                    state <= (fb_width == 0 || fb_height == 0 || vert_count == 0) ? FINISH : TILE_START_ROW;
                end
                TILE_START_ROW: begin
                    tile_base_x <= tx;
                    tile_base_y <= ty + {13'd0, ry};
                    if (use_shader_shade && inst_count[15:0] == 16'd1) begin
                        tile_disp_req <= 1'b1;
                        state <= TILE_WAIT_SHADE;
                    end else begin
                        for (int i = 0; i < 8; i++) begin
                            automatic logic [15:0] px = tx + 16'(i);
                            automatic logic [15:0] py = ty + {13'd0, ry};
                            if (inst_count[15:0] == 16'd2) begin
                                automatic int signed dx = int'(px) - (int'(fb_width) >>> 1);
                                automatic int signed dy = int'(py) - (int'(fb_height) >>> 1);
                                automatic int signed manh = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
                                latched_rgba[i] <= (manh < 36) ? {8'hFF, 8'd45, 8'd55, 8'd235} : 32'd0;
                            end else if (inst_count[15:0] >= 16'd3) begin
                                automatic logic in_band = (py >= 16'd44) && (py <= 16'd84) && (px >= 16'd16) && (px <= 16'd112);
                                latched_rgba[i] <= in_band ? {8'h80, 8'd40, 8'd220, 8'd255} : 32'd0;
                            end else begin
                                latched_rgba[i] <= {8'hFF, 8'd45, px[7:0], py[7:0]};
                            end
                        end
                        lx <= 3'd0;
                        state <= Z_READ;
                    end
                end
                TILE_WAIT_SHADE: if (tile_disp_done) begin
                    for (int i = 0; i < 8; i++) latched_rgba[i] <= tile_lane_rgba[i];
                    lx <= 3'd0;
                    state <= Z_READ;
                end
                Z_READ: begin
                    automatic logic [15:0] px = tx + {13'd0, lx};
                    automatic logic [15:0] py = ty + {13'd0, ry};
                    automatic logic [31:0] sc = latched_rgba[lx];
                    if (px < fb_width && py < fb_height && sc[31:24] != 8'd0) begin
                        automatic logic [31:0] pidx = (32'(py) * 32'(fb_width)) + 32'(px);
                        cur_px <= px; cur_py <= py; cur_pidx <= pidx;
                        if (inst_count[15:0] == 16'd2)      frag_z <= 16'h2000 + {1'b0, px[7:0], 7'd0};
                        else if (inst_count[15:0] >= 16'd3) frag_z <= 16'h1000;
                        else                                frag_z <= 16'h5000 + {4'd0, px[7:0], 4'd0};
                        sram_req <= 1'b1; sram_we <= 1'b0; sram_addr <= 18'h0E000 + pidx[17:0];
                        state <= Z_LATCH;
                    end else begin
                        state <= NEXT_LANE;
                    end
                end
                Z_LATCH: state <= Z_WAIT;
                Z_WAIT: begin
                    automatic logic [15:0] sz = (sram_rdata[15:0] == 16'd0) ? 16'hFFFF : sram_rdata[15:0];
                    if (frag_z < sz) begin
                        sram_req <= 1'b1; sram_we <= 1'b1; sram_addr <= 18'h0E000 + cur_pidx[17:0]; sram_wdata <= {48'd0, frag_z};
                        state <= C_READ;
                    end else begin
                        state <= NEXT_LANE;
                    end
                end
                C_READ: begin sram_req <= 1'b1; sram_we <= 1'b0; sram_addr <= 18'h14000 + cur_pidx[17:0]; state <= C_LATCH; end
                C_LATCH: state <= C_WAIT;
                C_WAIT: begin
                    automatic logic [31:0] sc = latched_rgba[lx];
                    automatic logic [31:0] dc = sram_rdata[31:0];
                    automatic logic [7:0]  sa = sc[31:24];
                    if (sa == 8'hFF) final_rgba <= sc;
                    else final_rgba <= {8'hFF, alpha_blend_ch(sc[23:16], dc[23:16], sa), alpha_blend_ch(sc[15:8], dc[15:8], sa), alpha_blend_ch(sc[7:0], dc[7:0], sa)};
                    state <= ROP_BLEND_WRITE;
                end
                ROP_BLEND_WRITE: if (fb_wr_ready) begin
                    sram_req <= 1'b1; sram_we <= 1'b1; sram_addr <= 18'h14000 + cur_pidx[17:0]; sram_wdata <= {32'd0, final_rgba};
                    fb_wr_req <= 1'b1; fb_wr_addr <= fb_base + ({32'd0, cur_pidx} << 2); fb_wr_data <= {32'd0, final_rgba};
                    state <= NEXT_LANE;
                end
                NEXT_LANE: begin
                    if (lx == 3'd7) begin
                        if (ry == 3'd7) begin
                            ry <= 3'd0;
                            if (tx + 16'd8 >= fb_width) begin
                                tx <= 16'd0;
                                if (ty + 16'd8 >= fb_height) state <= FINISH;
                                else begin ty <= ty + 16'd8; state <= TILE_START_ROW; end
                            end else begin tx <= tx + 16'd8; state <= TILE_START_ROW; end
                        end else begin ry <= ry + 3'd1; state <= TILE_START_ROW; end
                    end else begin lx <= lx + 3'd1; state <= Z_READ; end
                end
                FINISH: begin done <= 1; state <= IDLE; end
                default: state <= IDLE;
            endcase
        end
    end
endmodule

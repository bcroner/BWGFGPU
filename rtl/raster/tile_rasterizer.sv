`timescale 1ns/1ps

// 8x8 Tile-Parallel Rasterizer with Hardware L1 SRAM Z-Buffer (0xE000) & 8-Core Wavefront Shading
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

    // 8-Core Parallel Pixel Shading Interface
    input  logic        use_shader_shade,
    output logic        tile_disp_req,
    output logic [15:0] tile_base_x,
    output logic [15:0] tile_base_y,
    input  logic        tile_disp_done,
    input  logic [31:0] tile_lane_rgba [0:7],

    // L1 Scratchpad SRAM Z-Buffer Port (Base Word Offset 0xE000)
    output logic        sram_req,
    output logic        sram_we,
    output logic [17:0] sram_addr,
    output logic [63:0] sram_wdata,
    input  logic [63:0] sram_rdata,

    // Framebuffer Write Port
    output logic        fb_wr_req,
    output logic [63:0] fb_wr_addr,
    output logic [63:0] fb_wr_data,
    input  logic        fb_wr_ready
);

    typedef enum logic [2:0] {
        IDLE, TILE_START_ROW, TILE_WAIT_SHADE, Z_READ, Z_WAIT, Z_TEST_WRITE, NEXT_LANE, FINISH
    } state_t;

    state_t state;
    logic [15:0] tx, ty;
    logic [2:0]  ry, lx;
    logic [31:0] latched_rgba [0:7];
    logic [15:0] cur_px, cur_py, frag_z, stored_z;
    logic [31:0] cur_pidx;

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
                    if (use_shader_shade) begin
                        tile_disp_req <= 1'b1;
                        state <= TILE_WAIT_SHADE;
                    end else begin
                        for (int i = 0; i < 8; i++) begin
                            automatic logic [15:0] px = tx + 16'(i);
                            automatic logic [15:0] py = ty + {13'd0, ry};
                            automatic logic in_tri = (px >= (fb_width >> 2)) && (px <= (fb_width - (fb_width >> 2))) &&
                                                     (py >= (fb_height >> 2)) && ((py - (fb_height >> 2)) <= (px - (fb_width >> 2)));
                            latched_rgba[i] <= in_tri ? {8'hFF, 8'd45, px[7:0], py[7:0]} : {8'hFF, 8'd24, 8'd18, 8'd18};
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
                    if (px < fb_width && py < fb_height) begin
                        automatic logic [31:0] pidx = (32'(py) * 32'(fb_width)) + 32'(px);
                        cur_px   <= px;
                        cur_py   <= py;
                        cur_pidx <= pidx;
                        // Compute sloped 16-bit fragment Z (closer for higher instance/layer IDs)
                        frag_z   <= 16'h4000 + {4'd0, px[7:0], 4'd0} - {inst_count[7:0], 8'd0};
                        sram_req  <= 1'b1;
                        sram_we   <= 1'b0;
                        sram_addr <= 18'h0E000 + pidx[17:0];
                        state     <= Z_WAIT;
                    end else begin
                        state <= NEXT_LANE;
                    end
                end

                Z_WAIT: begin
                    // Treat untouched 0x0000 SRAM words as Far Plane (0xFFFF)
                    stored_z <= (sram_rdata[15:0] == 16'd0) ? 16'hFFFF : sram_rdata[15:0];
                    state    <= Z_TEST_WRITE;
                end

                Z_TEST_WRITE: if (fb_wr_ready) begin
                    if (frag_z < stored_z) begin
                        // Depth test passed: update L1 SRAM Z-buffer (0xE000) & write pixel to FB
                        sram_req   <= 1'b1;
                        sram_we    <= 1'b1;
                        sram_addr  <= 18'h0E000 + cur_pidx[17:0];
                        sram_wdata <= {48'd0, frag_z};

                        fb_wr_req  <= 1'b1;
                        fb_wr_addr <= fb_base + ({32'd0, cur_pidx} << 2);
                        fb_wr_data <= {32'd0, latched_rgba[lx]};
                    end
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
                            end else begin
                                tx <= tx + 16'd8; state <= TILE_START_ROW;
                            end
                        end else begin
                            ry <= ry + 3'd1; state <= TILE_START_ROW;
                        end
                    end else begin
                        lx <= lx + 3'd1; state <= Z_READ;
                    end
                end

                FINISH: begin done <= 1; state <= IDLE; end
                default: state <= IDLE;
            endcase
        end
    end
endmodule

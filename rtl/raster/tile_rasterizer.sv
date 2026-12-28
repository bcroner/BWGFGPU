`timescale 1ns/1ps

// 8x8 Tile-Parallel Rasterizer with 8-Core Wavefront Shader Dispatch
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

    output logic [17:0] sram_raddr,
    input  logic [63:0] sram_rdata,

    output logic        fb_wr_req,
    output logic [63:0] fb_wr_addr,
    output logic [63:0] fb_wr_data,
    input  logic        fb_wr_ready
);

    typedef enum logic [2:0] { IDLE, TILE_START_ROW, TILE_WAIT_SHADE, TILE_WRITE_LANE, FINISH } state_t;
    state_t state;
    logic [15:0] tx, ty;   // 8x8 tile origin
    logic [2:0]  ry, lx;   // 0..7 row within tile, 0..7 lane within row
    logic [31:0] latched_rgba [0:7];

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state <= IDLE; done <= 0; sram_raddr <= 0; fb_wr_req <= 0;
            tile_disp_req <= 0; tile_base_x <= 0; tile_base_y <= 0;
            tx <= 0; ty <= 0; ry <= 0; lx <= 0;
        end else begin
            done <= 0; fb_wr_req <= 0; tile_disp_req <= 0;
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
                        state <= TILE_WRITE_LANE;
                    end
                end
                TILE_WAIT_SHADE: if (tile_disp_done) begin
                    for (int i = 0; i < 8; i++) latched_rgba[i] <= tile_lane_rgba[i];
                    lx <= 3'd0;
                    state <= TILE_WRITE_LANE;
                end
                TILE_WRITE_LANE: if (fb_wr_ready) begin
                    automatic logic [15:0] px = tx + {13'd0, lx};
                    automatic logic [15:0] py = ty + {13'd0, ry};
                    if (px < fb_width && py < fb_height) begin
                        automatic logic [31:0] pidx = (32'(py) * 32'(fb_width)) + 32'(px);
                        fb_wr_req  <= 1'b1;
                        fb_wr_addr <= fb_base + ({32'd0, pidx} << 2);
                        fb_wr_data <= {32'd0, latched_rgba[lx]};
                    end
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
                        lx <= lx + 3'd1;
                    end
                end
                FINISH: begin done <= 1; state <= IDLE; end
                default: state <= IDLE;
            endcase
        end
    end
endmodule

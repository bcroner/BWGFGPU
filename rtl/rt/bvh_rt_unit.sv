`timescale 1ns/1ps

module bvh_rt_unit (
    input  logic        clk,
    input  logic        rst_n,

    input  logic        start,
    input  logic [15:0] width,
    input  logic [15:0] height,
    input  logic [31:0] max_bounces, // 0 = Hybrid Shadow Mask Mode (writes L1 SRAM 0x18000)
    input  logic [63:0] fb_base,
    output logic        done,
    output logic [31:0] ray_counter,

    // L1 Scratchpad SRAM Port (0x00800 = BVH Nodes/Tris, 0x18000 = Shadow Mask Output)
    output logic        sram_req,
    output logic        sram_we,
    output logic [17:0] sram_addr,
    output logic [63:0] sram_wdata,
    input  logic [63:0] sram_rdata,

    // Framebuffer Write Port (used when max_bounces > 0)
    output logic        fb_wr_req,
    output logic [63:0] fb_wr_addr,
    output logic [63:0] fb_wr_data,
    input  logic        fb_wr_ready
);

    typedef enum logic [3:0] {
        IDLE, RAY_GEN, BVH_RD_REQ, BVH_RD_LATCH, BVH_TEST, WRITE_OUT, NEXT_PIXEL, FINISH
    } state_t;

    state_t state;
    logic [15:0] px, py;
    logic [3:0]  node_idx;
    logic        occluded;
    logic signed [31:0] ray_ox, ray_oy, ray_oz;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state <= IDLE; done <= 0; ray_counter <= 0;
            sram_req <= 0; sram_we <= 0; sram_addr <= 0; sram_wdata <= 0;
            fb_wr_req <= 0; fb_wr_addr <= 0; fb_wr_data <= 0;
            px <= 0; py <= 0; node_idx <= 0; occluded <= 0;
        end else begin
            done <= 0; sram_req <= 0; sram_we <= 0; fb_wr_req <= 0;
            case (state)
                IDLE: if (start) begin
                    px <= 0; py <= 0; ray_counter <= 0;
                    state <= (width == 0 || height == 0) ? FINISH : RAY_GEN;
                end

                RAY_GEN: begin
                    // Cast shadow ray from floor pixel (px, py) toward upper-left directional sun
                    ray_ox   <= int'({16'd0, px}) - 32'sd10;
                    ray_oy   <= int'({16'd0, py}) - 32'sd14;
                    ray_oz   <= 32'sd0;
                    node_idx <= 4'd0;
                    occluded <= 1'b0;
                    ray_counter <= ray_counter + 32'd1;
                    state <= BVH_RD_REQ;
                end

                BVH_RD_REQ: begin
                    // BVH bounding boxes / triangle slabs stored at L1 SRAM 0x00800 + node_idx
                    // Word format: {max_y[15:0], min_y[15:0], max_x[15:0], min_x[15:0]}
                    sram_req  <= 1'b1;
                    sram_we   <= 1'b0;
                    sram_addr <= 18'h00800 + {14'd0, node_idx};
                    state     <= BVH_RD_LATCH;
                end

                BVH_RD_LATCH: state <= BVH_TEST;

                BVH_TEST: begin
                    automatic logic signed [31:0] bmin_x = 32'($signed(sram_rdata[15:0]));
                    automatic logic signed [31:0] bmax_x = 32'($signed(sram_rdata[31:16]));
                    automatic logic signed [31:0] bmin_y = 32'($signed(sram_rdata[47:32]));
                    automatic logic signed [31:0] bmax_y = 32'($signed(sram_rdata[63:48]));
                    if (sram_rdata == 64'd0) begin
                        // End of BVH node list
                        state <= WRITE_OUT;
                    end else begin
                        // Slanted AABB + triangle-diagonal shadow intersection test
                        if ((ray_ox >= bmin_x) && (ray_ox <= bmax_x) &&
                            (ray_oy >= bmin_y) && (ray_oy <= bmax_y) &&
                            ((ray_ox - bmin_x) + (ray_oy - bmin_y) <= (bmax_x - bmin_x))) begin
                            occluded <= 1'b1;
                            state    <= WRITE_OUT;
                        end else if (node_idx == 4'd7) begin
                            state <= WRITE_OUT;
                        end else begin
                            node_idx <= node_idx + 4'd1;
                            state    <= BVH_RD_REQ;
                        end
                    end
                end

                WRITE_OUT: begin
                    automatic logic [31:0] pidx = (32'(py) * 32'(width)) + 32'(px);
                    if (max_bounces == 32'd0) begin
                        // Hybrid Shadow Mask Mode: write 1 (shadow) or 0 (lit) to L1 SRAM 0x18000 + pidx
                        sram_req   <= 1'b1;
                        sram_we    <= 1'b1;
                        sram_addr  <= 18'h18000 + pidx[17:0];
                        sram_wdata <= {63'd0, occluded};
                        state      <= NEXT_PIXEL;
                    end else if (fb_wr_ready) begin
                        fb_wr_req  <= 1'b1;
                        fb_wr_addr <= fb_base + ({32'd0, pidx} << 2);
                        fb_wr_data <= occluded ? 64'hFF202060 : 64'hFFE0C080;
                        state      <= NEXT_PIXEL;
                    end
                end

                NEXT_PIXEL: begin
                    if (px + 16'd1 >= width) begin
                        px <= 16'd0;
                        if (py + 16'd1 >= height) state <= FINISH;
                        else begin py <= py + 16'd1; state <= RAY_GEN; end
                    end else begin
                        px <= px + 16'd1; state <= RAY_GEN;
                    end
                end

                FINISH: begin done <= 1'b1; state <= IDLE; end
                default: state <= IDLE;
            endcase
        end
    end
endmodule

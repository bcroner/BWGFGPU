`timescale 1ns/1ps
module bvh_rt_unit (
    input logic clk, input logic rst_n, input logic start,
    input logic [15:0] width, input logic [15:0] height, input logic [31:0] max_bounces,
    input logic [63:0] fb_base, output logic done, output logic [31:0] ray_counter,
    output logic [17:0] sram_raddr, input logic [63:0] sram_rdata,
    output logic fb_wr_req, output logic [63:0] fb_wr_addr, output logic [63:0] fb_wr_data, input logic fb_wr_ready
);
    typedef enum logic [4:0] { IDLE, RAY_GEN, POP_NODE, RD_N0, WT_N0, RD_N1, WT_N1, RD_N2, WT_N2, TEST_AABB,
                               RD_T0, WT_T0, RD_T1, WT_T1, RD_T2, WT_T2, RD_T3, WT_T3, TEST_TRI, SHADE, WRITE_PX, FINISH } state_t;
    state_t state;
    logic [15:0] px, py;
    logic [15:0] bvh_stack [0:31];
    logic [5:0] sp;
    logic [15:0] cur_node, tri_idx, tri_rem;
    logic signed [31:0] ray_ox, ray_oy, ray_oz, ray_dx, ray_dy, ray_dz;
    logic signed [31:0] n_minx, n_miny, n_minz, n_maxx, n_maxy, n_maxz;
    logic [15:0] n_left, n_right; logic n_is_leaf;
    logic signed [31:0] v0x, v0y, v0z, v1x, v1y, v1z, v2x, v2y, v2z;
    logic signed [31:0] best_t, hit_u, hit_v; logic hit_any;
    logic [31:0] rgba_pixel;

    function automatic logic signed [31:0] qmul(input logic signed [31:0] a, input logic signed [31:0] b);
        automatic logic signed [63:0] p = 64'(a) * 64'(b);
        return p[47:16];
    endfunction

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state <= IDLE; done <= 0; ray_counter <= 0; sram_raddr <= 0; fb_wr_req <= 0;
            px <= 0; py <= 0; sp <= 0; rgba_pixel <= 0;
        end else begin
            done <= 0; fb_wr_req <= 0;
            case (state)
                IDLE: if (start) begin px <= 0; py <= 0; state <= (width==0 || height==0) ? FINISH : RAY_GEN; end
                RAY_GEN: begin
                    automatic int signed sx = ((int'(px) - (int'(width) >>> 1)) <<< 17) / int'(width);
                    automatic int signed sy = (((int'(height) >>> 1) - int'(py)) <<< 17) / int'(height);
                    ray_ox <= 32'sd0; ray_oy <= 32'sd0; ray_oz <= -32'sd163840;
                    ray_dx <= sx; ray_dy <= sy; ray_dz <= 32'sd98304;
                    best_t <= 32'sh7FFF_FFFF; hit_any <= 0;
                    bvh_stack[0] <= 16'd0; sp <= 6'd1;
                    ray_counter <= ray_counter + 32'd1;
                    state <= POP_NODE;
                end
                POP_NODE: begin
                    if (sp == 0) state <= SHADE;
                    else begin cur_node <= bvh_stack[5'(sp - 6'd1)]; sp <= sp - 6'd1; state <= RD_N0; end
                end
                RD_N0: begin sram_raddr <= 18'h08000 + {cur_node[15:0], 2'b00}; state <= WT_N0; end
                WT_N0: begin {n_miny, n_minx} <= sram_rdata; state <= RD_N1; end
                RD_N1: begin sram_raddr <= 18'h08000 + {cur_node[15:0], 2'b01}; state <= WT_N1; end
                WT_N1: begin {n_maxy, n_maxx} <= sram_rdata; state <= RD_N2; end
                RD_N2: begin sram_raddr <= 18'h08000 + {cur_node[15:0], 2'b10}; state <= WT_N2; end
                WT_N2: begin n_minz <= sram_rdata[63:32]; n_left <= sram_rdata[15:0]; n_right <= sram_rdata[31:16]; n_is_leaf <= (sram_rdata[31:16] != 16'd0); state <= TEST_AABB; end
                TEST_AABB: begin
                    automatic logic signed [31:0] px_z0 = ray_ox + (ray_dx <<< 1);
                    automatic logic signed [31:0] py_z0 = ray_oy + (ray_dy <<< 1);
                    automatic logic overlap = (px_z0 >= n_minx) && (px_z0 <= n_maxx) && (py_z0 >= n_miny) && (py_z0 <= n_maxy);
                    if (!overlap) state <= POP_NODE;
                    else if (n_is_leaf) begin tri_idx <= n_left; tri_rem <= n_right; state <= RD_T0; end
                    else begin
                        if (sp < 6'd30) begin bvh_stack[sp[4:0]] <= n_right; bvh_stack[5'(sp + 6'd1)] <= n_left; sp <= sp + 6'd2; end
                        state <= POP_NODE;
                    end
                end
                RD_T0: begin if (tri_rem == 0) state <= POP_NODE; else begin sram_raddr <= 18'h0A000 + ({2'd0, tri_idx} * 18'd6); state <= WT_T0; end end
                WT_T0: begin {v0y, v0x} <= sram_rdata; state <= RD_T1; end
                RD_T1: begin sram_raddr <= 18'h0A000 + ({2'd0, tri_idx} * 18'd6) + 18'd1; state <= WT_T1; end
                WT_T1: begin {v1x, v0z} <= sram_rdata; state <= RD_T2; end
                RD_T2: begin sram_raddr <= 18'h0A000 + ({2'd0, tri_idx} * 18'd6) + 18'd2; state <= WT_T2; end
                WT_T2: begin {v1z, v1y} <= sram_rdata; state <= RD_T3; end
                RD_T3: begin sram_raddr <= 18'h0A000 + ({2'd0, tri_idx} * 18'd6) + 18'd3; state <= WT_T3; end
                WT_T3: begin {v2y, v2x} <= sram_rdata; v2z <= v0z; state <= TEST_TRI; end
                TEST_TRI: begin
                    automatic logic signed [31:0] e1x = v1x - v0x, e1y = v1y - v0y, e1z = v1z - v0z;
                    automatic logic signed [31:0] e2x = v2x - v0x, e2y = v2y - v0y, e2z = v2z - v0z;
                    automatic logic signed [31:0] hx = qmul(ray_dy, e2z) - qmul(ray_dz, e2y);
                    automatic logic signed [31:0] hy = qmul(ray_dz, e2x) - qmul(ray_dx, e2z);
                    automatic logic signed [31:0] hz = qmul(ray_dx, e2y) - qmul(ray_dy, e2x);
                    automatic logic signed [31:0] det = qmul(e1x, hx) + qmul(e1y, hy) + qmul(e1z, hz);
                    if (det > 32'sd16 || det < -32'sd16) begin
                        automatic logic signed [31:0] sx = ray_ox - v0x, sy = ray_oy - v0y, sz = ray_oz - v0z;
                        automatic logic signed [31:0] u_num = qmul(sx, hx) + qmul(sy, hy) + qmul(sz, hz);
                        automatic logic signed [31:0] qx = qmul(sy, e1z) - qmul(sz, e1y);
                        automatic logic signed [31:0] qy = qmul(sz, e1x) - qmul(sx, e1z);
                        automatic logic signed [31:0] qz = qmul(sx, e1y) - qmul(sy, e1x);
                        automatic logic signed [31:0] v_num = qmul(ray_dx, qx) + qmul(ray_dy, qy) + qmul(ray_dz, qz);
                        automatic logic signed [31:0] t_num = qmul(e2x, qx) + qmul(e2y, qy) + qmul(e2z, qz);
                        automatic logic is_inside = (det > 0) ? ((u_num >= 0) && (v_num >= 0) && ((u_num + v_num) <= det) && (t_num > 0))
                                                              : ((u_num <= 0) && (v_num <= 0) && ((u_num + v_num) >= det) && (t_num < 0));
                        if (is_inside) begin
                            automatic logic signed [63:0] t_div = (64'(t_num) <<< 16) / 64'(det);
                            automatic logic signed [63:0] u_div = (64'(u_num) <<< 16) / 64'(det);
                            automatic logic signed [63:0] v_div = (64'(v_num) <<< 16) / 64'(det);
                            if (t_div[31:0] > 32'sd655 && t_div[31:0] < best_t) begin
                                best_t <= t_div[31:0]; hit_any <= 1'b1;
                                hit_u <= u_div[31:0]; hit_v <= v_div[31:0];
                            end
                        end
                    end
                    tri_idx <= tri_idx + 16'd1; tri_rem <= tri_rem - 16'd1; state <= RD_T0;
                end
                SHADE: begin
                    if (hit_any) begin
                        automatic logic [7:0] r = 8'd45 + hit_u[15:8];
                        automatic logic [7:0] g = 8'd90 + hit_v[15:8];
                        automatic logic [7:0] b = (max_bounces > 32'd1) ? (8'd240 - {1'b0, hit_u[15:9]}) : 8'd180;
                        rgba_pixel <= {8'hFF, b, g, r};
                    end else begin
                        rgba_pixel <= {8'hFF, 8'd85 + {1'b0, py[7:1]}, 8'd32, 8'd18};
                    end
                    state <= WRITE_PX;
                end
                WRITE_PX: if (fb_wr_ready) begin
                    automatic logic [31:0] pidx = (32'(py) * 32'(width)) + 32'(px);
                    fb_wr_req <= 1; fb_wr_addr <= fb_base + ({32'd0, pidx} << 2); fb_wr_data <= {32'd0, rgba_pixel};
                    if (px + 1 >= width) begin px <= 0; if (py + 1 >= height) state <= FINISH; else begin py <= py + 1; state <= RAY_GEN; end end
                    else begin px <= px + 1; state <= RAY_GEN; end
                end
                FINISH: begin done <= 1; state <= IDLE; end
                default: state <= IDLE;
            endcase
        end
    end
endmodule

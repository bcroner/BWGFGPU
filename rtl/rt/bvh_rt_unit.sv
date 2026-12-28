`timescale 1ns/1ps

module bvh_rt_unit (
    input  logic        clk,
    input  logic        rst_n,

    input  logic        start,
    input  logic [15:0] width,
    input  logic [15:0] height,
    input  logic [31:0] max_bounces,
    input  logic [17:0] mesh_vbo_addr,
    input  logic [15:0] mesh_tri_count,
    input  logic [63:0] fb_base,
    output logic        done,
    output logic [31:0] ray_counter,

    // L1 Scratchpad SRAM Port:
    //   mesh_vbo_addr = 3D VBO Tris
    //   0x10000       = 2-word BVH AABB Nodes ({min_z,min_y,min_x}, {left_or_first,right_or_count,max_z,max_y,max_x})
    //   0x18000       = Multi-Bounce Specular Reflection Buffer
    //   0x1C000       = Hybrid Shadow Mask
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

    typedef enum logic [4:0] {
        IDLE, RAY_GEN,
        BVH_POP, BVH_RD0_REQ, BVH_RD0_WT, BVH_RD0_CAP, BVH_RD1_REQ, BVH_RD1_WT, BVH_TEST,
        TRI_RD_REQ, TRI_RD_LATCH, TRI_RD_CAP, MT_TEST,
        BOUNCE_STEP, WRITE_OUT, NEXT_PIXEL, FINISH
    } state_t;

    state_t state;
    logic [15:0] px, py, tri_idx, tri_end, total_tris;
    logic [2:0]  rd_word;
    logic [3:0]  bounce_idx;
    logic [2:0]  shadow_sample, shadow_hits;
    logic        hit_any, shadow_mode, bvh_enabled;

    // 32-entry hardware BVH traversal stack
    logic [7:0]  bvh_stack [0:31];
    logic [5:0]  bvh_sp;
    logic [7:0]  cur_node, node_left, node_right;
    logic signed [63:0] box_min_x, box_min_y, box_min_z;
    logic signed [63:0] box_max_x, box_max_y, box_max_z;

    logic signed [63:0] ox, oy, oz;
    logic signed [63:0] dx, dy, dz;
    logic [31:0]        hit_rgba;
    logic [11:0]        accum_r, accum_g, accum_b;

    logic signed [63:0] vx [0:2], vy [0:2], vz [0:2];
    logic [31:0]        vcol [0:2];

    function automatic [7:0] clamp8(input logic [11:0] v);
        return (v > 12'd255) ? 8'd255 : v[7:0];
    endfunction

    function automatic [31:0] avg3_rgba(input logic [31:0] c0, input logic [31:0] c1, input logic [31:0] c2);
        automatic logic [9:0] r = ({2'd0, c0[7:0]}   + {2'd0, c1[7:0]}   + {2'd0, c2[7:0]})   / 10'd3;
        automatic logic [9:0] g = ({2'd0, c0[15:8]}  + {2'd0, c1[15:8]}  + {2'd0, c2[15:8]})  / 10'd3;
        automatic logic [9:0] b = ({2'd0, c0[23:16]} + {2'd0, c1[23:16]} + {2'd0, c2[23:16]}) / 10'd3;
        return {8'hFF, b[7:0], g[7:0], r[7:0]};
    endfunction

    // Division-free 3D Ray-AABB slab overlap test
    function automatic logic ray_aabb_hit(
        input logic signed [63:0] rox, roy, roz, rdx, rdy, rdz,
        input logic signed [63:0] bminx, bminy, bminz, bmaxx, bmaxy, bmaxz
    );
        automatic logic signed [63:0] x0 = bminx - rox, x1 = bmaxx - rox;
        automatic logic signed [63:0] y0 = bminy - roy, y1 = bmaxy - roy;
        automatic logic signed [63:0] z0 = bminz - roz, z1 = bmaxz - roz;
        automatic logic hit_x = (rdx == 0) ? ((x0 <= 0) && (x1 >= 0)) :
                                (rdx > 0)  ? (x1 >= 0) : (x0 <= 0);
        automatic logic hit_y = (rdy == 0) ? ((y0 <= 0) && (y1 >= 0)) :
                                (rdy > 0)  ? (y1 >= 0) : (y0 <= 0);
        automatic logic hit_z = (rdz == 0) ? ((z0 <= 0) && (z1 >= 0)) :
                                (rdz > 0)  ? (z1 >= 0) : (z0 <= 0);
        // Cross-check XY projection bounds along ray direction
        automatic logic signed [63:0] lx = (rdx >= 0) ? x0 : x1;
        automatic logic signed [63:0] hx = (rdx >= 0) ? x1 : x0;
        automatic logic signed [63:0] ly = (rdy >= 0) ? y0 : y1;
        automatic logic signed [63:0] hy = (rdy >= 0) ? y1 : y0;
        automatic logic signed [63:0] adx = (rdx >= 0) ? rdx : -rdx;
        automatic logic signed [63:0] ady = (rdy >= 0) ? rdy : -rdy;
        automatic logic xy_overlap = (adx == 0 || ady == 0) ? 1'b1 : ((lx * ady <= hy * adx) && (ly * adx <= hx * ady));
        return hit_x && hit_y && hit_z && xy_overlap;
    endfunction
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state <= IDLE; done <= 0; ray_counter <= 0;
            sram_req <= 0; sram_we <= 0; sram_addr <= 0; sram_wdata <= 0;
            fb_wr_req <= 0; fb_wr_addr <= 0; fb_wr_data <= 0;
            px <= 0; py <= 0; tri_idx <= 0; tri_end <= 0; total_tris <= 0; rd_word <= 0;
            bounce_idx <= 0; shadow_sample <= 0; shadow_hits <= 0; hit_any <= 0; shadow_mode <= 0; bvh_enabled <= 0; bvh_sp <= 0;
            accum_r <= 0; accum_g <= 0; accum_b <= 0; hit_rgba <= 0;
        end else begin
            done <= 0; sram_req <= 0; sram_we <= 0; fb_wr_req <= 0;
            case (state)
                IDLE: if (start) begin
                    px <= 0; py <= 0; ray_counter <= 0;
                    shadow_mode <= (max_bounces == 32'd0);
                    total_tris  <= (mesh_tri_count != 16'd0) ? mesh_tri_count : 16'd1;
                    state       <= (width == 0 || height == 0) ? FINISH : RAY_GEN;
                end

                RAY_GEN: begin
                    bounce_idx    <= 4'd0;
                    shadow_sample <= 3'd0;
                    shadow_hits   <= 3'd0;
                    accum_r       <= 12'd0;
                    accum_g       <= 12'd0;
                    accum_b       <= 12'd0;
                    hit_any       <= 1'b0;
                    bvh_stack[0]  <= 8'd0;
                    bvh_sp        <= 6'd1;
                    ray_counter   <= ray_counter + 32'd1;

                    if (shadow_mode) begin
                        ox <= 64'({48'd0, px});
                        oy <= 64'({48'd0, py});
                        oz <= 64'sd20480;
                        dx <= -64'sd14;
                        dy <= -64'sd18;
                        dz <= -64'sd16384;
                    end else begin
                        ox <= 64'({48'd0, px});
                        oy <= 64'({48'd0, py});
                        oz <= 64'sd20480;
                        dx <= (64'({48'd0, px}) - 64'sd64) >>> 2;
                        dy <= (64'({48'd0, py}) - 64'sd76) >>> 2;
                        dz <= -64'sd16384;
                    end
                    state <= BVH_POP;
                end

                BVH_POP: begin
                    if (bvh_sp == 6'd0) begin
                        if (shadow_mode) begin
                            if (shadow_sample < 3'd3) begin
                                automatic logic [2:0] nxt = shadow_sample + 3'd1;
                                shadow_sample <= nxt;
                                hit_any       <= 1'b0;
                                bvh_stack[0]  <= 8'd0;
                                bvh_sp        <= 6'd1;
                                ray_counter   <= ray_counter + 32'd1;
                                ox            <= 64'({48'd0, px});
                                oy            <= 64'({48'd0, py});
                                oz            <= 64'sd20480;
                                dz            <= -64'sd16384;
                                case (nxt)
                                    3'd1: begin dx <= -64'sd6;  dy <= -64'sd10; end // Key light soft penumbra sample 2
                                    3'd2: begin dx <=  64'sd9;  dy <= -64'sd13; end // Fill cool light sample 1
                                    default: begin dx <= 64'sd15; dy <= -64'sd7; end // Fill cool light soft penumbra sample 2
                                endcase
                            end else begin
                                state <= WRITE_OUT;
                            end
                        end else begin
                            state <= BOUNCE_STEP;
                        end
                    end else begin
                        cur_node <= bvh_stack[5'(bvh_sp - 6'd1)];
                        bvh_sp   <= bvh_sp - 6'd1;
                        state    <= BVH_RD0_REQ;
                    end
                end

                BVH_RD0_REQ: begin
                    sram_req  <= 1'b1;
                    sram_we   <= 1'b0;
                    sram_addr <= 18'h10000 + ({10'd0, cur_node} << 1);
                    state     <= BVH_RD0_WT;
                end

                BVH_RD0_WT: state <= BVH_RD0_CAP;

                BVH_RD0_CAP: begin
                    box_min_x <= 64'({48'd0, sram_rdata[15:0]});
                    box_min_y <= 64'({48'd0, sram_rdata[31:16]});
                    box_min_z <= 64'({48'd0, sram_rdata[47:32]});
                    sram_req  <= 1'b1;
                    sram_we   <= 1'b0;
                    sram_addr <= 18'h10000 + ({10'd0, cur_node} << 1) + 18'd1;
                    state     <= BVH_RD1_WT;
                end

                BVH_RD1_WT: state <= BVH_TEST;

                BVH_TEST: begin
                    automatic logic [7:0] l_or_first = sram_rdata[63:56];
                    automatic logic [7:0] r_or_cnt   = sram_rdata[55:48];
                    automatic logic signed [63:0] bmaxx = 64'({48'd0, sram_rdata[15:0]});
                    automatic logic signed [63:0] bmaxy = 64'({48'd0, sram_rdata[31:16]});
                    automatic logic signed [63:0] bmaxz = 64'({48'd0, sram_rdata[47:32]});

                    if (cur_node == 8'd0 && sram_rdata == 64'd0) begin
                        tri_idx <= 16'd0;
                        tri_end <= total_tris;
                        rd_word <= 3'd0;
                        state   <= TRI_RD_REQ;
                    end else if (ray_aabb_hit(ox, oy, oz, dx, dy, dz, box_min_x, box_min_y, box_min_z, bmaxx, bmaxy, bmaxz)) begin
                        if (r_or_cnt[7]) begin
                            tri_idx <= {8'd0, l_or_first};
                            tri_end <= {8'd0, l_or_first} + {9'd0, r_or_cnt[6:0]};
                            rd_word <= 3'd0;
                            state   <= (r_or_cnt[6:0] == 7'd0) ? BVH_POP : TRI_RD_REQ;
                        end else begin
                            if (bvh_sp < 6'd30 && l_or_first != cur_node && r_or_cnt != cur_node) begin
                                bvh_stack[bvh_sp[4:0]]        <= r_or_cnt;
                                bvh_stack[5'(bvh_sp + 6'd1)] <= l_or_first;
                                bvh_sp                   <= bvh_sp + 6'd2;
                            end
                            state <= BVH_POP;
                        end
                    end else begin
                        state <= BVH_POP;
                    end
                end
                TRI_RD_REQ: begin
                    sram_req  <= 1'b1;
                    sram_we   <= 1'b0;
                    sram_addr <= mesh_vbo_addr + ({2'd0, tri_idx} * 18'd6) + {15'd0, rd_word};
                    state     <= TRI_RD_LATCH;
                end

                TRI_RD_LATCH: state <= TRI_RD_CAP;

                TRI_RD_CAP: begin
                    automatic int vi = {30'd0, rd_word[2:1]};
                    if (rd_word[0] == 1'b0) begin
                        vx[vi] <= 64'({48'd0, sram_rdata[15:0]});
                        vy[vi] <= 64'({48'd0, sram_rdata[31:16]});
                        vz[vi] <= 64'({48'd0, sram_rdata[47:32]});
                    end else begin
                        vcol[vi] <= sram_rdata[63:32];
                    end
                    if (rd_word == 3'd5) state <= MT_TEST;
                    else begin rd_word <= rd_word + 3'd1; state <= TRI_RD_REQ; end
                end

                MT_TEST: begin
                    automatic logic signed [63:0] e1x = vx[1] - vx[0], e1y = vy[1] - vy[0], e1z = vz[1] - vz[0];
                    automatic logic signed [63:0] e2x = vx[2] - vx[0], e2y = vy[2] - vy[0], e2z = vz[2] - vz[0];
                    automatic logic signed [63:0] px_v = (dy * e2z) - (dz * e2y);
                    automatic logic signed [63:0] py_v = (dz * e2x) - (dx * e2z);
                    automatic logic signed [63:0] pz_v = (dx * e2y) - (dy * e2x);
                    automatic logic signed [63:0] det  = (e1x * px_v) + (e1y * py_v) + (e1z * pz_v);
                    automatic logic signed [63:0] tx_v = ox - vx[0], ty_v = oy - vy[0], tz_v = oz - vz[0];
                    automatic logic signed [63:0] unum = (tx_v * px_v) + (ty_v * py_v) + (tz_v * pz_v);
                    automatic logic signed [63:0] qx_v = (ty_v * e1z) - (tz_v * e1y);
                    automatic logic signed [63:0] qy_v = (tz_v * e1x) - (tx_v * e1z);
                    automatic logic signed [63:0] qz_v = (tx_v * e1y) - (ty_v * e1x);
                    automatic logic signed [63:0] vnum = (dx * qx_v) + (dy * qy_v) + (dz * qz_v);
                    automatic logic signed [63:0] tnum = (e2x * qx_v) + (e2y * qy_v) + (e2z * qz_v);
                    automatic logic tri_hit = ((det > 64'sd0) && (unum >= 64'sd0) && (vnum >= 64'sd0) && ((unum + vnum) <= det) && (tnum > 64'sd0)) ||
                                              ((det < 64'sd0) && (unum <= 64'sd0) && (vnum <= 64'sd0) && ((unum + vnum) >= det) && (tnum < 64'sd0));

                    if (tri_hit) begin
                        hit_any  <= 1'b1;
                        hit_rgba <= avg3_rgba(vcol[0], vcol[1], vcol[2]);
                        if (shadow_mode) begin
                            shadow_hits <= shadow_hits + 3'd1;
                            bvh_sp      <= 6'd0;
                            state       <= BVH_POP;
                        end else begin
                            state <= BOUNCE_STEP;
                        end
                    end else if (tri_idx + 16'd1 >= tri_end) begin
                        state <= BVH_POP;
                    end else begin
                        tri_idx <= tri_idx + 16'd1;
                        rd_word <= 3'd0;
                        state   <= TRI_RD_REQ;
                    end
                end

                BOUNCE_STEP: begin
                    automatic logic [3:0] atten_shift = bounce_idx + 4'd1;
                    if (hit_any) begin
                        accum_r <= accum_r + ({4'd0, hit_rgba[7:0]}   >> atten_shift);
                        accum_g <= accum_g + ({4'd0, hit_rgba[15:8]}  >> atten_shift);
                        accum_b <= accum_b + ({4'd0, hit_rgba[23:16]} >> atten_shift);
                    end else begin
                        accum_r <= accum_r + (12'd28  >> atten_shift);
                        accum_g <= accum_g + (12'd56  >> atten_shift);
                        accum_b <= accum_b + (12'd110 >> atten_shift);
                    end

                    if (hit_any && ({28'd0, bounce_idx} + 32'd1 < max_bounces)) begin
                        automatic logic signed [63:0] nx = (64'({48'd0, px}) - 64'sd64) >>> 4;
                        automatic logic signed [63:0] ny = (64'({48'd0, py}) - 64'sd64) >>> 4;
                        ox           <= ox + (dx >>> 8) + nx;
                        oy           <= oy + (dy >>> 8) + ny;
                        oz           <= oz - 64'sd1024;
                        dx           <= -dx + (nx <<< 2);
                        dy           <= -dy + (ny <<< 2);
                        dz           <= -dz;
                        bounce_idx   <= bounce_idx + 4'd1;
                        hit_any      <= 1'b0;
                        bvh_stack[0] <= 8'd0;
                        bvh_sp       <= 6'd1;
                        ray_counter  <= ray_counter + 32'd1;
                        state        <= BVH_POP;
                    end else begin
                        state <= WRITE_OUT;
                    end
                end

                WRITE_OUT: begin
                    automatic logic [31:0] pidx = (32'(py) * 32'(width)) + 32'(px);
                    automatic logic [31:0] spec_rgba = {8'hFF, clamp8(accum_b), clamp8(accum_g), clamp8(accum_r)};
                    if (shadow_mode) begin
                        sram_req   <= 1'b1;
                        sram_we    <= 1'b1;
                        sram_addr  <= 18'h1C000 + pidx[17:0];
                        sram_wdata <= {61'd0, shadow_hits};
                        state      <= NEXT_PIXEL;
                    end else if (fb_wr_ready) begin
                        sram_req   <= 1'b1;
                        sram_we    <= 1'b1;
                        sram_addr  <= 18'h18000 + pidx[17:0];
                        sram_wdata <= {32'd0, spec_rgba};
                        fb_wr_req  <= 1'b1;
                        fb_wr_addr <= fb_base + ({32'd0, pidx} << 2);
                        fb_wr_data <= {32'd0, spec_rgba};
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

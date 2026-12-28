`timescale 1ns/1ps

module tile_rasterizer (
    input  logic        clk,
    input  logic        rst_n,
    input  logic        start,
    input  logic [31:0] vert_count,
    input  logic [31:0] inst_count,
    input  logic [17:0] mesh_vbo_addr,
    input  logic [15:0] mesh_tri_count,
    input  logic [63:0] fb_base,
    input  logic [15:0] fb_width,
    input  logic [15:0] fb_height,
    output logic        done,

    input  logic        use_shader_shade,
    output logic        tile_disp_req,
    output logic [15:0] tile_base_x,
    output logic [15:0] tile_base_y,
    output logic [63:0] tile_lane_uv [0:7],
    output logic [31:0] tile_lane_vcol [0:7],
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

    typedef enum logic [4:0] {
        IDLE, Z_CLEAR, INST_RD_REQ, INST_RD_LATCH, INST_RD_CAP,
        V_RD_REQ, V_RD_LATCH, V_RD_CAP, TRI_SETUP,
        TILE_START_ROW, TILE_WAIT_SHADE,
        Z_READ, Z_LATCH, Z_WAIT, C_READ, C_LATCH, C_WAIT, S_READ, S_LATCH, S_WAIT, ROP_BLEND_WRITE, NEXT_LANE,
        NEXT_TRI, FINISH
    } state_t;

    state_t state;
    logic [15:0] tri_idx, total_tris, cur_inst, total_insts;
    logic signed [31:0] inst_dx, inst_dy, inst_dz;
    logic [15:0] inst_tint;
    logic [2:0]  v_word_idx;
    logic signed [31:0] vx [0:2], vy [0:2], vz [0:2];
    logic signed [31:0] vu_q16 [0:2], vv_q16 [0:2], w_inv [0:2];
    logic [31:0] vcol [0:2];
    logic signed [31:0] area2;
    logic [15:0] min_tx, max_tx, min_ty, max_ty;

    logic [15:0] tx, ty, cur_px, cur_py, frag_z;
    logic [2:0]  ry, lx;
    logic [7:0]  lane_cov;
    logic [15:0] lane_z   [0:7];
    logic [31:0] lane_col [0:7];
    logic [31:0] cur_pidx, final_rgba, z_clr_idx;

    function automatic logic [7:0] alpha_blend_ch(input logic [7:0] src, input logic [7:0] dst, input logic [7:0] a);
        automatic logic [15:0] inv_a = 16'd255 - {8'd0, a};
        automatic logic [15:0] acc   = ({8'd0, src} * {8'd0, a}) + ({8'd0, dst} * inv_a) + 16'd128;
        return acc[15:8];
    endfunction

    function automatic logic signed [31:0] edge_fn(input logic signed [31:0] ax, input logic signed [31:0] ay,
                                                   input logic signed [31:0] bx, input logic signed [31:0] by,
                                                   input logic signed [31:0] px, input logic signed [31:0] py);
        return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
    endfunction

    function automatic logic [2:0] msaa4x_rgss_cov(
        input logic signed [31:0] ax, input logic signed [31:0] ay,
        input logic signed [31:0] bx, input logic signed [31:0] by,
        input logic signed [31:0] cx, input logic signed [31:0] cy,
        input logic signed [31:0] px, input logic signed [31:0] py,
        input logic signed [31:0] a2
    );
        automatic logic signed [31:0] bx4 = (px <<< 2) + 32'sd2;
        automatic logic signed [31:0] by4 = (py <<< 2) + 32'sd2;
        automatic logic signed [31:0] ax4 = ax <<< 2, ay4 = ay <<< 2;
        automatic logic signed [31:0] vx4 = bx <<< 2, vy4 = by <<< 2;
        automatic logic signed [31:0] cx4 = cx <<< 2, cy4 = cy <<< 2;
        automatic logic [2:0] cnt = 3'd0;
        automatic int ox[0:3] = '{-1,  3, -3,  1};
        automatic int oy[0:3] = '{-3, -1,  1,  3};
        for (int k = 0; k < 4; k++) begin
            automatic logic signed [31:0] sx = bx4 + ox[k];
            automatic logic signed [31:0] sy = by4 + oy[k];
            automatic logic signed [31:0] e0 = edge_fn(vx4, vy4, cx4, cy4, sx, sy);
            automatic logic signed [31:0] e1 = edge_fn(cx4, cy4, ax4, ay4, sx, sy);
            automatic logic signed [31:0] e2 = edge_fn(ax4, ay4, vx4, vy4, sx, sy);
            if (((a2 > 0) && (e0 >= 0) && (e1 >= 0) && (e2 >= 0)) ||
                ((a2 < 0) && (e0 <= 0) && (e1 <= 0) && (e2 <= 0)))
                cnt = cnt + 3'd1;
        end
        return cnt;
    endfunction

    function automatic logic [2:0] calc_mip_lod(input logic signed [31:0] du_q16);
        automatic logic [31:0] adu = (du_q16 < 0) ? -du_q16 : du_q16;
        if      (adu >= 32'h0008_0000) return 3'd3; // >= 8 texels/px -> 8x8 mip
        else if (adu >= 32'h0004_0000) return 3'd2; // >= 4 texels/px -> 16x16 mip
        else if (adu >= 32'h0002_0000) return 3'd1; // >= 2 texels/px -> 32x32 mip
        else                           return 3'd0; // <  2 texels/px -> 64x64 base mip
    endfunction

    function automatic logic [7:0] persp_interp_u8(input logic signed [63:0] w0, input logic signed [63:0] w1,
                                                   input logic signed [63:0] w2, input logic signed [63:0] wsum,
                                                   input logic [7:0] c0, input logic [7:0] c1, input logic [7:0] c2);
        automatic logic signed [63:0] num = (w0 * 64'({56'd0, c0})) + (w1 * 64'({56'd0, c1})) + (w2 * 64'({56'd0, c2}));
        automatic logic signed [63:0] q   = (wsum != 0) ? (num / wsum) : 64'({56'd0, c0});
        return (q < 0) ? 8'd0 : ((q > 64'sd255) ? 8'd255 : q[7:0]);
    endfunction

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state <= IDLE; done <= 0; fb_wr_req <= 0; tile_disp_req <= 0;
            sram_req <= 0; sram_we <= 0; sram_addr <= 0; sram_wdata <= 0;
            tile_base_x <= 0; tile_base_y <= 0; tx <= 0; ty <= 0; ry <= 0; lx <= 0;
            tri_idx <= 0; total_tris <= 0; cur_inst <= 0; total_insts <= 1; inst_dx <= 0; inst_dy <= 0; inst_dz <= 0; inst_tint <= 0; v_word_idx <= 0;
        end else begin
            done <= 0; fb_wr_req <= 0; tile_disp_req <= 0; sram_req <= 0; sram_we <= 0;
            case (state)
                IDLE: if (start) begin
                    automatic logic [15:0] ntris = (mesh_tri_count != 16'd0) ? mesh_tri_count : vert_count[15:0];
                    automatic logic [15:0] ninst = (inst_count[15:0] != 16'd0) ? inst_count[15:0] : 16'd1;
                    if (fb_width == 0 || fb_height == 0 || ntris == 0) state <= FINISH;
                    else begin
                        tri_idx <= 16'd0; total_tris <= ntris; cur_inst <= 16'd0; total_insts <= ninst;
                        inst_dx <= 32'sd0; inst_dy <= 32'sd0; inst_dz <= 32'sd0; inst_tint <= 16'd0;
                        v_word_idx <= 3'd0; z_clr_idx <= 32'd0;
                        state <= inst_count[16] ? Z_CLEAR : ((ninst > 16'd1) ? INST_RD_REQ : V_RD_REQ);
                    end
                end
                Z_CLEAR: begin
                    automatic logic [31:0] total_px = 32'(fb_width) * 32'(fb_height);
                    if (z_clr_idx >= total_px) begin
                        state <= (total_insts > 16'd1) ? INST_RD_REQ : V_RD_REQ;
                    end else begin
                        sram_req   <= 1'b1;
                        sram_we    <= 1'b1;
                        sram_addr  <= 18'h20000 + z_clr_idx[17:0];
                        sram_wdata <= 64'h0000_0000_0000_FFFF;
                        z_clr_idx  <= z_clr_idx + 32'd1;
                    end
                end
                INST_RD_REQ: begin
                    sram_req <= 1'b1; sram_we <= 1'b0;
                    sram_addr <= 18'h08000 + {2'd0, cur_inst};
                    state <= INST_RD_LATCH;
                end
                INST_RD_LATCH: state <= INST_RD_CAP;
                INST_RD_CAP: begin
                    inst_dx   <= {{16{sram_rdata[15]}}, sram_rdata[15:0]};
                    inst_dy   <= {{16{sram_rdata[31]}}, sram_rdata[31:16]};
                    inst_dz   <= {{16{sram_rdata[47]}}, sram_rdata[47:32]};
                    inst_tint <= sram_rdata[63:48];
                    state     <= V_RD_REQ;
                end
                V_RD_REQ: begin
                    sram_req <= 1'b1; sram_we <= 1'b0;
                    sram_addr <= mesh_vbo_addr + ({2'd0, tri_idx} * 18'd6) + {15'd0, v_word_idx};
                    state <= V_RD_LATCH;
                end
                V_RD_LATCH: state <= V_RD_CAP;
                V_RD_CAP: begin
                    automatic int vi = {30'd0, v_word_idx[2:1]};
                    if (v_word_idx[0] == 1'b0) begin
                        automatic logic signed [31:0] tz = {16'd0, sram_rdata[47:32]} + inst_dz;
                        automatic logic [15:0] z_eff = (tz < 32'sd256) ? 16'h0100 : ((tz > 32'sd65535) ? 16'hFFFF : tz[15:0]);
                        vx[vi]    <= {16'd0, sram_rdata[15:0]} + inst_dx;
                        vy[vi]    <= {16'd0, sram_rdata[31:16]} + inst_dy;
                        vz[vi]    <= {16'd0, z_eff};
                        w_inv[vi] <= 32'sd1073741824 / {16'd0, z_eff}; // Q30 / Z16 = Q14 reciprocal depth
                    end else begin
                        automatic logic [31:0] rc = sram_rdata[63:32];
                        vu_q16[vi] <= {8'd0, sram_rdata[15:0], 8'd0};  // Q8.8 -> Q16.16
                        vv_q16[vi] <= {8'd0, sram_rdata[31:16], 8'd0}; // Q8.8 -> Q16.16
                        if (inst_tint != 16'd0) begin
                            automatic logic [13:0] tr = ({6'd0, rc[7:0]}   * {9'd0, inst_tint[4:0]})   >> 5;
                            automatic logic [13:0] tg = ({6'd0, rc[15:8]}  * {9'd0, inst_tint[9:5]})   >> 5;
                            automatic logic [13:0] tb = ({6'd0, rc[23:16]} * {9'd0, inst_tint[14:10]}) >> 5;
                            vcol[vi] <= {rc[31:24], (tb > 14'd255 ? 8'd255 : tb[7:0]), (tg > 14'd255 ? 8'd255 : tg[7:0]), (tr > 14'd255 ? 8'd255 : tr[7:0])};
                        end else begin
                            vcol[vi] <= rc;
                        end
                    end
                    if (v_word_idx == 3'd5) state <= TRI_SETUP;
                    else begin v_word_idx <= v_word_idx + 3'd1; state <= V_RD_REQ; end
                end
                TRI_SETUP: begin
                    automatic logic signed [31:0] a2 = edge_fn(vx[0], vy[0], vx[1], vy[1], vx[2], vy[2]);
                    automatic logic signed [31:0] minx = (vx[0] < vx[1]) ? ((vx[0] < vx[2]) ? vx[0] : vx[2]) : ((vx[1] < vx[2]) ? vx[1] : vx[2]);
                    automatic logic signed [31:0] maxx = (vx[0] > vx[1]) ? ((vx[0] > vx[2]) ? vx[0] : vx[2]) : ((vx[1] > vx[2]) ? vx[1] : vx[2]);
                    automatic logic signed [31:0] miny = (vy[0] < vy[1]) ? ((vy[0] < vy[2]) ? vy[0] : vy[2]) : ((vy[1] < vy[2]) ? vy[1] : vy[2]);
                    automatic logic signed [31:0] maxy = (vy[0] > vy[1]) ? ((vy[0] > vy[2]) ? vy[0] : vy[2]) : ((vy[1] > vy[2]) ? vy[1] : vy[2]);
                    area2 <= a2;
                    if (a2 == 32'sd0 || maxx < 0 || maxy < 0 || minx >= int'(fb_width) || miny >= int'(fb_height)) state <= NEXT_TRI;
                    else begin
                        automatic logic [15:0] x0 = (minx < 0) ? 16'd0 : minx[15:0];
                        automatic logic [15:0] y0 = (miny < 0) ? 16'd0 : miny[15:0];
                        automatic logic [15:0] x1 = (maxx >= int'(fb_width))  ? (fb_width  - 16'd1) : maxx[15:0];
                        automatic logic [15:0] y1 = (maxy >= int'(fb_height)) ? (fb_height - 16'd1) : maxy[15:0];
                        min_tx <= {x0[15:3], 3'd0}; min_ty <= {y0[15:3], 3'd0};
                        max_tx <= {x1[15:3], 3'd0}; max_ty <= {y1[15:3], 3'd0};
                        tx <= {x0[15:3], 3'd0}; ty <= {y0[15:3], 3'd0};
                        ry <= 3'd0; lx <= 3'd0; state <= TILE_START_ROW;
                    end
                end
                TILE_START_ROW: begin
                    automatic logic [7:0] cov = 8'd0;
                    tile_base_x <= tx; tile_base_y <= ty + {13'd0, ry};
                    for (int i = 0; i < 8; i++) begin
                        automatic logic signed [31:0] px = int'(tx) + i;
                        automatic logic signed [31:0] py = int'(ty) + int'(ry);
                        automatic logic signed [31:0] e0 = edge_fn(vx[1], vy[1], vx[2], vy[2], px, py);
                        automatic logic signed [31:0] e1 = edge_fn(vx[2], vy[2], vx[0], vy[0], px, py);
                        automatic logic signed [31:0] e2 = edge_fn(vx[0], vy[0], vx[1], vy[1], px, py);
                        automatic logic [2:0] scov = ((px >= 0) && (py >= 0) && (px < int'(fb_width)) && (py < int'(fb_height)))
                                                     ? msaa4x_rgss_cov(vx[0], vy[0], vx[1], vy[1], vx[2], vy[2], px, py, area2)
                                                     : 3'd0;
                        automatic logic hit = (scov != 3'd0);
                        cov[i] = hit;
                        if (hit) begin
                            automatic logic signed [63:0] z_interp = ((64'(e0) * 64'(vz[0])) + (64'(e1) * 64'(vz[1])) + (64'(e2) * 64'(vz[2]))) / 64'(area2);
                            automatic logic signed [63:0] w0 = 64'(e0) * 64'(w_inv[0]);
                            automatic logic signed [63:0] w1 = 64'(e1) * 64'(w_inv[1]);
                            automatic logic signed [63:0] w2 = 64'(e2) * 64'(w_inv[2]);
                            automatic logic signed [63:0] wsum = w0 + w1 + w2;
                            automatic logic signed [63:0] u_num = (w0 * 64'(vu_q16[0])) + (w1 * 64'(vu_q16[1])) + (w2 * 64'(vu_q16[2]));
                            automatic logic signed [63:0] v_num = (w0 * 64'(vv_q16[0])) + (w1 * 64'(vv_q16[1])) + (w2 * 64'(vv_q16[2]));
                            automatic logic signed [63:0] u_q16 = (wsum != 0) ? (u_num / wsum) : 64'(vu_q16[0]);
                            automatic logic signed [63:0] v_q16 = (wsum != 0) ? (v_num / wsum) : 64'(vv_q16[0]);
                            automatic logic [7:0] ir = persp_interp_u8(w0, w1, w2, wsum, vcol[0][7:0],   vcol[1][7:0],   vcol[2][7:0]);
                            automatic logic [7:0] ig = persp_interp_u8(w0, w1, w2, wsum, vcol[0][15:8],  vcol[1][15:8],  vcol[2][15:8]);
                            automatic logic [7:0] ib = persp_interp_u8(w0, w1, w2, wsum, vcol[0][23:16], vcol[1][23:16], vcol[2][23:16]);
                            automatic logic [7:0] ia_raw = persp_interp_u8(w0, w1, w2, wsum, vcol[0][31:24], vcol[1][31:24], vcol[2][31:24]);
                            automatic logic [10:0] ia_msaa = ({3'd0, ia_raw} * {8'd0, scov}) >> 2;
                            automatic logic [7:0] ia = ia_msaa[7:0];
                            automatic logic signed [63:0] du_step64 = (wsum != 0) ? ((64'(w_inv[1] - w_inv[0]) * 64'(vu_q16[1] - vu_q16[0])) / wsum) : 64'sd0;
                            automatic logic [2:0] lod = calc_mip_lod(du_step64[31:0]);
                            lane_z[i]         <= z_interp[15:0];
                            lane_col[i]       <= {ia, ib, ig, ir};
                            tile_lane_uv[i]   <= {lod, 5'd0, v_q16[23:0], u_q16[31:0]};
                            tile_lane_vcol[i] <= {ia, ib, ig, ir};
                        end else begin
                            lane_z[i] <= 16'hFFFF; lane_col[i] <= 32'd0;
                            tile_lane_uv[i] <= 64'd0; tile_lane_vcol[i] <= 32'd0;
                        end
                    end
                    lane_cov <= cov;
                    if (cov == 8'd0) begin lx <= 3'd7; state <= NEXT_LANE; end
                    else if (use_shader_shade && inst_count[16]) begin tile_disp_req <= 1'b1; state <= TILE_WAIT_SHADE; end
                    else begin lx <= 3'd0; state <= Z_READ; end
                end
                TILE_WAIT_SHADE: if (tile_disp_done) begin
                    for (int i = 0; i < 8; i++) if (lane_cov[i]) lane_col[i] <= tile_lane_rgba[i];
                    lx <= 3'd0; state <= Z_READ;
                end
                Z_READ: begin
                    automatic logic [15:0] px = tx + {13'd0, lx};
                    automatic logic [15:0] py = ty + {13'd0, ry};
                    automatic logic [31:0] sc = lane_col[lx];
                    if (lane_cov[lx] && sc[31:24] != 8'd0) begin
                        automatic logic [31:0] pidx = (32'(py) * 32'(fb_width)) + 32'(px);
                        cur_px <= px; cur_py <= py; cur_pidx <= pidx; frag_z <= lane_z[lx];
                        sram_req <= 1'b1; sram_we <= 1'b0; sram_addr <= 18'h20000 + pidx[17:0];
                        state <= Z_LATCH;
                    end else state <= NEXT_LANE;
                end
                Z_LATCH: state <= Z_WAIT;
                Z_WAIT: begin
                    automatic logic [15:0] sz = (sram_rdata[15:0] == 16'd0) ? 16'hFFFF : sram_rdata[15:0];
                    if (frag_z < sz) begin
                        sram_req <= 1'b1; sram_we <= 1'b1; sram_addr <= 18'h20000 + cur_pidx[17:0]; sram_wdata <= {48'd0, frag_z};
                        state <= C_READ;
                    end else state <= NEXT_LANE;
                end
                C_READ: begin sram_req <= 1'b1; sram_we <= 1'b0; sram_addr <= 18'h14000 + cur_pidx[17:0]; state <= C_LATCH; end
                C_LATCH: state <= C_WAIT;
                C_WAIT: begin
                    automatic logic [31:0] sc = lane_col[lx];
                    automatic logic [31:0] dc = sram_rdata[31:0];
                    automatic logic [7:0]  sa = sc[31:24];
                    if (sa == 8'hFF) final_rgba <= sc;
                    else final_rgba <= {8'hFF, alpha_blend_ch(sc[23:16], dc[23:16], sa), alpha_blend_ch(sc[15:8], dc[15:8], sa), alpha_blend_ch(sc[7:0], dc[7:0], sa)};
                    state <= S_READ;
                end
                S_READ: begin sram_req <= 1'b1; sram_we <= 1'b0; sram_addr <= 18'h1C000 + cur_pidx[17:0]; state <= S_LATCH; end
                S_LATCH: state <= S_WAIT;
                S_WAIT: begin
                    // Modulate receiver geometry (frag_z >= 0x3000) with 5-level dual-light soft penumbra (0..4 hits)
                    automatic logic [2:0] sh_cnt = sram_rdata[2:0];
                    if ((sh_cnt != 3'd0) && (frag_z >= 16'h3000)) begin
                        automatic logic [15:0] kr = (sh_cnt == 3'd1) ? 16'd216 : (sh_cnt == 3'd2) ? 16'd178 : (sh_cnt == 3'd3) ? 16'd142 : 16'd104;
                        automatic logic [15:0] kg = (sh_cnt == 3'd1) ? 16'd218 : (sh_cnt == 3'd2) ? 16'd182 : (sh_cnt == 3'd3) ? 16'd148 : 16'd112;
                        automatic logic [15:0] kb = (sh_cnt == 3'd1) ? 16'd224 : (sh_cnt == 3'd2) ? 16'd194 : (sh_cnt == 3'd3) ? 16'd164 : 16'd134;
                        automatic logic [15:0] sr = {8'd0, final_rgba[7:0]}   * kr;
                        automatic logic [15:0] sg = {8'd0, final_rgba[15:8]}  * kg;
                        automatic logic [15:0] sb = {8'd0, final_rgba[23:16]} * kb;
                        final_rgba <= {final_rgba[31:24], sb[15:8], sg[15:8], sr[15:8]};
                    end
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
                            if (tx >= max_tx) begin
                                tx <= min_tx;
                                if (ty >= max_ty) state <= NEXT_TRI;
                                else begin ty <= ty + 16'd8; state <= TILE_START_ROW; end
                            end else begin tx <= tx + 16'd8; state <= TILE_START_ROW; end
                        end else begin ry <= ry + 3'd1; state <= TILE_START_ROW; end
                    end else begin lx <= lx + 3'd1; state <= Z_READ; end
                end
                NEXT_TRI: begin
                    if (tri_idx + 16'd1 < total_tris) begin
                        tri_idx <= tri_idx + 16'd1; v_word_idx <= 3'd0; state <= V_RD_REQ;
                    end else if (cur_inst + 16'd1 < total_insts) begin
                        cur_inst <= cur_inst + 16'd1; tri_idx <= 16'd0; v_word_idx <= 3'd0; state <= INST_RD_REQ;
                    end else begin
                        state <= FINISH;
                    end
                end
                FINISH: begin done <= 1; state <= IDLE; end
                default: state <= IDLE;
            endcase
        end
    end
endmodule

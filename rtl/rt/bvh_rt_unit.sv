`timescale 1ns/1ps

module bvh_rt_unit (
    input  logic        clk,
    input  logic        rst_n,

    input  logic        start,
    input  logic [15:0] width,
    input  logic [15:0] height,
    input  logic [31:0] max_bounces, // 0 = Hybrid Shadow Mask Mode (writes L1 SRAM 0x18000)
    input  logic [17:0] mesh_vbo_addr,
    input  logic [15:0] mesh_tri_count,
    input  logic [63:0] fb_base,
    output logic        done,
    output logic [31:0] ray_counter,

    // L1 Scratchpad SRAM Port (mesh_vbo_addr = 3D VBO Tris, 0x18000 = Shadow Mask Output)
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
        IDLE, RAY_GEN, TRI_RD_REQ, TRI_RD_LATCH, TRI_RD_CAP, MT_TEST, WRITE_OUT, NEXT_PIXEL, FINISH
    } state_t;

    state_t state;
    logic [15:0] px, py, tri_idx, total_tris;
    logic [2:0]  v_word_idx;
    logic        occluded;

    logic signed [63:0] ox, oy, oz;
    logic signed [63:0] dx, dy, dz;
    logic signed [63:0] vx [0:2], vy [0:2], vz [0:2];

    function automatic logic mt_intersect(
        input logic signed [63:0] r_ox, input logic signed [63:0] r_oy, input logic signed [63:0] r_oz,
        input logic signed [63:0] r_dx, input logic signed [63:0] r_dy, input logic signed [63:0] r_dz,
        input logic signed [63:0] v0x,  input logic signed [63:0] v0y,  input logic signed [63:0] v0z,
        input logic signed [63:0] v1x,  input logic signed [63:0] v1y,  input logic signed [63:0] v1z,
        input logic signed [63:0] v2x,  input logic signed [63:0] v2y,  input logic signed [63:0] v2z
    );
        automatic logic signed [63:0] e1x = v1x - v0x, e1y = v1y - v0y, e1z = v1z - v0z;
        automatic logic signed [63:0] e2x = v2x - v0x, e2y = v2y - v0y, e2z = v2z - v0z;
        // P = D x E2
        automatic logic signed [63:0] px_v = (r_dy * e2z) - (r_dz * e2y);
        automatic logic signed [63:0] py_v = (r_dz * e2x) - (r_dx * e2z);
        automatic logic signed [63:0] pz_v = (r_dx * e2y) - (r_dy * e2x);
        // det = E1 . P
        automatic logic signed [63:0] det  = (e1x * px_v) + (e1y * py_v) + (e1z * pz_v);
        // T = O - V0
        automatic logic signed [63:0] tx_v = r_ox - v0x, ty_v = r_oy - v0y, tz_v = r_oz - v0z;
        // u_num = T . P
        automatic logic signed [63:0] unum = (tx_v * px_v) + (ty_v * py_v) + (tz_v * pz_v);
        // Q = T x E1
        automatic logic signed [63:0] qx_v = (ty_v * e1z) - (tz_v * e1y);
        automatic logic signed [63:0] qy_v = (tz_v * e1x) - (tx_v * e1z);
        automatic logic signed [63:0] qz_v = (tx_v * e1y) - (ty_v * e1x);
        // v_num = D . Q, t_num = E2 . Q
        automatic logic signed [63:0] vnum = (r_dx * qx_v) + (r_dy * qy_v) + (r_dz * qz_v);
        automatic logic signed [63:0] tnum = (e2x * qx_v) + (e2y * qy_v) + (e2z * qz_v);
        if (det > 64'sd0) begin
            return (unum >= 64'sd0) && (vnum >= 64'sd0) && ((unum + vnum) <= det) && (tnum > 64'sd0);
        end else if (det < 64'sd0) begin
            return (unum <= 64'sd0) && (vnum <= 64'sd0) && ((unum + vnum) >= det) && (tnum < 64'sd0);
        end else begin
            return 1'b0;
        end
    endfunction

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state <= IDLE; done <= 0; ray_counter <= 0;
            sram_req <= 0; sram_we <= 0; sram_addr <= 0; sram_wdata <= 0;
            fb_wr_req <= 0; fb_wr_addr <= 0; fb_wr_data <= 0;
            px <= 0; py <= 0; tri_idx <= 0; total_tris <= 0; v_word_idx <= 0; occluded <= 0;
        end else begin
            done <= 0; sram_req <= 0; sram_we <= 0; fb_wr_req <= 0;
            case (state)
                IDLE: if (start) begin
                    px <= 0; py <= 0; ray_counter <= 0;
                    total_tris <= (mesh_tri_count != 16'd0) ? mesh_tri_count : 16'd1;
                    state <= (width == 0 || height == 0) ? FINISH : RAY_GEN;
                end

                RAY_GEN: begin
                    // 3D shadow ray from floor pixel (px, py, 0x5000) toward directional sun (-10, -14, -0x4000)
                    ox <= 64'({48'd0, px});
                    oy <= 64'({48'd0, py});
                    oz <= 64'sd20480;
                    dx <= -64'sd10;
                    dy <= -64'sd14;
                    dz <= -64'sd16384;
                    tri_idx <= 16'd0;
                    v_word_idx <= 3'd0;
                    occluded <= 1'b0;
                    ray_counter <= ray_counter + 32'd1;
                    state <= TRI_RD_REQ;
                end

                TRI_RD_REQ: begin
                    // Fetch vertex position word (word 0 of each 2-word vertex) from bound VBO
                    sram_req  <= 1'b1;
                    sram_we   <= 1'b0;
                    sram_addr <= mesh_vbo_addr + ({2'd0, tri_idx} * 18'd6) + ({15'd0, v_word_idx} << 1);
                    state     <= TRI_RD_LATCH;
                end

                TRI_RD_LATCH: state <= TRI_RD_CAP;

                TRI_RD_CAP: begin
                    automatic int vi = {29'd0, v_word_idx};
                    vx[vi] <= 64'({48'd0, sram_rdata[15:0]});
                    vy[vi] <= 64'({48'd0, sram_rdata[31:16]});
                    vz[vi] <= 64'({48'd0, sram_rdata[47:32]});
                    if (v_word_idx == 3'd2) begin
                        state <= MT_TEST;
                    end else begin
                        v_word_idx <= v_word_idx + 3'd1;
                        state <= TRI_RD_REQ;
                    end
                end

                MT_TEST: begin
                    if (mt_intersect(ox, oy, oz, dx, dy, dz,
                                     vx[0], vy[0], vz[0],
                                     vx[1], vy[1], vz[1],
                                     vx[2], vy[2], vz[2])) begin
                        occluded <= 1'b1;
                        state    <= WRITE_OUT;
                    end else if (tri_idx + 16'd1 >= total_tris) begin
                        state <= WRITE_OUT;
                    end else begin
                        tri_idx    <= tri_idx + 16'd1;
                        v_word_idx <= 3'd0;
                        state      <= TRI_RD_REQ;
                    end
                end

                WRITE_OUT: begin
                    automatic logic [31:0] pidx = (32'(py) * 32'(width)) + 32'(px);
                    if (max_bounces == 32'd0) begin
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

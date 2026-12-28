`timescale 1ns/1ps

module bwgf_wavefront_sched #(
    parameter int NUM_CORES = 8
) (
    input  logic         clk,
    input  logic         rst_n,

    input  logic         icache_we,
    input  logic [9:0]   icache_waddr,
    input  logic [63:0]  icache_wdata,

    // Command Processor Wavefront Dispatch
    input  logic         dispatch_start,
    input  logic [9:0]   entry_pc,
    input  logic [3:0]   wave_count,
    output logic         all_done,
    output logic         any_fault,
    output logic [7:0]   active_mask,
    output logic [127:0] core0_v254,

    // 8x8 Tile Rasterizer Parallel Pixel Shading Port
    input  logic         tile_disp_req,
    input  logic [15:0]  tile_base_x,
    input  logic [15:0]  tile_base_y,
    output logic         tile_disp_done,
    output logic [31:0]  tile_lane_rgba [0:7],

    // Arbitrated L1 Scratchpad SRAM Port
    output logic         sram_req,
    output logic         sram_we,
    output logic [17:0]  sram_addr,
    output logic [63:0]  sram_wdata,
    input  logic [63:0]  sram_rdata
);

    logic [NUM_CORES-1:0] core_start, core_done, core_fault;
    logic [NUM_CORES-1:0] core_sram_req, core_sram_we, core_sram_grant;
    logic [17:0]          core_sram_addr  [0:NUM_CORES-1];
    logic [63:0]          core_sram_wdata [0:NUM_CORES-1];
    logic [127:0]         core_out_v254   [0:NUM_CORES-1];

    assign core0_v254 = core_out_v254[0];
    always_comb for (int i = 0; i < 8; i++) tile_lane_rgba[i] = core_out_v254[i][31:0];

    logic [2:0] grant_idx, prev_grant_idx;
    logic       grant_valid, prev_grant_valid;

    always_comb begin
        grant_valid = 1'b0; grant_idx = 3'd0;
        for (int i = 0; i < NUM_CORES; i++) begin
            if (!grant_valid && core_sram_req[i]) begin grant_valid = 1'b1; grant_idx = i[2:0]; end
        end
        sram_req   = grant_valid;
        sram_we    = grant_valid ? core_sram_we[grant_idx]    : 1'b0;
        sram_addr  = grant_valid ? core_sram_addr[grant_idx]  : 18'd0;
        sram_wdata = grant_valid ? core_sram_wdata[grant_idx] : 64'd0;
        for (int i = 0; i < NUM_CORES; i++) begin
            core_sram_grant[i] = (grant_valid && (grant_idx == i[2:0]) && core_sram_we[i]) ||
                                 (prev_grant_valid && (prev_grant_idx == i[2:0]));
        end
    end

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin prev_grant_valid <= 0; prev_grant_idx <= 0; end
        else begin prev_grant_valid <= grant_valid && !core_sram_we[grant_idx]; prev_grant_idx <= grant_idx; end
    end

    logic running, tile_mode;
    logic [7:0] pending_mask;
    assign active_mask = pending_mask;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            running <= 0; tile_mode <= 0; pending_mask <= 0; core_start <= 0;
            all_done <= 0; any_fault <= 0; tile_disp_done <= 0;
        end else begin
            all_done <= 0; tile_disp_done <= 0; core_start <= '0;
            if ((dispatch_start || tile_disp_req) && !running) begin
                automatic int count = tile_disp_req ? 8 : ((wave_count == 4'd0 || wave_count > 4'd8) ? 8 : int'(wave_count));
                automatic logic [7:0] mask = 8'd0;
                for (int i = 0; i < 8; i++) if (i < count) mask[i] = 1'b1;
                core_start <= mask; pending_mask <= mask; any_fault <= 0;
                running <= 1; tile_mode <= tile_disp_req;
            end else if (running) begin
                automatic logic [7:0] next_mask = pending_mask & ~core_done;
                if (|core_fault) any_fault <= 1'b1;
                pending_mask <= next_mask;
                if (next_mask == 8'd0) begin
                    running <= 0;
                    if (tile_mode) tile_disp_done <= 1;
                    else           all_done       <= 1;
                end
            end
        end
    end

    genvar g;
    generate
        for (g = 0; g < NUM_CORES; g++) begin : gen_shader_cores
            wire [15:0] lane_x = tile_base_x + 16'(g);
            wire [127:0] init_pos = tile_mode ? {64'd0, 16'd0, tile_base_y, 16'd0, lane_x} : {96'd0, 32'(g)};
            wire [127:0] init_uv  = {64'd0, {10'd0, tile_base_y[5:0], 16'd0}, {10'd0, lane_x[5:0], 16'd0}};
            bwgf_shader_core u_core (
                .clk(clk), .rst_n(rst_n), .icache_we(icache_we), .icache_waddr(icache_waddr), .icache_wdata(icache_wdata),
                .wave_start(core_start[g]), .entry_pc(tile_mode ? 10'd0 : entry_pc),
                .init_v250(init_pos), .init_v251(128'd0), .init_v252(init_uv),
                .wave_done(core_done[g]), .wave_fault(core_fault[g]), .out_v254(core_out_v254[g]),
                .sram_req(core_sram_req[g]), .sram_we(core_sram_we[g]), .sram_addr(core_sram_addr[g]),
                .sram_wdata(core_sram_wdata[g]), .sram_grant(core_sram_grant[g]), .sram_rdata(sram_rdata)
            );
        end
    endgenerate
endmodule

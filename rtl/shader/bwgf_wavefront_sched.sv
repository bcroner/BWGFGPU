`timescale 1ns/1ps

// 8-Core Parallel Wavefront Scheduler & L1 SRAM Arbiter
module bwgf_wavefront_sched #(
    parameter int NUM_CORES = 8
) (
    input  logic         clk,
    input  logic         rst_n,

    // Broadcast I-Cache Load Port
    input  logic         icache_we,
    input  logic [9:0]   icache_waddr,
    input  logic [63:0]  icache_wdata,

    // Dispatch Interface from Command Processor
    input  logic         dispatch_start,
    input  logic [9:0]   entry_pc,
    input  logic [3:0]   wave_count,   // 0 => all 8 cores, else 1..8
    output logic         all_done,
    output logic         any_fault,
    output logic [7:0]   active_mask,
    output logic [127:0] core0_v254,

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

    // Priority L1 SRAM Arbiter (1-cycle registered SRAM read latency)
    logic [2:0] grant_idx, prev_grant_idx;
    logic       grant_valid, prev_grant_valid;

    always_comb begin
        grant_valid = 1'b0;
        grant_idx   = 3'd0;
        for (int i = 0; i < NUM_CORES; i++) begin
            if (!grant_valid && core_sram_req[i]) begin
                grant_valid = 1'b1;
                grant_idx   = i[2:0];
            end
        end
        sram_req   = grant_valid;
        sram_we    = grant_valid ? core_sram_we[grant_idx]    : 1'b0;
        sram_addr  = grant_valid ? core_sram_addr[grant_idx]  : 18'd0;
        sram_wdata = grant_valid ? core_sram_wdata[grant_idx] : 64'd0;

        for (int i = 0; i < NUM_CORES; i++) begin
            // Write grants immediately; read grants 1 cycle after address issue when sram_rdata is valid
            core_sram_grant[i] = (grant_valid && (grant_idx == i[2:0]) && core_sram_we[i]) ||
                                 (prev_grant_valid && (prev_grant_idx == i[2:0]));
        end
    end

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            prev_grant_valid <= 1'b0;
            prev_grant_idx   <= 3'd0;
        end else begin
            prev_grant_valid <= grant_valid && !core_sram_we[grant_idx];
            prev_grant_idx   <= grant_idx;
        end
    end

    // Wavefront Dispatch & Completion Tracker
    logic running;
    logic [7:0] pending_mask;
    assign active_mask = pending_mask;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            running      <= 1'b0;
            pending_mask <= 8'd0;
            core_start   <= '0;
            all_done     <= 1'b0;
            any_fault    <= 1'b0;
        end else begin
            all_done   <= 1'b0;
            core_start <= '0;

            if (dispatch_start && !running) begin
                automatic int count = (wave_count == 4'd0 || wave_count > 4'd8) ? 8 : int'(wave_count);
                automatic logic [7:0] mask = 8'd0;
                for (int i = 0; i < 8; i++) if (i < count) mask[i] = 1'b1;
                core_start   <= mask;
                pending_mask <= mask;
                any_fault    <= 1'b0;
                running      <= 1'b1;
            end else if (running) begin
                automatic logic [7:0] next_mask = pending_mask & ~core_done;
                if (|core_fault) any_fault <= 1'b1;
                pending_mask <= next_mask;
                if (next_mask == 8'd0) begin
                    running  <= 1'b0;
                    all_done <= 1'b1;
                end
            end
        end
    end

    genvar g;
    generate
        for (g = 0; g < NUM_CORES; g++) begin : gen_shader_cores
            // Inject hardware core/wavefront ID g into v250.x
            wire [127:0] wave_init_v250 = {96'd0, 32'(g)};
            bwgf_shader_core u_core (
                .clk          (clk),
                .rst_n        (rst_n),
                .icache_we    (icache_we),
                .icache_waddr (icache_waddr),
                .icache_wdata (icache_wdata),
                .wave_start   (core_start[g]),
                .entry_pc     (entry_pc),
                .init_v250    (wave_init_v250),
                .init_v251    (128'd0),
                .init_v252    (128'd0),
                .wave_done    (core_done[g]),
                .wave_fault   (core_fault[g]),
                .out_v254     (core_out_v254[g]),
                .sram_req     (core_sram_req[g]),
                .sram_we      (core_sram_we[g]),
                .sram_addr    (core_sram_addr[g]),
                .sram_wdata   (core_sram_wdata[g]),
                .sram_grant   (core_sram_grant[g]),
                .sram_rdata   (sram_rdata)
            );
        end
    endgenerate

endmodule

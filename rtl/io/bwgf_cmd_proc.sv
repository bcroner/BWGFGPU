`timescale 1ns/1ps
module bwgf_cmd_proc (
    input logic clk, input logic rst_n,
    input logic mmio_valid, input logic mmio_we, input logic [11:0] mmio_addr,
    input logic [31:0] mmio_wdata, output logic [31:0] mmio_rdata, output logic irq_out,
    output logic dma_rd_req, output logic [63:0] dma_rd_addr, input logic dma_rd_valid, input logic [63:0] dma_rd_data,
    output logic igdc_start, output logic [63:0] igdc_src_addr, output logic [31:0] igdc_dst_sram, output logic [23:0] igdc_comp_len, input logic igdc_done, input logic igdc_err,
    output logic ddg_start, output logic [15:0] ddg_mode, output logic [31:0] ddg_count, input logic ddg_done,
    output logic rt_start, output logic [15:0] rt_width, output logic [15:0] rt_height, output logic [31:0] rt_max_bounces, input logic rt_done, input logic [31:0] rt_ray_counter,
    output logic rast_start, output logic [31:0] rast_vert_count, output logic [31:0] rast_inst_count, output logic [17:0] mesh_vbo_addr, output logic [15:0] mesh_tri_count, input logic rast_done,
    output logic icache_we, output logic [9:0] icache_waddr, output logic [63:0] icache_wdata,
    output logic wave_start, output logic [9:0] wave_entry_pc, output logic [3:0] wave_count, input logic [7:0] active_cores, input logic wave_done, input logic wave_fault, input logic [31:0] wave_out_lo,
    output logic [63:0] fb_base_addr, output logic [15:0] fb_width, output logic [15:0] fb_height,
    output logic aud_enable, output logic aud_reset, output logic [7:0] aud_clk_div,
    output logic [63:0] aud_ring_base, output logic [31:0] aud_ring_size, output logic [31:0] aud_ring_tail,
    input  logic [31:0] aud_ring_head, input  logic [31:0] aud_sample_cnt, input logic aud_underrun_irq
);
    logic [31:0] gpu_ctrl, irq_status, irq_mask, ring_size, ring_head, ring_tail, fence_value, perf_cycles;
    logic [63:0] ring_base, shd_dma_addr, cmd_hdr, cmd_pay0, cmd_pay1;
    logic [31:0] aud_ctrl;
    logic [9:0] shd_icache_ptr, shd_words_rem;
    typedef enum logic [3:0] { ST_IDLE, ST_FETCH_HDR, ST_WAIT_HDR, ST_FETCH_PAY0, ST_WAIT_PAY0, ST_FETCH_PAY1, ST_WAIT_PAY1, ST_DISPATCH, ST_WAIT_UNIT, ST_LOAD_SHD_REQ, ST_LOAD_SHD_WAIT } state_t;
    state_t state;
    wire [7:0] cmd_op = cmd_hdr[63:56], cmd_pay_wds = cmd_hdr[55:48];
    wire [15:0] cmd_flags = cmd_hdr[47:32]; wire [31:0] cmd_imm32 = cmd_hdr[31:0];
    wire busy = (state != ST_IDLE) || igdc_start || ddg_start || rt_start || rast_start || wave_start;
    wire ring_empty = (ring_head == ring_tail);
    assign irq_out = |(irq_status & irq_mask);
    assign aud_enable = aud_ctrl[0]; assign aud_reset = aud_ctrl[1]; assign aud_clk_div = aud_ctrl[15:8];

    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n || gpu_ctrl[1]) perf_cycles <= 32'd0; else if (gpu_ctrl[0]) perf_cycles <= perf_cycles + 32'd1;

    always_comb begin
        mmio_rdata = 32'd0;
        case (mmio_addr)
            12'h000: mmio_rdata = 32'h4257_4701;
            12'h004: mmio_rdata = {28'd0, |irq_status[2:1], ring_empty, busy, ~busy};
            12'h008: mmio_rdata = gpu_ctrl; 12'h00C: mmio_rdata = irq_status; 12'h010: mmio_rdata = irq_mask;
            12'h020: mmio_rdata = ring_base[31:0]; 12'h024: mmio_rdata = ring_base[63:32]; 12'h028: mmio_rdata = ring_size;
            12'h02C: mmio_rdata = ring_head; 12'h030: mmio_rdata = ring_tail; 12'h040: mmio_rdata = fence_value;
            12'h050: mmio_rdata = fb_base_addr[31:0]; 12'h054: mmio_rdata = fb_base_addr[63:32]; 12'h058: mmio_rdata = {fb_height, fb_width};
            12'h070: mmio_rdata = perf_cycles; 12'h074: mmio_rdata = rt_ray_counter; 12'h078: mmio_rdata = wave_out_lo; 12'h07C: mmio_rdata = {24'd0, active_cores};
            12'h080: mmio_rdata = aud_ring_base[31:0]; 12'h084: mmio_rdata = aud_ring_base[63:32]; 12'h088: mmio_rdata = aud_ring_size;
            12'h08C: mmio_rdata = aud_ring_head; 12'h090: mmio_rdata = aud_ring_tail; 12'h094: mmio_rdata = aud_ctrl; 12'h098: mmio_rdata = aud_sample_cnt;
            default: mmio_rdata = 32'd0;
        endcase
    end

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            gpu_ctrl <= 0; irq_status <= 0; irq_mask <= 0; ring_base <= 0; ring_size <= 0; ring_head <= 0; ring_tail <= 0;
            fence_value <= 0; fb_base_addr <= 0; fb_width <= 0; fb_height <= 0; aud_ctrl <= 0; aud_ring_base <= 0; aud_ring_size <= 0; aud_ring_tail <= 0; state <= ST_IDLE; dma_rd_req <= 0;
            igdc_start <= 0; ddg_start <= 0; rt_start <= 0; rast_start <= 0; icache_we <= 0; wave_start <= 0;
        end else begin
            dma_rd_req <= 0; igdc_start <= 0; ddg_start <= 0; rt_start <= 0; rast_start <= 0; icache_we <= 0; wave_start <= 0;
            if (igdc_err) irq_status[1] <= 1; if (wave_fault) irq_status[2] <= 1; if (aud_underrun_irq) irq_status[3] <= 1;
            if (aud_ctrl[1]) aud_ctrl[1] <= 1'b0;
            if (mmio_valid && mmio_we) case (mmio_addr)
                12'h008: gpu_ctrl <= mmio_wdata; 12'h00C: irq_status <= irq_status & ~mmio_wdata; 12'h010: irq_mask <= mmio_wdata;
                12'h020: ring_base[31:0] <= mmio_wdata; 12'h024: ring_base[63:32] <= mmio_wdata; 12'h028: ring_size <= mmio_wdata;
                12'h030: ring_tail <= mmio_wdata; 12'h050: fb_base_addr[31:0] <= mmio_wdata; 12'h054: fb_base_addr[63:32] <= mmio_wdata;
                12'h058: {fb_height, fb_width} <= mmio_wdata;
                12'h080: aud_ring_base[31:0] <= mmio_wdata; 12'h084: aud_ring_base[63:32] <= mmio_wdata;
                12'h088: aud_ring_size <= mmio_wdata; 12'h090: aud_ring_tail <= mmio_wdata; 12'h094: aud_ctrl <= mmio_wdata;
                default: ;
            endcase
            if (gpu_ctrl[1]) begin ring_head <= 0; state <= ST_IDLE; gpu_ctrl[1] <= 0; end
            else if (gpu_ctrl[0]) case (state)
                ST_IDLE: if (!ring_empty && ring_size != 0) state <= ST_FETCH_HDR;
                ST_FETCH_HDR: begin dma_rd_req <= 1; dma_rd_addr <= ring_base + ({32'd0, (ring_head & (ring_size - 1))} << 3); state <= ST_WAIT_HDR; end
                ST_WAIT_HDR: if (dma_rd_valid) begin cmd_hdr <= dma_rd_data; ring_head <= ring_head + 1; state <= (dma_rd_data[55:48] >= 1) ? ST_FETCH_PAY0 : ST_DISPATCH; end
                ST_FETCH_PAY0: begin dma_rd_req <= 1; dma_rd_addr <= ring_base + ({32'd0, (ring_head & (ring_size - 1))} << 3); state <= ST_WAIT_PAY0; end
                ST_WAIT_PAY0: if (dma_rd_valid) begin cmd_pay0 <= dma_rd_data; ring_head <= ring_head + 1; state <= (cmd_pay_wds >= 2) ? ST_FETCH_PAY1 : ST_DISPATCH; end
                ST_FETCH_PAY1: begin dma_rd_req <= 1; dma_rd_addr <= ring_base + ({32'd0, (ring_head & (ring_size - 1))} << 3); state <= ST_WAIT_PAY1; end
                ST_WAIT_PAY1: if (dma_rd_valid) begin cmd_pay1 <= dma_rd_data; ring_head <= ring_head + 1; state <= ST_DISPATCH; end
                ST_DISPATCH: case (cmd_op)
                    8'h00: state <= ST_IDLE;
                    8'h01: begin fence_value <= cmd_imm32; irq_status[0] <= 1; state <= ST_IDLE; end
                    8'h02: begin igdc_src_addr <= cmd_pay0; igdc_dst_sram <= cmd_pay1[63:32]; igdc_comp_len <= cmd_pay1[23:0]; igdc_start <= 1; state <= ST_WAIT_UNIT; end
                    8'h03: begin shd_dma_addr <= cmd_pay0; shd_words_rem <= cmd_pay1[9:0]; shd_icache_ptr <= cmd_imm32[9:0]; state <= ST_LOAD_SHD_REQ; end
                    8'h04: begin mesh_vbo_addr <= cmd_pay0[17:0]; mesh_tri_count <= cmd_pay1[15:0]; state <= ST_IDLE; end
                    8'h05: begin ddg_mode <= cmd_flags; ddg_count <= cmd_imm32; ddg_start <= 1; state <= ST_WAIT_UNIT; end
                    8'h06: begin rast_vert_count <= cmd_pay0[31:0]; rast_inst_count <= cmd_pay1[31:0]; rast_start <= 1; state <= ST_WAIT_UNIT; end
                    8'h07: begin rt_width <= cmd_pay0[15:0]; rt_height <= cmd_pay0[31:16]; rt_max_bounces <= cmd_pay1[31:0]; rt_start <= 1; state <= ST_WAIT_UNIT; end
                    8'h08: begin wave_entry_pc <= cmd_imm32[9:0]; wave_count <= cmd_flags[3:0]; wave_start <= 1; state <= ST_WAIT_UNIT; end
                    8'h09: begin wave_entry_pc <= cmd_imm32[9:0]; wave_count <= (cmd_pay0[3:0] == 4'd0) ? 4'd8 : cmd_pay0[3:0]; wave_start <= 1; state <= ST_WAIT_UNIT; end
                    default: begin irq_status[2] <= 1; state <= ST_IDLE; end
                endcase
                ST_LOAD_SHD_REQ: if (shd_words_rem == 0) state <= ST_IDLE; else begin dma_rd_req <= 1; dma_rd_addr <= shd_dma_addr; state <= ST_LOAD_SHD_WAIT; end
                ST_LOAD_SHD_WAIT: if (dma_rd_valid) begin icache_we <= 1; icache_waddr <= shd_icache_ptr; icache_wdata <= dma_rd_data; shd_icache_ptr <= shd_icache_ptr + 1; shd_dma_addr <= shd_dma_addr + 8; shd_words_rem <= shd_words_rem - 1; state <= ST_LOAD_SHD_REQ; end
                ST_WAIT_UNIT: if ((cmd_op==8'h02&&(igdc_done||igdc_err))||(cmd_op==8'h05&&ddg_done)||(cmd_op==8'h06&&rast_done)||(cmd_op==8'h07&&rt_done)||((cmd_op==8'h08||cmd_op==8'h09)&&wave_done)) state <= ST_IDLE;
                default: state <= ST_IDLE;
            endcase
        end
    end
endmodule

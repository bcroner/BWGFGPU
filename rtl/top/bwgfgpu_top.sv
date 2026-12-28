`timescale 1ns/1ps
module bwgfgpu_top (
    input logic clk, input logic rst_n,
    input logic mmio_valid, input logic mmio_we, input logic [11:0] mmio_addr, input logic [31:0] mmio_wdata, output logic [31:0] mmio_rdata, output logic irq_out,
    output logic dma_rd_req, output logic [63:0] dma_rd_addr, input logic dma_rd_valid, input logic [63:0] dma_rd_data,
    output logic fb_wr_req, output logic [63:0] fb_wr_addr, output logic [63:0] fb_wr_data, input logic fb_wr_ready,
    output logic hdmi_hsync, output logic hdmi_vsync, output logic hdmi_de, output logic hdmi_vsync_irq,
    output logic [9:0] hdmi_tmds_ch0, output logic [9:0] hdmi_tmds_ch1, output logic [9:0] hdmi_tmds_ch2,
    output logic hdmi_aud_pkt_valid, output logic [31:0] hdmi_aud_pkt_data,
    output logic i2s_bclk, output logic i2s_lrclk, output logic i2s_sdata
);
    logic igdc_start, igdc_done, igdc_err, ddg_start, ddg_done, rt_start, rt_done, rast_start, rast_done;
    logic [63:0] igdc_src_addr, fb_base_addr, cmd_dma_addr, igdc_dma_addr, rt_fb_addr, rast_fb_addr, rt_fb_data, rast_fb_data;
    logic [31:0] igdc_dst_sram, ddg_count, rt_max_bounces, rt_ray_counter, rast_vert_count, rast_inst_count;
    logic [23:0] igdc_comp_len; logic [15:0] ddg_mode, rt_width, rt_height, fb_width, fb_height, mesh_tri_count; logic [17:0] mesh_vbo_addr;
    logic cmd_dma_req, igdc_dma_req, cmd_dma_valid, igdc_dma_valid, dma_grant_igdc, rt_fb_req, rast_fb_req;
    logic icache_we, wave_start, wave_done, wave_fault, shd_sram_req, shd_sram_we;
    logic [9:0] icache_waddr, wave_entry_pc; logic [3:0] wave_count; logic [7:0] active_cores; logic [63:0] icache_wdata, shd_sram_wdata; logic [17:0] shd_sram_addr; logic [127:0] wave_out_v254; logic tile_disp_req, tile_disp_done, shd_bound; logic [15:0] tile_base_x, tile_base_y; logic [31:0] tile_lane_rgba [0:7], tile_lane_vcol [0:7]; logic [63:0] tile_lane_uv [0:7];
    always_ff @(posedge clk or negedge rst_n) if (!rst_n) shd_bound <= 0; else if (icache_we) shd_bound <= 1;

    logic igdc_active;
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) igdc_active <= 0; else if (igdc_start) igdc_active <= 1; else if (igdc_done) igdc_active <= 0;
    assign dma_grant_igdc = igdc_start || igdc_active;

    logic scan_dma_req, scan_dma_valid, scan_enable;
    logic [63:0] scan_dma_addr;
    logic [31:0] hdmi_frame_cnt;
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) scan_enable <= 1'b0;
        else if (mmio_valid && mmio_we && (mmio_addr == 12'h008)) scan_enable <= mmio_wdata[2];

    logic aud_dma_req, aud_dma_valid, aud_enable, aud_reset, aud_underrun_irq;
    logic [7:0]  aud_clk_div;
    logic [63:0] aud_dma_addr, aud_ring_base;
    logic [31:0] aud_ring_size, aud_ring_tail, aud_ring_head, aud_sample_cnt;

    assign dma_rd_req     = igdc_dma_req | scan_dma_req | aud_dma_req | cmd_dma_req;
    assign dma_rd_addr    = igdc_dma_req ? igdc_dma_addr :
                            (scan_dma_req ? scan_dma_addr :
                            (aud_dma_req ? aud_dma_addr : cmd_dma_addr));
    assign igdc_dma_valid = dma_rd_valid && dma_grant_igdc;
    assign scan_dma_valid = dma_rd_valid && !dma_grant_igdc && scan_dma_req;
    assign aud_dma_valid  = dma_rd_valid && !dma_grant_igdc && !scan_dma_req && aud_dma_req;
    assign cmd_dma_valid  = dma_rd_valid && !dma_grant_igdc && !scan_dma_req && !aud_dma_req;
    assign fb_wr_req = rt_fb_req | rast_fb_req; assign fb_wr_addr = rt_fb_req ? rt_fb_addr : rast_fb_addr; assign fb_wr_data = rt_fb_req ? rt_fb_data : rast_fb_data;

    logic [63:0] l1_sram [0:262143]; logic igdc_sram_we, ddg_sram_we;
    logic [17:0] igdc_sram_waddr, ddg_sram_waddr, ddg_sram_raddr, rt_sram_raddr, rast_sram_raddr; logic rast_sram_req, rast_sram_we, rt_sram_req, rt_sram_we; logic [63:0] rast_sram_wdata, rt_sram_wdata; logic [63:0] igdc_sram_wdata, ddg_sram_wdata, l1_sram_rdata;
    wire [17:0] active_raddr = shd_sram_req ? shd_sram_addr : ((u_rt.state != 0) ? rt_sram_raddr : ((u_raster.state != 0) ? rast_sram_raddr : ddg_sram_raddr));

    always_ff @(posedge clk) begin
        if (igdc_sram_we) l1_sram[igdc_sram_waddr[17:0]] <= igdc_sram_wdata;
        else if (ddg_sram_we) l1_sram[ddg_sram_waddr[17:0]] <= ddg_sram_wdata;
        else if (shd_sram_we) l1_sram[shd_sram_addr[17:0]] <= shd_sram_wdata;
        else if (rast_sram_we) l1_sram[rast_sram_raddr[17:0]] <= rast_sram_wdata;
        else if (rt_sram_we) l1_sram[rt_sram_raddr[17:0]] <= rt_sram_wdata;
        l1_sram_rdata <= l1_sram[active_raddr[17:0]];
    end

    bwgf_cmd_proc u_cmd_proc (
        .clk(clk), .rst_n(rst_n), .mmio_valid(mmio_valid), .mmio_we(mmio_we), .mmio_addr(mmio_addr), .mmio_wdata(mmio_wdata), .mmio_rdata(mmio_rdata), .irq_out(irq_out),
        .dma_rd_req(cmd_dma_req), .dma_rd_addr(cmd_dma_addr), .dma_rd_valid(cmd_dma_valid), .dma_rd_data(dma_rd_data),
        .igdc_start(igdc_start), .igdc_src_addr(igdc_src_addr), .igdc_dst_sram(igdc_dst_sram), .igdc_comp_len(igdc_comp_len), .igdc_done(igdc_done), .igdc_err(igdc_err),
        .ddg_start(ddg_start), .ddg_mode(ddg_mode), .ddg_count(ddg_count), .ddg_done(ddg_done),
        .rt_start(rt_start), .rt_width(rt_width), .rt_height(rt_height), .rt_max_bounces(rt_max_bounces), .rt_done(rt_done), .rt_ray_counter(rt_ray_counter),
        .rast_start(rast_start), .rast_vert_count(rast_vert_count), .rast_inst_count(rast_inst_count), .mesh_vbo_addr(mesh_vbo_addr), .mesh_tri_count(mesh_tri_count), .rast_done(rast_done),
        .icache_we(icache_we), .icache_waddr(icache_waddr), .icache_wdata(icache_wdata),
        .wave_start(wave_start), .wave_entry_pc(wave_entry_pc), .wave_count(wave_count), .active_cores(active_cores), .wave_done(wave_done), .wave_fault(wave_fault), .wave_out_lo(wave_out_v254[31:0]),
        .fb_base_addr(fb_base_addr), .fb_width(fb_width), .fb_height(fb_height),
        .aud_enable(aud_enable), .aud_reset(aud_reset), .aud_clk_div(aud_clk_div),
        .aud_ring_base(aud_ring_base), .aud_ring_size(aud_ring_size), .aud_ring_tail(aud_ring_tail),
        .aud_ring_head(aud_ring_head), .aud_sample_cnt(aud_sample_cnt), .aud_underrun_irq(aud_underrun_irq)
    );
    bwgf_wavefront_sched #(.NUM_CORES(8)) u_wave_sched (
        .clk(clk), .rst_n(rst_n), .icache_we(icache_we), .icache_waddr(icache_waddr), .icache_wdata(icache_wdata),
        .dispatch_start(wave_start), .entry_pc(wave_entry_pc), .wave_count(wave_count),
        .all_done(wave_done), .any_fault(wave_fault), .active_mask(active_cores), .core0_v254(wave_out_v254), .tile_disp_req(tile_disp_req), .tile_base_x(tile_base_x), .tile_base_y(tile_base_y), .tile_lane_uv(tile_lane_uv), .tile_lane_vcol(tile_lane_vcol), .tile_disp_done(tile_disp_done), .tile_lane_rgba(tile_lane_rgba),
        .sram_req(shd_sram_req), .sram_we(shd_sram_we), .sram_addr(shd_sram_addr), .sram_wdata(shd_sram_wdata), .sram_rdata(l1_sram_rdata)
    );
    igdc_dma_decoder u_igdc (
        .clk(clk), .rst_n(rst_n), .start(igdc_start), .src_addr(igdc_src_addr), .dst_sram_offset(igdc_dst_sram), .comp_byte_len(igdc_comp_len),
        .done(igdc_done), .err(igdc_err), .dma_rd_req(igdc_dma_req), .dma_rd_addr(igdc_dma_addr), .dma_rd_valid(igdc_dma_valid), .dma_rd_data(dma_rd_data),
        .sram_we(igdc_sram_we), .sram_waddr(igdc_sram_waddr), .sram_wdata(igdc_sram_wdata)
    );
    ddg_core u_ddg (
        .clk(clk), .rst_n(rst_n), .start(ddg_start), .mode(ddg_mode), .count(ddg_count), .mesh_vbo_addr(mesh_vbo_addr), .done(ddg_done),
        .sram_raddr(ddg_sram_raddr), .sram_rdata(l1_sram_rdata), .sram_we(ddg_sram_we), .sram_waddr(ddg_sram_waddr), .sram_wdata(ddg_sram_wdata)
    );
    bvh_rt_unit u_rt (
        .clk(clk), .rst_n(rst_n), .start(rt_start), .width(rt_width), .height(rt_height), .max_bounces(rt_max_bounces), .mesh_vbo_addr(mesh_vbo_addr), .mesh_tri_count(mesh_tri_count), .fb_base(fb_base_addr),
        .done(rt_done), .ray_counter(rt_ray_counter), .sram_req(rt_sram_req), .sram_we(rt_sram_we), .sram_addr(rt_sram_raddr), .sram_wdata(rt_sram_wdata), .sram_rdata(l1_sram_rdata),
        .fb_wr_req(rt_fb_req), .fb_wr_addr(rt_fb_addr), .fb_wr_data(rt_fb_data), .fb_wr_ready(fb_wr_ready)
    );
    tile_rasterizer u_raster (
        .clk(clk), .rst_n(rst_n), .start(rast_start), .vert_count(rast_vert_count), .inst_count(rast_inst_count), .mesh_vbo_addr(mesh_vbo_addr), .mesh_tri_count(mesh_tri_count), .fb_base(fb_base_addr),
        .fb_width(fb_width), .fb_height(fb_height), .done(rast_done), .use_shader_shade(shd_bound), .tile_disp_req(tile_disp_req), .tile_base_x(tile_base_x), .tile_base_y(tile_base_y), .tile_lane_uv(tile_lane_uv), .tile_lane_vcol(tile_lane_vcol), .tile_disp_done(tile_disp_done), .tile_lane_rgba(tile_lane_rgba), .sram_req(rast_sram_req), .sram_we(rast_sram_we), .sram_addr(rast_sram_raddr), .sram_wdata(rast_sram_wdata), .sram_rdata(l1_sram_rdata),
        .fb_wr_req(rast_fb_req), .fb_wr_addr(rast_fb_addr), .fb_wr_data(rast_fb_data), .fb_wr_ready(fb_wr_ready)
    );
    bwgf_hdmi_phy u_hdmi_phy (
        .clk(clk), .rst_n(rst_n), .enable(scan_enable),
        .fb_base_addr(fb_base_addr), .fb_width(fb_width), .fb_height(fb_height),
        .scan_rd_req(scan_dma_req), .scan_rd_addr(scan_dma_addr),
        .scan_rd_valid(scan_dma_valid), .scan_rd_data(dma_rd_data),
        .hsync(hdmi_hsync), .vsync(hdmi_vsync), .de(hdmi_de), .vsync_irq(hdmi_vsync_irq),
        .frame_count(hdmi_frame_cnt),
        .tmds_ch0(hdmi_tmds_ch0), .tmds_ch1(hdmi_tmds_ch1), .tmds_ch2(hdmi_tmds_ch2)
    );
    bwgf_av_dma_engine u_av_dma (
        .clk(clk), .rst_n(rst_n),
        .aud_enable(aud_enable), .aud_reset(aud_reset), .aud_clk_div(aud_clk_div),
        .aud_ring_base(aud_ring_base), .aud_ring_size(aud_ring_size), .aud_ring_tail(aud_ring_tail),
        .aud_ring_head(aud_ring_head), .aud_sample_cnt(aud_sample_cnt), .aud_underrun_irq(aud_underrun_irq),
        .aud_dma_req(aud_dma_req), .aud_dma_addr(aud_dma_addr),
        .aud_dma_valid(aud_dma_valid), .aud_dma_data(dma_rd_data),
        .hdmi_de(hdmi_de), .hdmi_vsync(hdmi_vsync),
        .hdmi_aud_pkt_valid(hdmi_aud_pkt_valid), .hdmi_aud_pkt_data(hdmi_aud_pkt_data),
        .i2s_bclk(i2s_bclk), .i2s_lrclk(i2s_lrclk), .i2s_sdata(i2s_sdata)
    );
endmodule

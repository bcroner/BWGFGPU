`timescale 1ns/1ps

module bwgf_av_dma_engine (
    input  logic        clk,
    input  logic        rst_n,

    // CSR Interface from bwgf_cmd_proc
    input  logic        aud_enable,
    input  logic        aud_reset,
    input  logic [7:0]  aud_clk_div,
    input  logic [63:0] aud_ring_base,
    input  logic [31:0] aud_ring_size,
    input  logic [31:0] aud_ring_tail,
    output logic [31:0] aud_ring_head,
    output logic [31:0] aud_sample_cnt,
    output logic        aud_underrun_irq,

    // Read-only DMA Master Port
    output logic        aud_dma_req,
    output logic [63:0] aud_dma_addr,
    input  logic        aud_dma_valid,
    input  logic [63:0] aud_dma_data,

    // HDMI Display Synchronization & Data Island Audio Packet Output
    input  logic        hdmi_de,
    input  logic        hdmi_vsync,
    output logic        hdmi_aud_pkt_valid,
    output logic [31:0] hdmi_aud_pkt_data,

    // External I2S DAC Serial Interface
    output logic        i2s_bclk,
    output logic        i2s_lrclk,
    output logic        i2s_sdata
);

    // 8-entry 64-bit stereo PCM sample FIFO (each 64-bit word = two 32-bit {R, L} frames)
    logic [63:0] fifo [0:7];
    logic [2:0]  wr_ptr, rd_ptr;
    logic [3:0]  fifo_count;
    logic        dma_inflight;
    logic        half_sel;

    logic [7:0]  div_cnt;
    logic [4:0]  bit_cnt;
    logic [31:0] shift_reg;
    logic [31:0] held_pcm;
    logic        held_valid;

    wire ring_empty = (aud_ring_head == aud_ring_tail);
    wire [7:0] eff_div = (aud_clk_div == 8'd0) ? 8'd8 : aud_clk_div;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n || aud_reset) begin
            aud_ring_head      <= 32'd0;
            aud_sample_cnt     <= 32'd0;
            aud_underrun_irq   <= 1'b0;
            aud_dma_req        <= 1'b0;
            aud_dma_addr       <= 64'd0;
            wr_ptr             <= 3'd0;
            rd_ptr             <= 3'd0;
            fifo_count         <= 4'd0;
            dma_inflight       <= 1'b0;
            half_sel           <= 1'b0;
            div_cnt            <= 8'd0;
            bit_cnt            <= 5'd0;
            shift_reg          <= 32'd0;
            held_pcm           <= 32'd0;
            held_valid         <= 1'b0;
            hdmi_aud_pkt_valid <= 1'b0;
            hdmi_aud_pkt_data  <= 32'd0;
            i2s_bclk           <= 1'b0;
            i2s_lrclk          <= 1'b0;
            i2s_sdata          <= 1'b0;
        end else begin
            aud_dma_req        <= 1'b0;
            aud_underrun_irq   <= 1'b0;
            hdmi_aud_pkt_valid <= 1'b0;

            if (aud_enable) begin
                // 1. DMA Ring Prefetch into 8-word Hardware Audio FIFO
                if (!dma_inflight && !ring_empty && (aud_ring_size != 32'd0) && (fifo_count < 4'd6)) begin
                    aud_dma_req  <= 1'b1;
                    aud_dma_addr <= aud_ring_base + ({32'd0, (aud_ring_head & (aud_ring_size - 32'd1))} << 3);
                    dma_inflight <= 1'b1;
                end

                if (aud_dma_valid && dma_inflight) begin
                    fifo[wr_ptr]  <= aud_dma_data;
                    wr_ptr        <= wr_ptr + 3'd1;
                    fifo_count    <= fifo_count + 4'd1;
                    aud_ring_head <= aud_ring_head + 32'd1;
                    dma_inflight  <= 1'b0;
                end

                // 2. Sample-Rate Clock Divider & Stereo Frame Extraction
                if (div_cnt + 8'd1 >= eff_div) begin
                    div_cnt <= 8'd0;
                    if (fifo_count != 4'd0) begin
                        automatic logic [63:0] w = fifo[rd_ptr];
                        automatic logic [31:0] pcm = half_sel ? w[63:32] : w[31:0];
                        held_pcm       <= pcm;
                        held_valid     <= 1'b1;
                        shift_reg      <= pcm;
                        bit_cnt        <= 5'd31;
                        aud_sample_cnt <= aud_sample_cnt + 32'd1;

                        if (!half_sel) begin
                            half_sel <= 1'b1;
                        end else begin
                            half_sel <= 1'b0;
                            rd_ptr   <= rd_ptr + 3'd1;
                            // Account for simultaneous push if dma_valid occurred on same cycle
                            fifo_count <= (aud_dma_valid && dma_inflight) ? fifo_count : (fifo_count - 4'd1);
                        end
                    end else if (!ring_empty) begin
                        aud_underrun_irq <= 1'b1;
                    end
                end else begin
                    div_cnt <= div_cnt + 8'd1;
                end

                // 3. Inject HDMI Data Island Audio Packet during Video Blanking (!hdmi_de)
                if (held_valid && !hdmi_de) begin
                    hdmi_aud_pkt_valid <= 1'b1;
                    hdmi_aud_pkt_data  <= held_pcm;
                    held_valid         <= 1'b0;
                end

                // 4. I2S Serial DAC Shift-Out (MSB first: Left[31:16], Right[15:0])
                i2s_bclk  <= ~i2s_bclk;
                if (i2s_bclk) begin
                    i2s_lrclk <= ~bit_cnt[4];
                    i2s_sdata <= shift_reg[bit_cnt];
                    if (bit_cnt != 5'd0) bit_cnt <= bit_cnt - 5'd1;
                end
            end
        end
    end
endmodule

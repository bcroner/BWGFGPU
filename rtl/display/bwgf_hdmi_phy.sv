`timescale 1ns/1ps

module bwgf_hdmi_phy #(
    parameter int H_FP   = 4,
    parameter int H_SYNC = 8,
    parameter int H_BP   = 4,
    parameter int V_FP   = 2,
    parameter int V_SYNC = 2,
    parameter int V_BP   = 2
) (
    input  logic        clk,
    input  logic        rst_n,

    input  logic        enable,
    input  logic [63:0] fb_base_addr,
    input  logic [15:0] fb_width,
    input  logic [15:0] fb_height,

    // Read-only DMA Scanout Port
    output logic        scan_rd_req,
    output logic [63:0] scan_rd_addr,
    input  logic        scan_rd_valid,
    input  logic [63:0] scan_rd_data,

    // Video Sync & IRQ Outputs
    output logic        hsync,
    output logic        vsync,
    output logic        de,
    output logic        vsync_irq,
    output logic [31:0] frame_count,

    // 10-bit TMDS Parallel Lanes (Ch0=Blue+HVSync, Ch1=Green, Ch2=Red)
    output logic [9:0]  tmds_ch0,
    output logic [9:0]  tmds_ch1,
    output logic [9:0]  tmds_ch2
);

    logic [15:0] h_cnt, v_cnt;
    logic [63:0] latched_fb_base;
    logic [63:0] pixel_pair_buf;
    logic        fetching;

    wire [15:0] h_total = fb_width  + 16'(H_FP + H_SYNC + H_BP);
    wire [15:0] v_total = fb_height + 16'(V_FP + V_SYNC + V_BP);
    wire        active_en = enable && (fb_width != 16'd0) && (fb_height != 16'd0);

    // 8b/10b TMDS Encoder with DC Disparity Balancing
    function automatic [15:0] tmds_encode_byte(
        input logic [7:0]         din,
        input logic [1:0]         ctrl,
        input logic               disp_en,
        input logic signed [5:0]  disp_in
    );
        automatic logic [3:0] n1_d = {3'd0, din[0]} + {3'd0, din[1]} + {3'd0, din[2]} + {3'd0, din[3]} +
                                     {3'd0, din[4]} + {3'd0, din[5]} + {3'd0, din[6]} + {3'd0, din[7]};
        automatic logic use_xnor = (n1_d > 4'd4) || ((n1_d == 4'd4) && (din[0] == 1'b0));
        automatic logic [8:0] q_m;
        automatic logic [3:0] n1_qm;
        automatic logic signed [5:0] diff_qm, disp_out;
        automatic logic [9:0] tmds_out;

        q_m[0] = din[0];
        for (int i = 1; i < 8; i++) begin
            q_m[i] = use_xnor ? ~(q_m[i-1] ^ din[i]) : (q_m[i-1] ^ din[i]);
        end
        q_m[8] = ~use_xnor;

        n1_qm   = {3'd0, q_m[0]} + {3'd0, q_m[1]} + {3'd0, q_m[2]} + {3'd0, q_m[3]} +
                  {3'd0, q_m[4]} + {3'd0, q_m[5]} + {3'd0, q_m[6]} + {3'd0, q_m[7]};
        diff_qm = 6'sd2 * $signed({2'd0, n1_qm}) - 6'sd8;

        if (!disp_en) begin
            disp_out = 6'sd0;
            case (ctrl)
                2'b00:   tmds_out = 10'b1101010100;
                2'b01:   tmds_out = 10'b0010101011;
                2'b10:   tmds_out = 10'b0101010100;
                default: tmds_out = 10'b1010101011;
            endcase
        end else if ((disp_in == 6'sd0) || (n1_qm == 4'd4)) begin
            tmds_out[9]   = ~q_m[8];
            tmds_out[8]   = q_m[8];
            tmds_out[7:0] = q_m[8] ? q_m[7:0] : ~q_m[7:0];
            disp_out      = q_m[8] ? (disp_in + diff_qm) : (disp_in - diff_qm);
        end else if (((disp_in > 6'sd0) && (n1_qm > 4'd4)) || ((disp_in < 6'sd0) && (n1_qm < 4'd4))) begin
            tmds_out[9]   = 1'b1;
            tmds_out[8]   = q_m[8];
            tmds_out[7:0] = ~q_m[7:0];
            disp_out      = disp_in + (q_m[8] ? 6'sd2 : 6'sd0) - diff_qm;
        end else begin
            tmds_out[9]   = 1'b0;
            tmds_out[8]   = q_m[8];
            tmds_out[7:0] = q_m[7:0];
            disp_out      = disp_in - (q_m[8] ? 6'sd0 : 6'sd2) + diff_qm;
        end

        return {disp_out, tmds_out};
    endfunction

    logic signed [5:0] disp_b, disp_g, disp_r;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            h_cnt <= 0; v_cnt <= 0; latched_fb_base <= 0; pixel_pair_buf <= 0;
            fetching <= 0; scan_rd_req <= 0; scan_rd_addr <= 0;
            hsync <= 0; vsync <= 0; de <= 0; vsync_irq <= 0; frame_count <= 0;
            disp_b <= 0; disp_g <= 0; disp_r <= 0;
            tmds_ch0 <= 10'b1101010100; tmds_ch1 <= 10'b1101010100; tmds_ch2 <= 10'b1101010100;
        end else begin
            scan_rd_req <= 1'b0;
            vsync_irq   <= 1'b0;

            if (!active_en) begin
                h_cnt <= 0; v_cnt <= 0; fetching <= 0;
                hsync <= 0; vsync <= 0; de <= 0;
                disp_b <= 0; disp_g <= 0; disp_r <= 0;
            end else begin
                automatic logic in_active = (h_cnt < fb_width) && (v_cnt < fb_height);
                automatic logic h_s = (h_cnt >= (fb_width + 16'(H_FP))) && (h_cnt < (fb_width + 16'(H_FP + H_SYNC)));
                automatic logic v_s = (v_cnt >= (fb_height + 16'(V_FP))) && (v_cnt < (fb_height + 16'(V_FP + V_SYNC)));
                automatic logic [31:0] cur_px = h_cnt[0] ? pixel_pair_buf[63:32] : pixel_pair_buf[31:0];
                automatic logic [15:0] enc_b = tmds_encode_byte(cur_px[23:16], {v_s, h_s}, in_active, disp_b);
                automatic logic [15:0] enc_g = tmds_encode_byte(cur_px[15:8],  2'b00,      in_active, disp_g);
                automatic logic [15:0] enc_r = tmds_encode_byte(cur_px[7:0],   2'b00,      in_active, disp_r);

                // Prefetch 64-bit pixel pair on even active pixels
                if (in_active && !h_cnt[0]) begin
                    automatic logic [31:0] pidx = (32'(v_cnt) * 32'(fb_width)) + 32'(h_cnt);
                    scan_rd_req  <= 1'b1;
                    scan_rd_addr <= latched_fb_base + ({32'd0, pidx} << 2);
                    fetching     <= 1'b1;
                end
                if (scan_rd_valid && fetching) begin
                    pixel_pair_buf <= scan_rd_data;
                    fetching       <= 1'b0;
                end

                hsync    <= h_s;
                vsync    <= v_s;
                de       <= in_active;
                tmds_ch0 <= enc_b[9:0];  disp_b <= enc_b[15:10];
                tmds_ch1 <= enc_g[9:0];  disp_g <= enc_g[15:10];
                tmds_ch2 <= enc_r[9:0];  disp_r <= enc_r[15:10];

                // Advance raster beam counters & latch page-flipped fb_base at VSYNC
                if (h_cnt + 16'd1 >= h_total) begin
                    h_cnt <= 16'd0;
                    if (v_cnt + 16'd1 >= v_total) begin
                        v_cnt           <= 16'd0;
                        latched_fb_base <= fb_base_addr;
                        frame_count     <= frame_count + 32'd1;
                        vsync_irq       <= 1'b1;
                    end else begin
                        if (v_cnt == 16'd0 && frame_count == 32'd0) latched_fb_base <= fb_base_addr;
                        v_cnt <= v_cnt + 16'd1;
                    end
                end else begin
                    if (h_cnt == 16'd0 && v_cnt == 16'd0 && frame_count == 32'd0) latched_fb_base <= fb_base_addr;
                    h_cnt <= h_cnt + 16'd1;
                end
            end
        end
    end
endmodule

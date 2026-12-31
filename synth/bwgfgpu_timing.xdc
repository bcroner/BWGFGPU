# BWGFGPU FPGA Timing Constraints (Vivado XDC - 250 MHz Core / 148.5 MHz TMDS)
create_clock -period 4.000 -name sys_clk [get_ports clk]

# Asynchronous active-low reset false path
set_false_path -from [get_ports rst_n]

# MMIO & DMA bus I/O delay bounds (40% of 4.0 ns period)
set_input_delay  -clock sys_clk 1.600 [get_ports {mmio_* dma_rd_* fb_wr_ready}]
set_output_delay -clock sys_clk 1.600 [get_ports {mmio_rdata irq_out dma_rd_req dma_rd_addr fb_wr_req fb_wr_addr fb_wr_data}]

# HDMI/DP 10-bit TMDS & I2S Audio PHY outputs
set_output_delay -clock sys_clk 1.200 [get_ports {hdmi_* i2s_*}]

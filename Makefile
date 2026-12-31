VERILATOR ?= verilator
RTL_SRCS := rtl/top/bwgfgpu_top.sv \
            rtl/io/bwgf_cmd_proc.sv \
            rtl/mem/igdc_dma_decoder.sv \
            rtl/ddg/ddg_core.sv \
            rtl/rt/bvh_rt_unit.sv \
            rtl/raster/tile_rasterizer.sv \
            rtl/shader/bwgf_shader_core.sv rtl/shader/bwgf_wavefront_sched.sv \
            rtl/display/bwgf_hdmi_phy.sv rtl/audio/bwgf_av_dma_engine.sv

sim:
	$(VERILATOR) --cc --exe --build -j 0 -Wall -Wno-UNUSED -Wno-UNDRIVEN \
		-CFLAGS "-std=c++20" --top-module bwgfgpu_top $(RTL_SRCS) tb/tb_bwgfgpu_top.cpp
	./obj_dir/Vbwgfgpu_top

lint_shader:
	$(VERILATOR) --lint-only -Wall -Wno-UNUSED rtl/shader/bwgf_shader_core.sv rtl/shader/bwgf_wavefront_sched.sv \
            rtl/display/bwgf_hdmi_phy.sv rtl/audio/bwgf_av_dma_engine.sv

clean:
	rm -rf obj_dir bwgfgpu_out.ppm

omnibus:
	$(VERILATOR) --cc --exe --build -j 0 -Wall -Wno-UNUSED -Wno-UNDRIVEN -CFLAGS "-std=c++20" \
		--top-module bwgfgpu_top $(RTL_SRCS) sw/omnibus_bwgfgpu_bridge.cpp
	./obj_dir/Vbwgfgpu_top

asm:
	c++ -std=c++20 -O2 -Wall -Wextra tools/bwgsl_asm.cpp -o obj_dir/bwgsl_asm
	./obj_dir/bwgsl_asm shaders/ddg_curvature.bwgsl obj_dir/ddg_curvature.bwgir

backend_demo:
	$(VERILATOR) --cc --exe --build -j 0 -Wall -Wno-UNUSED -Wno-UNDRIVEN -CFLAGS "-std=c++20" \
		--top-module bwgfgpu_top $(RTL_SRCS) backends/bwgfgraphics/bwgfgpu_backend_demo.cpp
	./obj_dir/Vbwgfgpu_top

triados_drm:
	$(VERILATOR) --cc --exe --build -j 0 -Wall -Wno-UNUSED -Wno-UNDRIVEN -CFLAGS "-std=c++20" \
		--top-module bwgfgpu_top $(RTL_SRCS) drivers/triados/triados_drm_demo.cpp
	./obj_dir/Vbwgfgpu_top

synth:
	mkdir -p obj_dir && yosys -s synth/synth_yosys.ys

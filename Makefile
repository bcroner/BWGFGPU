VERILATOR ?= verilator
CXX       ?= c++
JOBS      ?= 0
RTL_SRCS  := $(sort $(wildcard rtl/*/*.sv))
CXX_HDRS  := $(wildcard rtl/*.hpp include/*/*.hpp drivers/*/*.hpp backends/*/*.hpp tools/*.hpp tb/*.hpp tests/*.hpp)
LINT      := -Wall -Wno-UNUSED
# Warnings are fatal in `make lint` only, so a newer Verilator cannot break the simulations
VFLAGS    := --cc --exe --build -j $(JOBS) -O3 -Wno-fatal -Wno-lint -Wno-style -CFLAGS "-std=c++20 -O2" --top-module bwgfgpu_top

.PHONY: all test lint lint_shader asm sim omnibus backend_demo triados_drm demos bwgsl synth timing pnr clean
all: lint asm test bwgsl demos

# $(1) = program name, $(2) = C++ source
define SIM_PROGRAM
obj_dir/$(1)/Vbwgfgpu_top: $(RTL_SRCS) $(CXX_HDRS) $(2)
	mkdir -p obj_dir/$(1)
	$$(VERILATOR) $$(VFLAGS) -Mdir obj_dir/$(1) $(abspath $(RTL_SRCS) $(2))
endef
$(eval $(call SIM_PROGRAM,test,tests/test_gpu.cpp))
$(eval $(call SIM_PROGRAM,sim,tb/tb_bwgfgpu_top.cpp))
$(eval $(call SIM_PROGRAM,omnibus,sw/omnibus_bwgfgpu_bridge.cpp))
$(eval $(call SIM_PROGRAM,backend_demo,backends/bwgfgraphics/bwgfgpu_backend_demo.cpp))
$(eval $(call SIM_PROGRAM,triados_drm,drivers/triados/triados_drm_demo.cpp))

# Checks every unit against C++ reference models. `make test T=raster` runs the matching tests only.
test: obj_dir/test/Vbwgfgpu_top
	./$< $(T)

sim omnibus backend_demo triados_drm: %: obj_dir/%/Vbwgfgpu_top
	./$<

demos: sim omnibus backend_demo triados_drm

# Compiles BWGSL with BWGFGraphics' compiler, runs it on the simulated GPU and on BWGFGraphics' reference VM, and compares.
# Needs a BWGFGraphics checkout (0.7 or later): `make bwgsl BWGFGRAPHICS=path`. The default looks next to this repository.
BWGFGRAPHICS ?= $(firstword $(wildcard BWGFGraphics ../BWGFGraphics ../bwgfgraphics))
BWGSL_SRCS    = $(abspath $(addprefix $(BWGFGRAPHICS)/src/,bwgf_ir.cpp bwgsl_compiler.cpp bwgf_shader_vm.cpp bwgf_gpu_codegen.cpp))
obj_dir/bwgsl/Vbwgfgpu_top: $(RTL_SRCS) $(CXX_HDRS) tests/test_bwgsl.cpp $(wildcard $(BWGFGRAPHICS)/src/*.cpp $(BWGFGRAPHICS)/include/bwgf/*.hpp)
	@test -f "$(BWGFGRAPHICS)/src/bwgf_gpu_codegen.cpp" || { echo "BWGFGraphics 0.7+ not found: git clone https://github.com/bcroner/BWGFGraphics ../BWGFGraphics"; exit 1; }
	mkdir -p obj_dir/bwgsl
	$(VERILATOR) $(VFLAGS) -CFLAGS "-I$(abspath $(BWGFGRAPHICS))/include -DBWGSL_SHADER_DIR='\"$(abspath $(BWGFGRAPHICS))/shaders\"'" -Mdir obj_dir/bwgsl $(abspath $(RTL_SRCS) tests/test_bwgsl.cpp) $(BWGSL_SRCS)
bwgsl: obj_dir/bwgsl/Vbwgfgpu_top
	./$< $(T)

lint:
	$(VERILATOR) --lint-only $(LINT) --top-module bwgfgpu_top $(RTL_SRCS)

lint_shader:
	$(VERILATOR) --lint-only $(LINT) --top-module bwgf_wavefront_sched $(sort $(wildcard rtl/shader/*.sv rtl/math/*.sv))

obj_dir/bwgsl_asm: tools/bwgsl_asm.cpp $(CXX_HDRS)
	mkdir -p obj_dir
	$(CXX) -std=c++20 -O2 -Wall -Wextra $< -o $@

asm: obj_dir/bwgsl_asm
	for s in shaders/*.bwgsl; do ./obj_dir/bwgsl_asm $$s obj_dir/$$(basename $$s .bwgsl).bwgir || exit 1; done

# Generic-cell synthesis estimate; needs yosys
synth:
	mkdir -p obj_dir
	yosys -q -s synth/synth_yosys.ys

# Longest path between registers in each module, on ASAP7 (an open 7 nm library). Fails if one is over
# TIMING_PS picoseconds: 2,700 ps there is about 540 MHz on a 2 nm-class process, the pixel clock of a
# 2560 x 1600 screen at 120 Hz. Needs Yosys with the slang reader: the OSS CAD Suite, YOSYS=.../bin/yosys.
TIMING_PS ?= 2700
timing:
	python3 synth/asap7_timing.py --limit $(TIMING_PS)

# Place and route the three largest blocks on ASAP7 with OpenROAD, then place the whole GPU around them.
# For the slow corner run both scripts by hand with --corner SS --period 4000 (see docs/TIMING.md).
# After `make timing`. Needs `pip install openroad` (OPENROAD_PYTHON=python that has it) and ASAP7=a copy of
# OpenROAD-flow-scripts' flow/platforms/asap7. About 25 minutes and 8 GB for each large block.
PNR_PS ?= 2773
pnr:
	for b in bwgf_shader_core bvh_rt_unit tile_rasterizer; do python3 synth/asap7_pnr.py $$b --period $(PNR_PS) || exit 1; done
	python3 synth/asap7_top.py --period $(PNR_PS)

clean:
	rm -rf obj_dir *.ppm

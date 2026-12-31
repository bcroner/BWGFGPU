VERILATOR ?= verilator
CXX       ?= c++
JOBS      ?= 0
RTL_SRCS  := $(sort $(wildcard rtl/*/*.sv))
CXX_HDRS  := $(wildcard rtl/*.hpp include/*/*.hpp drivers/*/*.hpp backends/*/*.hpp tools/*.hpp tb/*.hpp tests/*.hpp)
LINT      := -Wall -Wno-UNUSED
# Warnings are fatal in `make lint` only, so a newer Verilator cannot break the simulations
VFLAGS    := --cc --exe --build -j $(JOBS) -O3 -Wno-fatal -Wno-lint -Wno-style -CFLAGS "-std=c++20 -O2" --top-module bwgfgpu_top

.PHONY: all test lint lint_shader asm sim omnibus backend_demo triados_drm demos clean
all: lint asm test demos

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

lint:
	$(VERILATOR) --lint-only $(LINT) --top-module bwgfgpu_top $(RTL_SRCS)

lint_shader:
	$(VERILATOR) --lint-only $(LINT) --top-module bwgf_wavefront_sched rtl/shader/bwgf_shader_core.sv rtl/shader/bwgf_wavefront_sched.sv

obj_dir/bwgsl_asm: tools/bwgsl_asm.cpp $(CXX_HDRS)
	mkdir -p obj_dir
	$(CXX) -std=c++20 -O2 -Wall -Wextra $< -o $@

asm: obj_dir/bwgsl_asm
	for s in shaders/*.bwgsl; do ./obj_dir/bwgsl_asm $$s obj_dir/$$(basename $$s .bwgsl).bwgir || exit 1; done

clean:
	rm -rf obj_dir *.ppm

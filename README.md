# BWGFGPU (`bcroner/BWGFGPU`)

**BWGFGPU** is an open-source SystemVerilog graphics accelerator for the [BWGFGraphics](https://github.com/bcroner/BWGFGraphics) stack: a rasterizer with programmable shader cores, a BVH ray tracer, a discrete differential geometry (DDG) curvature engine, display and audio output, and TriadOS drivers. General-purpose compute and SAT work stay on `BriansArch` / `BriansSupercompute`.

## Build and run

```bash
brew install verilator   # Ubuntu: sudo apt-get install -y verilator build-essential

make test                # every unit against a C++ reference model
make test T=raster       # only the tests whose name contains "raster"
make bwgsl               # BWGSL compiled by BWGFGraphics, on the GPU and on its reference VM
make demos               # the four programs below
make timing              # the longest logic path in each module, on an open 7 nm cell library
make pnr                 # place and route the three largest blocks; their timing with wires
make all                 # lint, assembler, tests, demos
```

| Target | What it does |
| :--- | :--- |
| `make sim` | Raw ring packets: cube curvature, shader readback, ray-traced octahedron → `bwgfgpu_out.ppm` |
| `make omnibus` | BriansOmnibus bridge over a slow, stalling bus |
| `make backend_demo` | BWGFGraphics adapter: 256×256 scene in four windows → `engine_bwgfgpu_frame.ppm` |
| `make triados_drm` | TriadOS DRM/KMS: render, page flip, then TMDS and audio decoded at the far end → `triados_drm_frame.ppm` |
| `make asm` | Assembles `shaders/*.bwgsl` with the standalone assembler |

Each one checks its own result and exits non-zero if it is wrong.

## Hardware (`rtl/`)

| Unit | |
| :--- | :--- |
| `io/bwgf_cmd_proc` | Registers, command ring, fences, interrupts |
| `mem/bwgf_dma_arbiter`, `bwgf_fb_writer` | Read DMA shared by four clients at any memory latency; framebuffer writes with byte strobes and back-pressure |
| `mem/igdc_dma_decoder` | Asset loading: raw, run-length, and stored BriansDB IGDC v2 archives |
| `ddg/ddg_curvature` | Half-edge walk: Gaussian curvature (angle defect) and mean curvature (cotangent Laplacian), with the same definitions as `BwgfManifold` |
| `ddg/ddg_core` | Adaptive 1-to-4 tessellation with displacement |
| `rt/bvh_rt_unit` | Exact integer BVH and triangle tests, closest hit, reflections about the surface normal with Schlick Fresnel, soft shadow mask |
| `raster/tile_rasterizer` | 4× edge coverage, perspective-correct colour and UV, depth, instancing, blending, shadows |
| `shader/` | Eight fixed-point SIMD cores with lane shuffles, division, roots, logarithms, atomics, barriers and bilinear mipmapped texturing |
| `display/bwgf_hdmi_phy` | Tear-free scanout to TMDS |
| `audio/bwgf_av_dma_engine` | PCM ring to I2S and audio packets |

Registers, command formats, memory map and instruction set: **[docs/PROGRAMMING.md](docs/PROGRAMMING.md)**.

## Software

* `include/BWGFGraphics/BWGFGPUAdapter.hpp` — single drop-in header: `.bwgsl` assembler, BVH and half-edge builders, frame submission.
* `drivers/triados/` — device class and DRM/KMS-style interface (GEM buffers, submit, fences, page flip, audio) over the DMA pool in `dts/bwgfgpu.dtsi`.
* `backends/bwgfgraphics/bwgfgpu_backend.hpp` — thinner backend on top of the driver.
* `tb/sim_harness.hpp` — the simulated GPU plus host memory with adjustable latency and stalls.

## Limits

* **Placed on an open 7 nm library, as blocks and as a whole.** `make pnr` places and routes the three largest blocks with OpenROAD and then places the whole GPU around them. At a typical corner the whole GPU needs 2.78 ns against a target of 2.77 (539 MHz on a 2 nm-class process, where a 2560 × 1600 screen at 120 Hz needs 541): on target, with nothing spare. At the slow corner it is 1.44 times slower, 375 MHz, about 83 Hz on that screen; faster cells recovered the gap on the one block tried. The memory is a stand-in, the whole GPU is not globally routed, and paths to its ports are not closed. [docs/TIMING.md](docs/TIMING.md) has the numbers and what is left out. Multiplications and divisions take several clocks: a triangle costs about 100 clocks to set up and a span 25 to 40 before its pixels.
* **128×128 pixels per window** (16,384), set by on-chip memory. Larger targets are drawn in windows, repeating the scene for each.
* **Coded IGDC archives are decompressed in software.** The hardware reads stored ones and reports an error for the rest.
* **Video is DVI-style TMDS** at one pixel per core clock. Audio packets come out on a separate port, not inside HDMI data islands.
* **BWGSL runs as `@fragment` and `@compute` only**, compiled with `bwgslc --target=bwgfgpu`. A pixel receives its texture coordinate, position and vertex colour. Normals, curvature and world position do not reach it, so shaders that shade by geometry need the rasterizer to carry more attributes first.
* **`make synth` and `make timing` need a Yosys with a full SystemVerilog front end**, such as the slang reader in the OSS CAD Suite. The stock parser stops at the first file.
* Adaptive tessellation does not stitch neighbours, so cracks can appear between split and unsplit triangles. `PBR_GGX` is a screen-space highlight, not a full lighting model.

## License

AGPL-3.0, see `LICENSE`.

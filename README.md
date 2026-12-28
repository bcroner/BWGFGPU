# BWGFGPU (`bcroner/BWGFGPU`)

**BWGFGPU** is an open-source SystemVerilog hardware graphics accelerator designed natively around **BWGFGraphics** (`bwgf_ir` / `.bwgsl`), **Discrete Differential Geometry (DDG)**, **Hardware BVH Ray-Tracing**, and **BriansDB / IGDC** streaming asset decompression.

## Ecosystem Architecture
* **Dedicated Graphics & Geometry Silicon:** General-purpose compute and SAT workloads remain on `BriansArch` / `BriansSupercompute`; `BWGFGPU` dedicates 100% of its pipeline to graphics, DDG curvature operators, BVH traversal, and shader wavefronts.
* **Hardware Units (`rtl/`):**
  * `rtl/io/bwgf_cmd_proc.sv` — MMIO register file (`0x4000_0000` base) & zero-copy ring buffer DMA command processor.
  * `rtl/mem/igdc_dma_decoder.sv` — Hardware BriansDB (`.bdb`) / IGDC streaming decompressor targeting L1 scratchpad SRAM.
  * `rtl/ddg/ddg_core.sv` — Half-edge walker & fixed-point Q16.16 Gaussian angle-defect / cotangent Laplacian ALU.
  * `rtl/rt/bvh_rt_unit.sv` — 32-entry hardware BVH stack & Möller–Trumbore ray-triangle intersector.
  * `rtl/raster/tile_rasterizer.sv` — Tile-based edge-equation rasterizer & ROP writeout.
  * `rtl/shader/bwgf_shader_core.sv` — 64-bit `bwgf_ir` SIMD wavefront execution core (`v0`–`v255`, 128-bit vector registers).

## Build & Simulate (Verilator)
```bash
brew install verilator   # macOS (or apt install verilator on Ubuntu)
make sim
open bwgfgpu_out.ppm
```

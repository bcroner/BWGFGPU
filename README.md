# BWGFGPU (`bcroner/BWGFGPU`)

**BWGFGPU** is an open-source SystemVerilog hardware graphics accelerator designed natively around **BWGFGraphics** (`bwgf_ir` / `.bwgsl`), **Discrete Differential Geometry (DDG)**, **Hardware BVH Ray-Tracing**, **TriadOS DRM/KMS**, and **BriansDB / IGDC** streaming asset decompression.

## Ecosystem Architecture
* **Dedicated Graphics & Geometry Silicon:** General-purpose compute and SAT workloads remain on `BriansArch` / `BriansSupercompute`; `BWGFGPU` dedicates 100% of its pipeline to graphics, DDG curvature operators, BVH traversal, and shader wavefronts.
* **Hardware Units (`rtl/`):**
  * `rtl/io/bwgf_cmd_proc.sv` — MMIO register file (`0x4000_0000` base) & zero-copy circular DMA ring-buffer command processor (`CMD_IGDC_DECODE`, `CMD_BIND_SHADER`, `CMD_BIND_MESH`, `CMD_DDG_DISPATCH`, `CMD_DRAW_RASTER`, `CMD_TRACE_RAYS`, `CMD_RUN_SHADER`, `CMD_FENCE`).
  * `rtl/mem/igdc_dma_decoder.sv` — Hardware BriansDB (`.bdb`) / IGDC streaming decompressor targeting L1 scratchpad SRAM.
  * `rtl/ddg/ddg_core.sv` — Half-edge walker & fixed-point Q16.16 Gaussian angle-defect / cotangent Laplacian ALU.
  * `rtl/rt/bvh_rt_unit.sv` — 32-entry hardware BVH stack, division-free 3D slab Ray–AABB intersector, Möller–Trumbore triangle intersector, and multi-bounce Fresnel specular reflections (`max_bounces = 2`).
  * `rtl/raster/tile_rasterizer.sv` — 8×8 tile-based edge-equation rasterizer with perspective-correct attribute/UV interpolation (`Q14` reciprocal `1/Z`), hardware 16-bit Z-Buffer (`0x20000`), ray-traced shadow modulation (`0x1C000`), and `SRC_ALPHA` ROP blending.
  * `rtl/shader/bwgf_shader_core.sv` & `rtl/shader/bwgf_wavefront_sched.sv` — 8-core 64-bit `bwgf_ir` SIMD wavefront execution cluster (`v0`–`v255`, 128-bit vector registers) with bilinear `TEX_SAMPLE` (`0x43`) and hardware reflection compositing `REFL_BLEND` (`0x44`).
* **Software Stack & Drivers:**
  * `include/BWGFGraphics/BWGFGPUAdapter.hpp` — `BWGFGraphics` hardware backend, inline `.bwgsl` assembler, and host-side Surface Area Heuristic (SAH) BVH builder (`build_sah_bvh`).
  * `drivers/triados/bwgfgpu_drm.hpp` — TriadOS DRM/KMS kernel/userspace UAPI (`BWGF_GET_PARAM`, `BWGF_GEM_CREATE`, `BWGF_SUBMIT`, `BWGF_WAIT_FENCE`, `MODE_SET_CRTC`, `MODE_PAGE_FLIP`) backed by the Device Tree reserved DMA pool (`dts/bwgfgpu.dtsi`).

## L1 Scratchpad SRAM Memory Map (256K × 64-bit Words)

| Word Offset | Byte Offset | Region |
| :--- | :--- | :--- |
| `0x00000` – `0x03FFF` | `0x00000` – `0x1FFFF` | Primary Vertex Buffer Objects (VBOs) |
| `0x04000` – `0x07FFF` | `0x20000` – `0x3FFFF` | DDG Curvature & Adaptively Tessellated Meshes |
| `0x0C000` – `0x0FFFF` | `0x60000` – `0x7FFFF` | Texture Memory (`64×64` RGBA8 Bilinear Bank) |
| `0x10000` – `0x13FFF` | `0x80000` – `0x9FFFF` | Hardware 2-Word BVH AABB Tree Nodes |
| `0x14000` – `0x17FFF` | `0xA0000` – `0xBFFFF` | Tile Color Attachment / ROP Blend Buffer |
| `0x18000` – `0x1BFFF` | `0xC0000` – `0xDFFFF` | Multi-Bounce Ray-Traced Specular Reflection Buffer |
| `0x1C000` – `0x1FFFF` | `0xE0000` – `0xFFFFF` | Hybrid Ray-Traced Shadow Occlusion Mask |
| `0x20000` – `0x2FFFF` | `0x100000` – `0x17FFFF` | 16-Bit Per-Pixel Hardware Z-Buffer |

## Build & Simulate (Verilator)
```bash
brew install verilator   # macOS (or sudo apt-get install -y verilator build-essential on Ubuntu)

make sim                 # Top-level RTL testbench -> bwgfgpu_out.ppm
make backend_demo        # BWGFGraphics full 3D + RT + DDG demo -> engine_bwgfgpu_frame.ppm
make triados_drm         # TriadOS DRM/KMS GEM + SAH BVH + Z-Buffer demo -> triados_drm_frame.ppm
make omnibus             # BriansOmnibus MMIO/DMA bridge verification
make asm                 # Standalone .bwgsl -> .bwgir assembler
```

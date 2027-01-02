# Changelog

## Unreleased (after v1.6.0)

### Added
- `make pnr`: the shader core, rasteriser and ray tracer placed and globally routed on ASAP7 with OpenROAD, then the whole GPU placed around them with a stand-in memory. Whole GPU: 539 MHz at a typical corner against 541 wanted, 375 MHz at the slow corner (docs/TIMING.md). Blocks keep their own copies of reset and settings. To get there the ray tracer's and rasteriser's arithmetic was spread over more steps; pictures are unchanged, and the demos take 21% to 43% more clocks than v1.6.
- `make timing`: every module mapped to an open 7 nm cell library, with a limit on the longest path. `make test` has a group, `exact`, that holds 27 pictures to the bit.
- Shader cores can run compiled BWGSL: lane shuffles, RGBA8 pack and unpack, minimum and maximum, division, square root, log2, exp2, integer and bitwise operations, equality and branch-if-zero. `bwgslc --target=bwgfgpu` in BWGFGraphics 0.7 compiles to them, and `make bwgsl` checks the results against BWGFGraphics' reference VM.
- `CMD_DISPATCH_COMPUTE` runs a program over an x × y × z grid; `ATOMIC_ADD` and `BARRIER`; push constants.
- `synth/` scripts.
- Curvature engine: Gaussian and mean curvature per vertex by half-edge walk. Mode 0 used to run the tessellator.
- `make test`: 14 test groups against C++ reference models, with varied memory latency and write stalls.
- Commands `SET_WINDOW`, `CLEAR`, `BIND_TARGET`; separate display base and size; vertical blank interrupt; display timing registers; asset loading through MMIO.
- Stored BriansDB IGDC v2 archives load directly. BVHs hold up to 8,192 nodes, was 128.
- Camera view for the ray tracer; `GEM_CLOSE` and pool limits in the DRM layer; shader watchdog; `docs/PROGRAMMING.md`.

### Fixed
- The RTL did not build with the Verilator that CI installs; `make lint_shader` and `make asm` failed too.
- Any read latency above zero, or two units reading at once, lost or misdelivered data.
- Framebuffer writes overlapped the next pixel, so scanout showed every other pixel black; writes were dropped while the bus was busy.
- The ray tracer took the first hit instead of the closest, skipped boxes for rays with negative direction, and reflected about a made-up normal.
- Triangles sharing an edge showed the background through the seam; textured edges were not antialiased; mip level was wrong.
- Shader jumps landed one instruction early; mean curvature read the Gaussian table; a fault could restart cores that were still running.
- Fences could signal before the last pixels were written; soft reset left the ring tail, fence and running units behind.
- I2S sent the channels swapped and cut samples short; most HDMI audio packets were dropped.
- Assembler: hex constants ending in F were read as decimals; the standalone tool did not know `REFL_BLEND` and `PBR_GGX`. There is now one assembler.
- Adapter and drivers: batches longer than the ring overwrote it; tessellation sent the wrong opcode; a second shader in a batch replaced the first.
- The demos passed while drawing an empty frame.

### Changed (check these if you have code of your own on top)
- No long arithmetic between registers any more; the longest path fell from about 185 ns to about 2 ns on ASAP7 cells, and the rasterizer's logic shrank to about a twentieth. Results are bit for bit the same. Clock counts are not:
  - The rasterizer sets each triangle up with sequential multipliers (about 100 clocks) and steps plane equations by addition; each span takes 25 to 40 clocks before its pixels. Vertex coordinates, after the instance offset and window, must lie within ±2^18.
  - A shader instruction takes one clock more (registers are read in a step of their own); `PBR_GGX` takes about 50 more.
  - The ray tracer takes four clocks more per triangle and one more per box.
- `CMD_DISPATCH_COMPUTE` is opcode `0C` and takes a grid. It briefly shared `09` with `SET_WINDOW` and took a wave count.
- A wave started by a command sees pixel (0…7, 0) instead of wherever the rasterizer stopped.
- `fb_wr_data` now carries the pixel in its own half of the word, selected by the new `fb_wr_strb`.
- `CMD_IGDC_DECODE` copies raw words by default. Run-length decoding needs flags = 1.
- `MODE_PAGE_FLIP` changes only what is displayed. Choose the render target with `CMD_BIND_TARGET`.
- `aud_clk_div` counts clocks per I2S half-bit, not per sample.
- `BWGFGPUAdapter::enqueue_ddg_pass` became `enqueue_ddg_curvature`, and `dispatch_ddg_pass` became `dispatch_curvature`.

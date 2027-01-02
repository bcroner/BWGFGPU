# BWGFGPU programming reference

Constants for all of this are in `rtl/bwgf_isa.hpp`.

## Bus

| Port | Contract |
| :--- | :--- |
| `mmio_*` | 32-bit registers. Writes take effect at the clock edge, reads are combinational. |
| `dma_rd_*` | One 64-bit read per `dma_rd_req` pulse. Memory accepts every pulse (at most 8 are outstanding) and answers in order with `dma_rd_valid`, after any latency. |
| `fb_wr_*` | 64-bit writes with byte strobes (`fb_wr_strb`), held until `fb_wr_ready`. |

## Registers (base `0x4000_0000`)

| Offset | Name | Meaning |
| :--- | :--- | :--- |
| `000` | GPU_ID | `0x42574701` |
| `004` | GPU_STATUS | [0] idle, [1] busy, [2] ring empty, [3] an error bit is set |
| `008` | GPU_CTRL | [0] run, [1] soft reset (self-clearing: empties the ring, clears the fence, stops the render units), [2] display on |
| `00C` / `010` | IRQ_STATUS / IRQ_MASK | [0] fence, [1] bad asset, [2] bad command, shader fault or bad mesh, [3] audio underrun, [4] vertical blank, [5] target too large. Write 1 to clear. |
| `020`–`030` | RING_BASE_LO/HI, RING_SIZE, RING_HEAD, RING_TAIL | Size in 64-bit words, a power of two. Head and tail count up without wrapping. |
| `040` | FENCE_VALUE | Last fence reached. Every earlier pixel is then in memory. |
| `050`–`058` | FB_BASE_LO/HI, FB_DIMS | Render target, `{height, width}`. Also what is displayed while SCAN_* are 0. |
| `060`–`06C` | IGDC_SRC_LO/HI, IGDC_DST_SRAM, IGDC_LEN_CTRL | Asset load without the ring. LEN_CTRL: [23:0] bytes, [25:24] format, write [31] to start; [31] reads 1 until done. |
| `070` / `074` | PERF_CYCLES / PERF_RAYS | Since the last reset |
| `078` | SHADER_OUT_LO | Low 32 bits of `v254` on core 0 |
| `07C` | ACTIVE_CORES | [7:0] running now, [15:8] used since the last reset |
| `080`–`098` | AUD_RING_BASE_LO/HI, AUD_RING_SIZE, AUD_RING_HEAD, AUD_RING_TAIL, AUD_CTRL, AUD_SAMPLE_CNT | Ring words hold two stereo frames, `{R1, L1, R0, L0}`. AUD_CTRL: [0] on, [1] reset, [15:8] clocks per I2S BCLK half-period (0 = 8). One frame takes 64 × that many clocks. |
| `09C` | DDG_OUT_TRIS | Triangles written by the last tessellation |
| `0A0`–`0A8` | SCAN_BASE_LO/HI, SCAN_DIMS | Displayed buffer. Latched at vertical blank, so flips do not tear. |
| `0AC` / `0B0` | FRAME_COUNT / SCAN_UNDERRUN | |
| `0B4` | MAX_TARGET_PX | 16384 |
| `0B8` / `0BC` | SCAN_HTIMING / SCAN_VTIMING | `{back porch, sync, front porch}`, 8 bits each. Defaults 4/8/4 pixels and 2/2/2 lines. For 640×480 use `0x306010` and `0x21020A`. |

## Commands

Header: `{opcode[63:56], payload words[55:48], flags[47:32], imm[31:0]}`, then the payload. Extra payload words are skipped. A missing payload word or an unknown opcode raises IRQ bit 2 and the command is ignored.

| Op | Command | Fields |
| :--- | :--- | :--- |
| `00` | NOP | |
| `01` | FENCE | imm = value |
| `02` | IGDC_DECODE | flags = format; p0 = source address; p1 = `{SRAM byte address, byte length}` |
| `03` | BIND_SHADER | imm = instruction cache slot; p0 = address; p1 = instruction count |
| `04` | BIND_MESH | p0 = vertex buffer (SRAM word); p1 = triangles, or set flags[0] to take DDG_OUT_TRIS |
| `05` | DDG_DISPATCH | flags = mode; imm = count. Modes 0 Gaussian, 1 mean, 3 both: p0 = vertex table, p1 = half-edge table (SRAM words). Mode 2 tessellate the bound mesh: p0 = output (default `0x00800`) |
| `06` | DRAW_RASTER | p0 = `{shader entry[41:32], vertices[31:0]}`, 0 vertices = whole mesh; p1 = [15:0] instances, [16] clear depth and shade, [17] shade, [18] use the instance table even for one instance |
| `07` | TRACE_RAYS | p0 = `{height, width}`; p1 = path segments, 0 = shadow pass; flags[0] = look from the viewer instead of the floor plane |
| `08` | RUN_SHADER | imm = entry; flags[3:0] = waves of 8 cores |
| `09` | SET_WINDOW | p0 = `{h, w, y, x}`; `h = w = 0` = whole target |
| `0A` | CLEAR | imm = ABGR colour; flags [0] depth, [1] colour, [2] shadow and reflection buffers |
| `0B` | BIND_TARGET | p0 = address; p1 = `{height, width}` |
| `0C` | DISPATCH_COMPUTE | imm = entry; p0 = `{z[47:32], y[31:16], x[15:0]}`, the grid. Runs the program once per point, eight at a time along x. |

**Asset formats.** 0 = raw words. 1 = run length: a word `{0x01, count[15:0], value[39:0]}` is a run, any other word is a literal. 2 = a BriansDB IGDC v2 archive whose *stored* flag is set. An IGDC archive with a coded payload raises IRQ bit 1: decompress it with `igdc::decompress` first.

**Large targets.** The on-chip depth, colour, shadow and reflection buffers hold 16,384 pixels (128×128). A draw or trace on a bigger window is refused with IRQ bit 5. For a bigger target, repeat the scene once per window with SET_WINDOW; `BWGFGPUAdapter::windows()` lists the windows.

## L1 scratchpad (256K × 64-bit words)

| Words | Contents |
| :--- | :--- |
| `00000`–`03FFF` | Vertex buffers. Tessellator output defaults to `00800`. |
| `04000`–`05FFF` | Gaussian curvature, one Q16.16 value per vertex |
| `06000`–`07FFF` | Mean curvature, one Q16.16 value per vertex |
| `08000`–`0BFFF` | Instance table `{tint RGB555, dz, dy, dx}` |
| `0C000`–`0FFFF` | Texture: 64×64 RGBA8, mips at +`1000`, +`1400`, +`1500` |
| `10000`–`13FFF` | BVH, two words per node |
| `14000`–`17FFF` | Colour (blend) buffer and edge coverage |
| `18000`–`1BFFF` | Reflection buffer |
| `1C000`–`1FFFF` | Shadow mask, 0–4 per pixel |
| `20000`–`23FFF` | Depth, 16 bits per pixel, smaller is nearer |
| `24000`–`240FF` | Push constants of compiled BWGSL, one per word |
| `24100`–`31FFF` | Free: buffers for compute |
| `32000`–`33FFF` | Curvature vertex table (adapter default) |
| `34000`–`3FFFF` | Half-edge table (adapter default) |

**Vertex:** two words, `{0, z, y, x}` and `{ABGR, v, u}`. Positions are 16-bit unsigned in pixels, `u`/`v` are Q8.8 texels.

**BVH node:** `{left_hi, right_hi, min z, y, x}` and `{left_lo, leaf, right_lo[6:0], max z, y, x}`. Inner nodes hold two child ids, each larger than their own; leaves hold the first triangle and the count. A zero second word in node 0 means "no tree", and every triangle is tested.

**Curvature tables:** vertex `{first half-edge, z, y, x}` with signed Q8.8 positions; half-edge `{corner[33:32], twin, origin}`. The half-edges of face *f* are 3*f* … 3*f*+2, `0xFFFF` means none, and a boundary vertex starts at its half-edge without a twin. `build_halfedge_mesh` makes both. Definitions match `BwgfManifold` in BWGFGraphics:

- K = 2π − Σ corner angles (π − Σ on a boundary), in radians
- H = ‖Σ ½(cot α + cot β)(xⱼ − xᵢ)‖ / 2A, with A a third of the surrounding face area; 0 on a boundary

## Shader cores

Eight cores, each with 256 registers of four Q16.16 lanes and a shared 1,024-instruction cache. Instruction: `{op, dst, src0, src1, imm[31:0]}`. A program that runs 65,535 instructions without HALT is stopped and raises IRQ bit 2.

| Op | Assembly | Result |
| :--- | :--- | :--- |
| `00` | `NOP` | |
| `01` | `MOV d, a` / `MOV d, imm` | copy, or imm in all lanes |
| `02` `03` `04` | `FADD` / `FSUB` / `FMUL d, a, b` | per lane |
| `05` | `FFMA d, a, b, c` | a × b + c |
| `08` | `DOT3 d, a, b` (also `DOT2`, `DOT4`) | dot product of the first three, two or four lanes, in lane 0 |
| `09` | `SHUF d, a, b, imm` | build a vector from any lanes: hex digit *n* of imm (lowest first) picks lane *n*. 0–3 = a, 4–7 = b, 8 = zero |
| `0A` `0B` | `PACK d, a` / `UNPACK d, a` | four lanes 0…1 to one RGBA8 word, rounded and clamped, and back |
| `0C` `0D` | `FMIN` / `FMAX d, a, b` | per lane, signed |
| `0E` | `FDIV` / `IDIV` / `UDIV d, a, b` | Q16.16 (saturating), signed or unsigned integer; x / 0 = 0 |
| `0F` `17` `18` | `SQRT` / `LOG2` / `EXP2 d, a` | Q16.16. SQRT of a negative is 0, LOG2 of 0 or less is −32768, EXP2 saturates |
| `10` | `IMUL d, a, b` | low 32 bits, per lane |
| `11` `12` `13` | `AND` / `OR` / `XOR d, a, b` | |
| `14` `15` `16` | `SHL` / `SHR` / `SAR d, a, b, imm` | shift by lane of b + imm, modulo 32. For a constant shift, b = `zero` |
| `24` `25` | `DDG_GAUSS_K` / `DDG_MEAN_H d, a` | curvature of vertex number a |
| `40` | `L1_LD4 d, a, imm` | 64-bit word at SRAM address a + imm |
| `41` | `L1_ST4 a, b, imm` | store the low 64 bits of b at a + imm |
| `43` | `TEX_SAMPLE d, a, imm` | bilinear texel, a = `{mip, v, u}` |
| `44` | `REFL_BLEND d, a, b, imm` | 75% colour a + 25% reflection buffer at pixel b |
| `45` | `PBR_GGX d, a, b, imm` | colour a + highlight at pixel b, roughness imm |
| `46` | `ATOMIC_ADD d, a, b, imm` | adds b to the low half of the word at a + imm; d = the value before. No other core can get in between |
| `50` `56` | `CMP_LT` / `CMP_EQ d, a, b` | on lane 0, signed; all ones if true, else 0 |
| `51` | `SEL d, a, b, c` | c ≠ 0 ? a : b |
| `52` `53` `57` | `JMP label` / `BR_NZ label, a` / `BR_Z label, a` | |
| `54` | `BARRIER` | wait until every core of the wave is here or has stopped |
| `55` | `EMIT` | publish `v254` and carry on |
| `5F` | `HALT` | publish `v254` and stop |

Every instruction takes at least four clocks: fetch, read the registers, execute, write back. Opcodes `0E`, `0F`, `17` and `18` work through the lanes one by one, 17 to 50 clocks each; bits 5:4 of the instruction limit them to the first one, two or three lanes (0 = all four). FADD, FSUB, FMIN, FMAX and CMP_* work on integers too.

Programs can be written in assembly, or in BWGSL and compiled with BWGFGraphics' `bwgslc --target=bwgfgpu`; its `BWGSL_SPEC.md`, section 11, has the conventions. `make bwgsl` tests that path.

In a compute dispatch `v250` holds the invocation's `{0, z, y, x}` as integers. Otherwise, on entry `v250` holds the pixel, `v251` the texture coordinate and `v252` the vertex colour. The pixel colour is read from `v254` (`FragColor`). `v255` (`zero`) reads 0. In assembly, a number with a decimal point or an `f` suffix is Q16.16; other numbers are plain integers.

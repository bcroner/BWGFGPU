#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <vector>
#include "Vbwgfgpu_top.h"
#include "verilated.h"
#include "bwgfgpu_drm.hpp"
#include "../../include/BWGFGraphics/BWGFGPUAdapter.hpp"

using namespace triados::drm;
using bwgf::hw::CmdOpcode;
using bwgf::hw::pack_cmd_header;

static uint64_t pack_vtx_pos(uint16_t x, uint16_t y, uint16_t z) {
    return (uint64_t(z) << 32) | (uint64_t(y) << 16) | x;
}
static uint64_t pack_vtx_attr(uint16_t u, uint16_t v, uint32_t abgr) {
    return (uint64_t(abgr) << 32) | (uint64_t(v) << 16) | u;
}

static uint64_t pack_bvh_min(uint16_t min_x, uint16_t min_y, uint16_t min_z) {
    return (uint64_t(min_z) << 32) | (uint64_t(min_y) << 16) | min_x;
}
static uint64_t pack_bvh_max(uint8_t left_or_first, uint8_t right_or_count, uint16_t max_x, uint16_t max_y, uint16_t max_z) {
    return (uint64_t(left_or_first) << 56) | (uint64_t(right_or_count) << 48) |
           (uint64_t(max_z) << 32) | (uint64_t(max_y) << 16) | max_x;
}

static std::vector<uint64_t> pack_bdb_raw(const std::vector<uint64_t>& raw) {
    std::vector<uint64_t> out;
    out.reserve(raw.size() + 2);
    out.push_back((uint64_t(raw.size() * 8) << 32) | 0x42444231ULL); // "BDB1" header
    out.push_back((uint64_t(raw.size()) << 16) | 0x0000ULL);          // Chunk type 0 = raw u64 words
    out.insert(out.end(), raw.begin(), raw.end());
    return out;
}

static uint64_t pack_inst_desc(int16_t dx, int16_t dy, int16_t dz, uint8_t r5, uint8_t g5, uint8_t b5) {
    uint16_t tint = (uint16_t(b5 & 0x1F) << 10) | (uint16_t(g5 & 0x1F) << 5) | uint16_t(r5 & 0x1F);
    return (uint64_t(tint) << 48) | (uint64_t(uint16_t(dz)) << 32) |
           (uint64_t(uint16_t(dy)) << 16) | uint16_t(dx);
}

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    Vbwgfgpu_top rtl;
    std::unordered_map<uint64_t, uint64_t> phys_ram;

    auto tick = [&]() {
        rtl.clk = 0; rtl.eval(); rtl.dma_rd_valid = 0;
        if (rtl.dma_rd_req) { rtl.dma_rd_valid = 1; rtl.dma_rd_data = phys_ram[rtl.dma_rd_addr]; }
        if (rtl.fb_wr_req && rtl.fb_wr_ready) phys_ram[rtl.fb_wr_addr] = rtl.fb_wr_data;
        rtl.clk = 1; rtl.eval();
    };
    rtl.rst_n = 0; rtl.fb_wr_ready = 1;
    for (int i = 0; i < 4; ++i) tick();
    rtl.rst_n = 1; tick();

    BusOps bus {
        .mmio_wr = [&](uint32_t o, uint32_t v) { rtl.mmio_valid=1; rtl.mmio_we=1; rtl.mmio_addr=o&0xFFF; rtl.mmio_wdata=v; tick(); rtl.mmio_valid=0; rtl.mmio_we=0; },
        .mmio_rd = [&](uint32_t o) -> uint32_t { rtl.mmio_valid=1; rtl.mmio_we=0; rtl.mmio_addr=o&0xFFF; rtl.eval(); uint32_t v=rtl.mmio_rdata; rtl.mmio_valid=0; return v; },
        .dma_write = [&](uint64_t p, const void* s, size_t n) {
            for (size_t i = 0; i < n; i += 8) { uint64_t w=0; std::memcpy(&w, static_cast<const uint8_t*>(s)+i, std::min<size_t>(8, n-i)); phys_ram[p+i]=w; }
        },
        .dma_read = [&](uint64_t p, void* d, size_t n) {
            for (size_t i = 0; i < n; i += 4) { uint32_t px = uint32_t(phys_ram[p+i]); std::memcpy(static_cast<uint8_t*>(d)+i, &px, 4); }
        },
        .step_cycles = [&](uint32_t n) { for (uint32_t i = 0; i < n; ++i) tick(); }
    };

    constexpr uint16_t W = 128, H = 128;
    TriadDrmDevice drm(bus);
    if (!drm.probe_and_bind(W, H)) {
        std::fprintf(stderr, "TriadDrmDevice: failed to probe BWGFGPU at MMIO 0x40000000\n");
        return 1;
    }

    // 1. Allocate GEM Buffer Objects for Texture, Shader Binary, Floor VBO, and Hero Mesh VBO
    DrmBwgfGemCreate tex_bo{5440 * 8}, shd_bo{512}, comp_shd_bo{256}, floor_bo{6 * 16}, mesh_bo{3 * 16}, pierce_bo{3 * 16}, inst_bo{4 * 8}, bvh_bo{6 * 8}, back_fb{W * H * 4};
    drm.ioctl(DrmIoctl::BWGF_GEM_CREATE, &tex_bo);
    drm.ioctl(DrmIoctl::BWGF_GEM_CREATE, &shd_bo);
    drm.ioctl(DrmIoctl::BWGF_GEM_CREATE, &comp_shd_bo);
    drm.ioctl(DrmIoctl::BWGF_GEM_CREATE, &floor_bo);
    drm.ioctl(DrmIoctl::BWGF_GEM_CREATE, &mesh_bo);
    drm.ioctl(DrmIoctl::BWGF_GEM_CREATE, &bvh_bo);
    drm.ioctl(DrmIoctl::BWGF_GEM_CREATE, &pierce_bo);
    drm.ioctl(DrmIoctl::BWGF_GEM_CREATE, &inst_bo);
    drm.ioctl(DrmIoctl::BWGF_GEM_CREATE, &back_fb);

    // Populate 4-level box-filtered mipmap pyramid (64x64 + 32x32 + 16x16 + 8x8 = 5440 texels)
    std::vector<uint64_t> tex(5440);
    for (uint32_t y = 0; y < 64; ++y)
        for (uint32_t x = 0; x < 64; ++x) {
            bool chk = (((x >> 3) ^ (y >> 3)) & 1) != 0;
            uint8_t r = chk ? 40 : 210, g = chk ? 190 : 80, b = chk ? 245 : 150;
            tex[y * 64 + x] = (0xFFU << 24) | (uint32_t(b) << 16) | (uint32_t(g) << 8) | r;
        }
    uint32_t src_off = 0, dst_off = 4096;
    for (uint32_t sz = 32; sz >= 8; sz >>= 1) {
        uint32_t psz = sz << 1;
        for (uint32_t y = 0; y < sz; ++y)
            for (uint32_t x = 0; x < sz; ++x) {
                uint32_t c00 = uint32_t(tex[src_off + (y*2)*psz + (x*2)]);
                uint32_t c10 = uint32_t(tex[src_off + (y*2)*psz + (x*2+1)]);
                uint32_t c01 = uint32_t(tex[src_off + (y*2+1)*psz + (x*2)]);
                uint32_t c11 = uint32_t(tex[src_off + (y*2+1)*psz + (x*2+1)]);
                uint8_t r = ((c00&0xFF) + (c10&0xFF) + (c01&0xFF) + (c11&0xFF)) >> 2;
                uint8_t g = (((c00>>8)&0xFF) + ((c10>>8)&0xFF) + ((c01>>8)&0xFF) + ((c11>>8)&0xFF)) >> 2;
                uint8_t b = (((c00>>16)&0xFF) + ((c10>>16)&0xFF) + ((c01>>16)&0xFF) + ((c11>>16)&0xFF)) >> 2;
                tex[dst_off + y * sz + x] = (0xFFU << 24) | (uint32_t(b) << 16) | (uint32_t(g) << 8) | r;
            }
        src_off = dst_off;
        dst_off += sz * sz;
    }
    drm.gem_write(tex_bo.handle, tex.data(), tex.size() * 8);

    // Compile & upload shaders/textured_tile.bwgsl into shader GEM BO
    std::ifstream ifs("shaders/textured_tile.bwgsl");
    std::ostringstream ss; ss << ifs.rdbuf();
    auto ir = bwgf::gpu::assemble_bwgsl(ss.str());
    drm.gem_write(shd_bo.handle, ir.data(), ir.size() * 8);

    // Assemble shaders/compute_reduce.bwgsl at instruction cache PC 64
    std::ifstream cifs("shaders/compute_reduce.bwgsl");
    std::ostringstream css; css << cifs.rdbuf();
    auto comp_ir = bwgf::gpu::assemble_bwgsl(css.str());
    drm.gem_write(comp_shd_bo.handle, comp_ir.data(), comp_ir.size() * 8);

    // Populate coarse triangle & perspective floor VBOs
    std::vector<uint64_t> hero = {
        pack_vtx_pos(18, 28, 0x1C00),  pack_vtx_attr(0, 0, 0xFF2020FF),
        pack_vtx_pos(110, 64, 0x2800), pack_vtx_attr(0, 0, 0xFF20FF20),
        pack_vtx_pos(18, 106, 0x1C00), pack_vtx_attr(0, 0, 0xFFFF4020)
    };
    drm.gem_write(mesh_bo.handle, hero.data(), hero.size() * 8);

    constexpr uint16_t UV = 63 << 8;
    std::vector<uint64_t> floor_vbo = {
        pack_vtx_pos(32, 16, 0x7800),  pack_vtx_attr(0, 0, 0xFFFFFFFF),
        pack_vtx_pos(96, 16, 0x7800),  pack_vtx_attr(UV, 0, 0xFFFFFFFF),
        pack_vtx_pos(124, 120, 0x2800),pack_vtx_attr(UV, UV, 0xFFFFFFFF),
        pack_vtx_pos(32, 16, 0x7800),  pack_vtx_attr(0, 0, 0xFFFFFFFF),
        pack_vtx_pos(124, 120, 0x2800),pack_vtx_attr(UV, UV, 0xFFFFFFFF),
        pack_vtx_pos(4, 120, 0x2800),  pack_vtx_attr(0, UV, 0xFFFFFFFF)
    };
    drm.gem_write(floor_bo.handle, floor_vbo.data(), floor_vbo.size() * 8);

    std::vector<uint64_t> bvh_nodes = {
        pack_bvh_min(14, 24, 0x1800), pack_bvh_max(1, 2, 114, 110, 0x2C00),
        pack_bvh_min(14, 24, 0x1800), pack_bvh_max(0, 0x80 | 2, 114, 80, 0x2C00),
        pack_bvh_min(14, 56, 0x1800), pack_bvh_max(2, 0x80 | 2, 114, 110, 0x2C00)
    };
    drm.gem_write(bvh_bo.handle, bvh_nodes.data(), bvh_nodes.size() * 8);

    // Intersecting 3D Cyan-Magenta Ribbon Triangle (Z=0x2E00 behind -> Z=0x1600 in front) to verify 0x20000 hardware Z-buffer
    std::vector<uint64_t> pierce = {
        pack_vtx_pos(36, 20, 0x2E00), pack_vtx_attr(0, 0, 0xFFFFD020),
        pack_vtx_pos(92, 108, 0x1600), pack_vtx_attr(0, 0, 0xFFFF20E0),
        pack_vtx_pos(28, 86, 0x2200), pack_vtx_attr(0, 0, 0xFF20F0FF)
    };
    drm.gem_write(pierce_bo.handle, pierce.data(), pierce.size() * 8);

    // 4-Instance Per-Instance Transform & RGB555 Tint Table (uploaded to L1 SRAM 0x08000 / byte 0x40000)
    std::vector<uint64_t> inst_table = {
        pack_inst_desc(  0,   0,      0, 31, 31, 31), // Instance 0: Center Hero Crystal
        pack_inst_desc(-12, -16,  0x400, 31, 20, 12), // Instance 1: Warm Gold Upper-Left
        pack_inst_desc( 14, -14, -0x300, 12, 31, 24), // Instance 2: Emerald Upper-Right
        pack_inst_desc(  6,  14,  0x200, 22, 16, 31)  // Instance 3: Violet Lower-Right
    };
    drm.gem_write(inst_bo.handle, inst_table.data(), inst_table.size() * 8);

    // 2. KMS Page-Flip CRTC to back_fb GEM BO before rendering
    DrmModePageFlip flip{back_fb.handle, 0};
    drm.ioctl(DrmIoctl::MODE_PAGE_FLIP, &flip);

    // 3. Build userspace command ring batch: IGDC DMA -> DDG Tessellation -> 2-Bounce RT -> Shadow RT -> Rasterizer
    std::vector<uint64_t> cmds = {
        pack_cmd_header(CmdOpcode::CMD_IGDC_DECODE, 2, 0, 0), tex_bo.dma_paddr, (0x60000ULL << 32) | (5440 * 8),
        pack_cmd_header(CmdOpcode::CMD_BIND_SHADER, 2, 0, 0), shd_bo.dma_paddr, ir.size(),
        pack_cmd_header(CmdOpcode::CMD_BIND_SHADER, 2, 0, 64), comp_shd_bo.dma_paddr, comp_ir.size(),
        pack_cmd_header(CmdOpcode::CMD_DISPATCH_COMPUTE, 2, 0, 64), 8, 0,
        pack_cmd_header(CmdOpcode::CMD_IGDC_DECODE, 2, 0, 0), mesh_bo.dma_paddr, (0x1000ULL << 32) | (hero.size() * 8),
        pack_cmd_header(CmdOpcode::CMD_BIND_MESH,   2, 0, 0), 0x1000 >> 3, 1,
        pack_cmd_header(CmdOpcode::CMD_DDG_DISPATCH,0, 4, 1), // Subdivide 1 -> 4 displaced tris at L1 0x04000 (word 0x0800)
        pack_cmd_header(CmdOpcode::CMD_IGDC_DECODE, 2, 0, 0), bvh_bo.dma_paddr, (0x80000ULL << 32) | (bvh_nodes.size() * 8),
        pack_cmd_header(CmdOpcode::CMD_BIND_MESH,   2, 0, 0), 0x0800, 4,
        pack_cmd_header(CmdOpcode::CMD_TRACE_RAYS,  2, 0, 0), (uint64_t(H) << 16) | W, 2, // 2-bounce specular reflection
        pack_cmd_header(CmdOpcode::CMD_TRACE_RAYS,  2, 0, 0), (uint64_t(H) << 16) | W, 0, // 3D shadow mask
        pack_cmd_header(CmdOpcode::CMD_IGDC_DECODE, 2, 0, 0), floor_bo.dma_paddr, (0x0000ULL << 32) | (floor_vbo.size() * 8),
        pack_cmd_header(CmdOpcode::CMD_BIND_MESH,   2, 0, 0), 0x0000, 2,
        pack_cmd_header(CmdOpcode::CMD_DRAW_RASTER, 2, 0, 0), 6, 0x10001,
        pack_cmd_header(CmdOpcode::CMD_IGDC_DECODE, 2, 0, 0), bvh_bo.dma_paddr, (0x80000ULL << 32) | (bvh_nodes.size() * 8),
        pack_cmd_header(CmdOpcode::CMD_BIND_MESH,   2, 0, 0), 0x0800, 4,
        pack_cmd_header(CmdOpcode::CMD_IGDC_DECODE, 2, 0, 0), inst_bo.dma_paddr, (0x40000ULL << 32) | (inst_table.size() * 8),
        pack_cmd_header(CmdOpcode::CMD_DRAW_RASTER, 2, 0, 0), 12, 4,
        pack_cmd_header(CmdOpcode::CMD_IGDC_DECODE, 2, 0, 0), pierce_bo.dma_paddr, (0x06000ULL << 32) | (pierce.size() * 8),
        pack_cmd_header(CmdOpcode::CMD_BIND_MESH,   2, 0, 0), 0x0C00, 1,
        pack_cmd_header(CmdOpcode::CMD_DRAW_RASTER, 2, 0, 0), 3, 3
    };

    DrmBwgfSubmit sub{cmds.data(), static_cast<uint32_t>(cmds.size()), 0};
    drm.ioctl(DrmIoctl::BWGF_SUBMIT, &sub);

    DrmBwgfWaitFence wait{sub.out_fence, 64'000'000, false};
    if (drm.ioctl(DrmIoctl::BWGF_WAIT_FENCE, &wait) != 0) {
        std::fprintf(stderr, "TriadDrmDevice: fence %u timed out (RING_HEAD=%u/%zu, IRQ=0x%X, RAYS=%u, CYCLES=%u)\n", sub.out_fence, bus.mmio_rd(0x02C), cmds.size()+1, bus.mmio_rd(0x00C), bus.mmio_rd(0x074), bus.mmio_rd(0x070));
        return 2;
    }

    DrmBwgfGetParam p_id{BwgfParam::GPU_ID}, p_cyc{BwgfParam::PERF_CYCLES}, p_rays{BwgfParam::PERF_RAYS}, p_cores{BwgfParam::ACTIVE_CORES};
    drm.ioctl(DrmIoctl::BWGF_GET_PARAM, &p_id);
    drm.ioctl(DrmIoctl::BWGF_GET_PARAM, &p_cyc);
    drm.ioctl(DrmIoctl::BWGF_GET_PARAM, &p_rays);
    drm.ioctl(DrmIoctl::BWGF_GET_PARAM, &p_cores);

    // Allocate 256-word stereo PCM audio ring GEM BO & submit via DRM_IOCTL_BWGF_AUDIO_SUBMIT
    DrmBwgfGemCreate aud_bo{256 * 8};
    drm.ioctl(DrmIoctl::BWGF_GEM_CREATE, &aud_bo);
    std::vector<uint64_t> pcm_ring(256, 0);
    for (uint32_t i = 0; i < 128; ++i) {
        int16_t l0 = static_cast<int16_t>(16000.0 * std::sin(2.0 * 3.14159265 * (2 * i) / 32.0));
        int16_t r0 = static_cast<int16_t>(16000.0 * std::cos(2.0 * 3.14159265 * (2 * i) / 32.0));
        int16_t l1 = static_cast<int16_t>(16000.0 * std::sin(2.0 * 3.14159265 * (2 * i + 1) / 32.0));
        int16_t r1 = static_cast<int16_t>(16000.0 * std::cos(2.0 * 3.14159265 * (2 * i + 1) / 32.0));
        uint32_t s0 = (uint32_t(uint16_t(r0)) << 16) | uint16_t(l0);
        uint32_t s1 = (uint32_t(uint16_t(r1)) << 16) | uint16_t(l1);
        pcm_ring[i] = (uint64_t(s1) << 32) | s0;
    }
    drm.gem_write(aud_bo.handle, pcm_ring.data(), pcm_ring.size() * 8);
    DrmBwgfAudioSubmit aud_sub{aud_bo.handle, 128, 16};
    drm.ioctl(DrmIoctl::BWGF_AUDIO_SUBMIT, &aud_sub);

    // Enable HDMI/DP TMDS Scanout PHY (GPU_CTRL = 0x5) & stream synchronized A/V DMA packets for 1 full frame
    bus.mmio_wr(0x008, 0x5);
    uint32_t tmds_active_px = 0, vsync_pulses = 0, hdmi_aud_pkts = 0;
    uint16_t last_tmds0 = 0;
    for (uint32_t c = 0; c < 40000; ++c) {
        tick();
        if (rtl.hdmi_de) { tmds_active_px++; last_tmds0 = rtl.hdmi_tmds_ch0; }
        if (rtl.hdmi_aud_pkt_valid) { hdmi_aud_pkts++; }
        if (rtl.hdmi_vsync_irq) { vsync_pulses++; break; }
    }
    bus.mmio_wr(0x008, 0x1);
    uint32_t aud_samples = bus.mmio_rd(0x098);
    uint32_t gpgpu_atomics = bus.mmio_rd(0x078) + 1U; // last core0 old_v + 1 = 64

    std::printf("[TriadOS A/V+Compute DRM/KMS /dev/dri/card0] GPU_ID=0x%08X | Fence=%u | GPGPU_Atomics=%u | Rays=%u | HDMI_DE_Px=%u | VSYNC=%u | AudPkts=%u (Samples=%u) | Cycles=%u\n",
                p_id.value, sub.out_fence, gpgpu_atomics, p_rays.value, tmds_active_px, vsync_pulses, hdmi_aud_pkts, aud_samples, p_cyc.value);

    std::vector<uint32_t> fb;
    drm.read_scanout(fb);
    FILE* fp = fopen("triados_drm_frame.ppm", "wb");
    fprintf(fp, "P6\n%u %u\n255\n", W, H);
    for (uint32_t px : fb) {
        uint8_t rgb[3] = { uint8_t(px & 0xFF), uint8_t((px >> 8) & 0xFF), uint8_t((px >> 16) & 0xFF) };
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
    return 0;
}

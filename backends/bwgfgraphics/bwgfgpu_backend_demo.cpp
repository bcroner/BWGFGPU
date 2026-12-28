#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include "Vbwgfgpu_top.h"
#include "verilated.h"
#include "../../include/BWGFGraphics/BWGFGPUAdapter.hpp"

using namespace bwgf::gpu;

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    Vbwgfgpu_top rtl;
    std::unordered_map<uint64_t, uint64_t> ram;
    auto tick = [&]() {
        rtl.clk = 0; rtl.eval(); rtl.dma_rd_valid = 0;
        if (rtl.dma_rd_req) { rtl.dma_rd_valid = 1; rtl.dma_rd_data = ram[rtl.dma_rd_addr]; }
        if (rtl.fb_wr_req && rtl.fb_wr_ready) ram[rtl.fb_wr_addr] = rtl.fb_wr_data;
        rtl.clk = 1; rtl.eval();
    };
    rtl.rst_n = 0; rtl.fb_wr_ready = 1;
    for (int i = 0; i < 4; ++i) tick();
    rtl.rst_n = 1; tick();

    HardwareBus bus {
        .mmio_write = [&](uint32_t o, uint32_t v) { rtl.mmio_valid=1; rtl.mmio_we=1; rtl.mmio_addr=o&0xFFF; rtl.mmio_wdata=v; tick(); rtl.mmio_valid=0; rtl.mmio_we=0; },
        .mmio_read = [&](uint32_t o) -> uint32_t { rtl.mmio_valid=1; rtl.mmio_we=0; rtl.mmio_addr=o&0xFFF; rtl.eval(); uint32_t v=rtl.mmio_rdata; rtl.mmio_valid=0; return v; },
        .dma_write = [&](uint64_t a, const void* s, size_t n) {
            for (size_t i = 0; i < n; i += 8) { uint64_t w=0; std::memcpy(&w, static_cast<const uint8_t*>(s)+i, std::min<size_t>(8, n-i)); ram[a+i]=w; }
        },
        .dma_read = [&](uint64_t a, void* d, size_t n) {
            if (a >= 0x30000000ULL) { for (size_t i = 0; i < n; i += 4) { uint32_t px = uint32_t(ram[a+i]); std::memcpy(static_cast<uint8_t*>(d)+i, &px, 4); } }
            else { for (size_t i = 0; i < n; i += 8) { uint64_t w=ram[a+i]; std::memcpy(static_cast<uint8_t*>(d)+i, &w, std::min<size_t>(8, n-i)); } }
        },
        .advance_clock = [&](uint32_t n) { for (uint32_t i = 0; i < n; ++i) tick(); }
    };

    constexpr uint16_t W = 128, H = 128;
    BWGFGPUAdapter gpu(bus);
    if (!gpu.initialize(W, H)) return 1;

    // 1. Stream 64x64 RGBA8 procedural checkerboard texture into L1 SRAM word 0x0C000 (byte 0x60000)
    std::vector<uint64_t> tex_words;
    tex_words.reserve(4096);
    for (uint32_t y = 0; y < 64; ++y) {
        for (uint32_t x = 0; x < 64; ++x) {
            bool chk = (((x >> 3) ^ (y >> 3)) & 1) != 0;
            uint8_t r = chk ? uint8_t(30 + x * 3) : uint8_t(220 - y * 2);
            uint8_t g = chk ? uint8_t(200 - y * 2) : uint8_t(60 + x * 2);
            uint8_t b = chk ? uint8_t(245) : uint8_t(140 + ((x + y) >> 1));
            tex_words.push_back((0xFFU << 24) | (uint32_t(b) << 16) | (uint32_t(g) << 8) | r);
        }
    }
    gpu.enqueue_igdc_asset(tex_words, 0x60000);

    // 2. Upload BVH Occluder Node (for the floating RGB triangle) to L1 SRAM word 0x00800 (byte 0x04000)
    auto pack_bvh = [](int16_t minx, int16_t maxx, int16_t miny, int16_t maxy) -> uint64_t {
        return (uint64_t(uint16_t(maxy)) << 48) | (uint64_t(uint16_t(miny)) << 32) |
               (uint64_t(uint16_t(maxx)) << 16) | uint16_t(minx);
    };
    gpu.enqueue_igdc_asset({ pack_bvh(18, 110, 28, 106), 0ULL }, 0x04000);

    // 3. Dispatch Hardware BVH Shadow Ray Pass (max_bounces = 0 -> writes L1 SRAM 0x18000 shadow mask)
    gpu.enqueue_raytrace_pass(0);

    std::ifstream ifs("shaders/textured_tile.bwgsl");
    std::ostringstream ss; ss << ifs.rdbuf();
    if (!gpu.enqueue_bwgsl_shader(ss.str(), 0)) return 2;

    // 4. Pass 1: Perspective-tilted textured floor receiving ray-traced shadows (Z = 0x2800..0x7800)
    constexpr uint16_t UV_MAX = 63 << 8;
    gpu.enqueue_bind_mesh({
        {32, 16, 0x7800, 0,      0,      0xFFFFFFFF}, {96, 16, 0x7800, UV_MAX, 0,      0xFFFFFFFF}, {124, 120, 0x2800, UV_MAX, UV_MAX, 0xFFFFFFFF},
        {32, 16, 0x7800, 0,      0,      0xFFFFFFFF}, {124, 120, 0x2800, UV_MAX, UV_MAX, 0xFFFFFFFF}, {4, 120, 0x2800, 0,      UV_MAX, 0xFFFFFFFF}
    }, 0x0000);
    gpu.enqueue_raster_draw(6, 1);

    // 5. Pass 2: Floating Gouraud-shaded RGB triangle caster (Z = 0x1800 -> 0x2600, above floor)
    gpu.enqueue_bind_mesh({
        {18, 28, 0x1800, 0, 0, 0xFF2020FF}, {110, 64, 0x2600, 0, 0, 0xFF20FF20}, {18, 106, 0x1800, 0, 0, 0xFFFF4020}
    }, 0x1000);
    gpu.enqueue_raster_draw(3, 2);

    // 6. Pass 3: Translucent gold HUD triangle blended with hardware SRC_ALPHA (alpha = 0x80, Z = 0x1000)
    gpu.enqueue_bind_mesh({
        {16, 44, 0x1000, 0, 0, 0x8028DCFF}, {112, 44, 0x1000, 0, 0, 0x8028DCFF}, {64, 96, 0x1000, 0, 0, 0x8028DCFF}
    }, 0x2000);
    gpu.enqueue_raster_draw(3, 3);

    std::vector<uint32_t> fb;
    RenderTelemetry stats = gpu.flush_and_present(fb, 14'000'000);
    std::printf("[BWGFGPU Hybrid BVH Shadows + Perspective UV + Alpha Blend] Fence=%u | Rays=%u | Cycles=%u\n",
                stats.completed_fence, stats.rays_intersected, stats.core_cycles);

    FILE* fp = fopen("engine_bwgfgpu_frame.ppm", "wb");
    fprintf(fp, "P6\n%u %u\n255\n", W, H);
    for (uint32_t px : fb) {
        uint8_t rgb[3] = { uint8_t(px & 0xFF), uint8_t((px >> 8) & 0xFF), uint8_t((px >> 16) & 0xFF) };
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
    return 0;
}

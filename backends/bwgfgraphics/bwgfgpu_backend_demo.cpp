#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include "Vbwgfgpu_top.h"
#include "verilated.h"
#include "bwgfgpu_backend.hpp"

using namespace bwgf::graphics;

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

    triados::gpu::BusOps bus {
        .mmio_wr = [&](uint32_t o, uint32_t v) { rtl.mmio_valid=1; rtl.mmio_we=1; rtl.mmio_addr=o&0xFFF; rtl.mmio_wdata=v; tick(); rtl.mmio_valid=0; rtl.mmio_we=0; },
        .mmio_rd = [&](uint32_t o) -> uint32_t { rtl.mmio_valid=1; rtl.mmio_we=0; rtl.mmio_addr=o&0xFFF; rtl.eval(); uint32_t v=rtl.mmio_rdata; rtl.mmio_valid=0; return v; },
        .dma_write = [&](uint64_t a, const void* s, size_t n) {
            for (size_t i = 0; i < n; i += 8) { uint64_t w=0; std::memcpy(&w, static_cast<const uint8_t*>(s)+i, std::min<size_t>(8, n-i)); ram[a+i]=w; }
        },
        .dma_read = [&](uint64_t a, void* d, size_t n) {
            for (size_t i = 0; i < n; i += 8) { uint64_t w=ram[a+i]; std::memcpy(static_cast<uint8_t*>(d)+i, &w, std::min<size_t>(8, n-i)); }
        },
        .step_cycles = [&](uint32_t n) { for (uint32_t i = 0; i < n; ++i) tick(); }
    };

    RenderBackend active_backend = RenderBackend::BWGFGPU;
    if (active_backend == RenderBackend::BWGFGPU) {
        constexpr uint16_t W = 128, H = 128;
        BwgfGpuRenderBackend gpu(bus);
        if (!gpu.initialize(W, H)) return 1;

        std::ifstream ifs("shaders/ddg_curvature.bwgsl");
        std::ostringstream ss; ss << ifs.rdbuf();

        gpu.upload_bdb_asset({(0x00ULL << 56) | 205887ULL}, 0x00000);
        gpu.dispatch_ddg_pass(1, 0);
        gpu.bind_bwgsl_shader(ss.str(), 0);
        gpu.run_shader_wave(0);
        gpu.draw_raster(3, 1);

        std::vector<uint32_t> framebuffer;
        FrameStats stats = gpu.submit_and_present(framebuffer);
        std::printf("[BWGFGraphics -> BWGFGPU] Fence=%u | Scaled DDG K_0=%.4f rad | Cycles=%u\n",
                    stats.last_fence, stats.shader_out_q16 / 65536.0, stats.total_cycles);

        FILE* fp = fopen("engine_bwgfgpu_frame.ppm", "wb");
        fprintf(fp, "P6\n%u %u\n255\n", W, H);
        for (uint32_t px : framebuffer) {
            uint8_t rgb[3] = { uint8_t(px & 0xFF), uint8_t((px >> 8) & 0xFF), uint8_t((px >> 16) & 0xFF) };
            fwrite(rgb, 1, 3, fp);
        }
        fclose(fp);
    }
    return 0;
}

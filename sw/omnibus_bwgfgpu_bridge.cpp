#include <cstdio>
#include <cstring>
#include <unordered_map>
#include "Vbwgfgpu_top.h"
#include "verilated.h"
#include "../drivers/triados/bwgfgpu_driver.hpp"

using namespace triados::gpu;

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    Vbwgfgpu_top rtl;
    std::unordered_map<uint64_t, uint64_t> omnibus_ram;

    auto tick = [&]() {
        rtl.clk = 0; rtl.eval(); rtl.dma_rd_valid = 0;
        if (rtl.dma_rd_req) { rtl.dma_rd_valid = 1; rtl.dma_rd_data = omnibus_ram[rtl.dma_rd_addr]; }
        if (rtl.fb_wr_req && rtl.fb_wr_ready) omnibus_ram[rtl.fb_wr_addr] = rtl.fb_wr_data;
        rtl.clk = 1; rtl.eval();
    };

    rtl.rst_n = 0; rtl.fb_wr_ready = 1;
    for (int i = 0; i < 4; ++i) tick();
    rtl.rst_n = 1; tick();

    BusOps bus {
        .mmio_wr = [&](uint32_t off, uint32_t val) {
            rtl.mmio_valid = 1; rtl.mmio_we = 1; rtl.mmio_addr = off & 0xFFF; rtl.mmio_wdata = val;
            tick(); rtl.mmio_valid = 0; rtl.mmio_we = 0;
        },
        .mmio_rd = [&](uint32_t off) -> uint32_t {
            rtl.mmio_valid = 1; rtl.mmio_we = 0; rtl.mmio_addr = off & 0xFFF;
            rtl.eval(); uint32_t v = rtl.mmio_rdata; rtl.mmio_valid = 0; return v;
        },
        .dma_write = [&](uint64_t addr, const void* src, size_t bytes) {
            for (size_t i = 0; i < bytes; i += 8) {
                uint64_t w = 0; std::memcpy(&w, static_cast<const uint8_t*>(src) + i, std::min<size_t>(8, bytes - i));
                omnibus_ram[addr + i] = w;
            }
        },
        .dma_read = [&](uint64_t addr, void* dst, size_t bytes) {
            for (size_t i = 0; i < bytes; i += 8) {
                uint64_t w = omnibus_ram[addr + i];
                std::memcpy(static_cast<uint8_t*>(dst) + i, &w, std::min<size_t>(8, bytes - i));
            }
        },
        .step_cycles = [&](uint32_t n) { for (uint32_t i = 0; i < n; ++i) tick(); }
    };

    constexpr uint16_t W = 128, H = 128;
    constexpr uint64_t FB_ADDR = 0x3000'0000ULL;
    BwgfGpuDevice gpu(bus);
    if (!gpu.init(FB_ADDR, W, H)) { std::fprintf(stderr, "BWGFGPU probe failed!\n"); return 1; }

    uint32_t fence = gpu.submit_batch({
        pack_cmd_header(CmdOpcode::CMD_DRAW_RASTER, 2, 0, 0), 3ULL, 1ULL
    });
    bool ok = gpu.wait_fence(fence);
    std::printf("[BriansTriadOS] BWGFGPU Online | Fence %u Done=%d | Cycles=%u\n",
                fence, ok ? 1 : 0, gpu.read_reg(MmioReg::PERF_CYCLES));
    return ok ? 0 : 2;
}

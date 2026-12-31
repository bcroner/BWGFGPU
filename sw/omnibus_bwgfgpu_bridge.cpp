// BriansOmnibus bridge check: drives the GPU through the TriadOS device class over the MMIO/DMA
// bus and verifies the pixels that come back. Exits non-zero on any failure.
#include "../backends/bwgfgraphics/bwgfgpu_backend.hpp"
#include "../tb/sim_harness.hpp"

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    bwgf::sim::GpuSim sim(/*read latency*/ 12, /*write stalls, percent*/ 25);
    bwgf::graphics::BwgfGpuRenderBackend gpu(sim.bus<triados::gpu::BusOps>());
    constexpr uint16_t W = 128, H = 128;
    if (!gpu.initialize(W, H)) { std::fprintf(stderr, "BWGFGPU probe failed\n"); return 1; }

    auto pos  = [](uint64_t x, uint64_t y, uint64_t z) { return z << 32 | y << 16 | x; };
    auto attr = [](uint64_t abgr) { return abgr << 32; };
    gpu.upload_bdb_asset({pos(16, 16, 0x2000), attr(0xFF3040E0), pos(112, 16, 0x2000), attr(0xFF3040E0), pos(16, 112, 0x2000), attr(0xFF3040E0)}, 0);
    gpu.clear(0xFF402010);
    gpu.bind_mesh(0, 1);
    gpu.draw_raster(3);

    std::vector<uint32_t> fb;
    const auto stats = gpu.submit_and_present(fb);
    const bool ok = stats.errors == 0 && fb[30 * W + 30] == 0xFF3040E0 && fb[100 * W + 100] == 0xFF402010;
    std::printf("[BriansTriadOS] BWGFGPU online | fence %u | cycles %u | inside %08X outside %08X | %s\n",
                stats.last_fence, stats.total_cycles, fb[30 * W + 30], fb[100 * W + 100], ok ? "PASS" : "FAIL");
    return ok ? 0 : 2;
}

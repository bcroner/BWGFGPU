#include <cstdio>
#include <cstdint>
#include <vector>
#include <unordered_map>
#include "Vbwgfgpu_top.h"
#include "verilated.h"
#include "../rtl/bwgf_isa.hpp"

using namespace bwgf::hw;

static constexpr uint64_t pack_i32(int32_t lo, int32_t hi) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(hi)) << 32) | static_cast<uint32_t>(lo);
}

int main(int argc, char** argv) {
    Verilated::commandArgs(argc, argv);
    Vbwgfgpu_top top;

    std::unordered_map<uint64_t, uint64_t> host_mem;
    constexpr uint32_t W = 128, H = 128;
    constexpr uint64_t RING_ADDR = 0x1000'0000ULL;
    constexpr uint64_t DDG_ADDR  = 0x2000'0000ULL;
    constexpr uint64_t BVH_ADDR  = 0x2100'0000ULL;
    constexpr uint64_t TRI_ADDR  = 0x2200'0000ULL;
    constexpr uint64_t SHD_ADDR  = 0x2500'0000ULL;
    constexpr uint64_t FB_ADDR   = 0x3000'0000ULL;

    // 1. DDG Half-Edge asset
    host_mem[DDG_ADDR + 0]  = (0x00ULL << 56) | 205887ULL;
    host_mem[DDG_ADDR + 8]  = (0x01ULL << 56) | (3ULL << 48) | 102943ULL;
    host_mem[DDG_ADDR + 16] = (0x00ULL << 56) | 411775ULL;

    // 2. BVH Node 0 (Root Leaf covering [-1.2, 1.2] in Q16.16, 2 triangles starting at index 0)
    host_mem[BVH_ADDR + 0]  = pack_i32(-78643, -78643);
    host_mem[BVH_ADDR + 8]  = pack_i32( 78643,  78643);
    host_mem[BVH_ADDR + 16] = (static_cast<uint64_t>(static_cast<uint32_t>(-65536)) << 32) | (2ULL << 16) | 0ULL;

    // 3. Two 3D Triangles forming a diamond/quad in Q16.16 (0xA000 SRAM word offset = byte 0x50000)
    // Tri 0: (-0.65, -0.55, 0.2), (0.65, -0.55, 0.2), (0.0, 0.70, 0.2)
    host_mem[TRI_ADDR + 0]  = pack_i32(-42598, -36045);
    host_mem[TRI_ADDR + 8]  = pack_i32( 13107,  42598);
    host_mem[TRI_ADDR + 16] = pack_i32(-36045,  13107);
    host_mem[TRI_ADDR + 24] = pack_i32(     0,  45875);
    // Tri 1: (-0.65, 0.55, 0.2), (0.0, -0.70, 0.2), (0.65, 0.55, 0.2)
    host_mem[TRI_ADDR + 48] = pack_i32(-42598,  36045);
    host_mem[TRI_ADDR + 56] = pack_i32( 13107,      0);
    host_mem[TRI_ADDR + 64] = pack_i32(-45875,  13107);
    host_mem[TRI_ADDR + 72] = pack_i32( 42598,  36045);

    // 4. bwgf_ir Shader Program
    std::vector<uint64_t> shader = {
        encode_ir(IrOpcode::IR_MOV, 1, 0, 1, 0),
        encode_ir(IrOpcode::IR_DDG_GAUSS_K, REG_FRAG_OR_PAYLOAD, 1, 0, 0),
        encode_ir(IrOpcode::IR_HALT, 0, 0, 0, 0)
    };
    for (size_t i = 0; i < shader.size(); ++i) host_mem[SHD_ADDR + i * 8] = shader[i];

    // 5. Command Ring Buffer (IGDC decode DDG + BVH + Triangles -> DDG -> Shader -> BVH RayTrace -> Fence)
    std::vector<uint64_t> ring = {
        pack_cmd_header(CmdOpcode::CMD_IGDC_DECODE, 2, 0, 0), DDG_ADDR, (0x00000ULL << 32) | 24ULL,
        pack_cmd_header(CmdOpcode::CMD_IGDC_DECODE, 2, 0, 0), BVH_ADDR, (0x40000ULL << 32) | 24ULL,
        pack_cmd_header(CmdOpcode::CMD_IGDC_DECODE, 2, 0, 0), TRI_ADDR, (0x50000ULL << 32) | 96ULL,
        pack_cmd_header(CmdOpcode::CMD_DDG_DISPATCH, 0, 0, 5),
        pack_cmd_header(CmdOpcode::CMD_BIND_SHADER, 2, 0, 0), SHD_ADDR, shader.size(),
        pack_cmd_header(CmdOpcode::CMD_RUN_SHADER, 0, 0, 0),
        pack_cmd_header(CmdOpcode::CMD_TRACE_RAYS, 2, 0, 0), (static_cast<uint64_t>(H) << 16) | W, 2ULL,
        pack_cmd_header(CmdOpcode::CMD_FENCE, 0, 0, 0xCAFEBABE)
    };
    for (size_t i = 0; i < ring.size(); ++i) host_mem[RING_ADDR + i * 8] = ring[i];

    auto tick = [&]() {
        top.clk = 0; top.eval(); top.dma_rd_valid = 0;
        if (top.dma_rd_req) { top.dma_rd_valid = 1; top.dma_rd_data = host_mem[top.dma_rd_addr]; }
        if (top.fb_wr_req && top.fb_wr_ready) host_mem[top.fb_wr_addr] = top.fb_wr_data;
        top.clk = 1; top.eval();
    };
    auto mmio_write = [&](MmioReg r, uint32_t v) { top.mmio_valid=1; top.mmio_we=1; top.mmio_addr=uint16_t(r); top.mmio_wdata=v; tick(); top.mmio_valid=0; top.mmio_we=0; };
    auto mmio_read  = [&](MmioReg r) -> uint32_t { top.mmio_valid=1; top.mmio_we=0; top.mmio_addr=uint16_t(r); top.eval(); uint32_t v=top.mmio_rdata; top.mmio_valid=0; return v; };

    top.rst_n = 0; top.fb_wr_ready = 1;
    for (int i = 0; i < 4; ++i) tick();
    top.rst_n = 1; tick();

    mmio_write(MmioReg::RING_BASE_LO, uint32_t(RING_ADDR));
    mmio_write(MmioReg::RING_SIZE, 64);
    mmio_write(MmioReg::FB_BASE_LO, uint32_t(FB_ADDR));
    mmio_write(MmioReg::FB_DIMS, (H << 16) | W);
    mmio_write(MmioReg::GPU_CTRL, 0x1);
    mmio_write(MmioReg::RING_TAIL, uint32_t(ring.size()));

    for (int c = 0; c < 600000; ++c) { tick(); if (mmio_read(MmioReg::FENCE_VALUE) == 0xCAFEBABE) break; }

    uint32_t k0 = mmio_read(MmioReg::SHADER_OUT_LO);
    printf("Fence: 0x%08X | Shader DDG K_0: %u (%.4f rad) | BVH Rays: %u | Cycles: %u\n",
           mmio_read(MmioReg::FENCE_VALUE), k0, k0 / 65536.0, mmio_read(MmioReg::PERF_RAYS), mmio_read(MmioReg::PERF_CYCLES));

    FILE* fp = fopen("bwgfgpu_out.ppm", "wb");
    fprintf(fp, "P6\n%u %u\n255\n", W, H);
    for (uint32_t i = 0; i < W * H; ++i) {
        uint32_t rgba = uint32_t(host_mem[FB_ADDR + i * 4]);
        uint8_t rgb[3] = { uint8_t(rgba & 0xFF), uint8_t((rgba >> 8) & 0xFF), uint8_t((rgba >> 16) & 0xFF) };
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
    return 0;
}

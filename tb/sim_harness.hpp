#pragma once
// Shared Verilator harness: the GPU plus a byte-addressed host memory whose read latency and
// write back-pressure can be varied. Every testbench and demo uses this one memory model.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "Vbwgfgpu_top.h"
#include "verilated.h"

namespace bwgf::sim {

class HostMemory {
public:
    void write(uint64_t a, const void* src, size_t n) {
        auto* p = static_cast<const uint8_t*>(src);
        for (size_t i = 0; i < n; ++i) page(a + i)[(a + i) & 0xFFF] = p[i];
    }
    void read(uint64_t a, void* dst, size_t n) {
        auto* p = static_cast<uint8_t*>(dst);
        for (size_t i = 0; i < n; ++i) p[i] = page(a + i)[(a + i) & 0xFFF];
    }
    uint64_t read64(uint64_t a) { uint64_t v; read(a, &v, 8); return v; }
    void write_strobed(uint64_t a, uint64_t d, uint8_t strb) {
        for (int i = 0; i < 8; ++i) if (strb >> i & 1) page(a + i)[(a + i) & 0xFFF] = uint8_t(d >> (8 * i));
    }
private:
    uint8_t* page(uint64_t a) {
        const uint64_t k = a >> 12;
        if (k != last_key_ || !last_) {
            auto& p = pages_[k];
            if (!p) p = std::make_unique<std::array<uint8_t, 4096>>(std::array<uint8_t, 4096>{});
            last_key_ = k; last_ = p->data();
        }
        return last_;
    }
    std::unordered_map<uint64_t, std::unique_ptr<std::array<uint8_t, 4096>>> pages_;
    uint64_t last_key_{~0ULL};
    uint8_t* last_{nullptr};
};

class GpuSim {
public:
    explicit GpuSim(uint32_t read_latency = 0, uint32_t write_stall_pct = 0)
        : latency_(read_latency), stall_pct_(write_stall_pct) {
        top.clk = 0; top.rst_n = 0; top.fb_wr_ready = 1; top.mmio_valid = 0; top.mmio_we = 0; top.dma_rd_valid = 0;
        for (int i = 0; i < 4; ++i) tick();
        top.rst_n = 1; tick();
    }
    void tick() {
        top.clk = 0; top.eval();
        if (top.dma_rd_req) reads_.push_back({cycle + latency_, top.dma_rd_addr});
        max_outstanding = std::max(max_outstanding, reads_.size());
        top.dma_rd_valid = 0;
        if (!reads_.empty() && reads_.front().first <= cycle) {
            top.dma_rd_valid = 1; top.dma_rd_data = mem.read64(reads_.front().second); reads_.pop_front();
        }
        top.fb_wr_ready = !stall_pct_ || (next_random() % 100 >= stall_pct_);
        top.eval();
        if (top.fb_wr_req && top.fb_wr_ready) mem.write_strobed(top.fb_wr_addr, top.fb_wr_data, top.fb_wr_strb);
        top.clk = 1; top.eval();
        ++cycle;
        if (on_cycle) on_cycle();
    }
    void run(uint32_t n) { while (n--) tick(); }
    void mmio_write(uint32_t off, uint32_t v) {
        top.mmio_valid = 1; top.mmio_we = 1; top.mmio_addr = off & 0xFFF; top.mmio_wdata = v; tick(); top.mmio_valid = 0; top.mmio_we = 0;
    }
    uint32_t mmio_read(uint32_t off) {
        top.mmio_valid = 1; top.mmio_we = 0; top.mmio_addr = off & 0xFFF; top.eval();
        const uint32_t v = top.mmio_rdata; top.mmio_valid = 0; return v;
    }
    // Fills either bus struct (triados::gpu::BusOps or bwgf::gpu::HardwareBus: same members, same order)
    template <class Bus> Bus bus() {
        return Bus{[this](uint32_t o, uint32_t v) { mmio_write(o, v); }, [this](uint32_t o) { return mmio_read(o); },
                   [this](uint64_t a, const void* s, size_t n) { mem.write(a, s, n); },
                   [this](uint64_t a, void* d, size_t n) { mem.read(a, d, n); }, [this](uint32_t n) { run(n); }};
    }

    Vbwgfgpu_top top;
    HostMemory mem;
    uint64_t cycle{0};
    size_t max_outstanding{0};
    std::function<void()> on_cycle;   // runs after every rising edge

private:
    uint32_t next_random() { rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5; return rng_; }
    uint32_t latency_, stall_pct_, rng_{0x1234567};
    std::deque<std::pair<uint64_t, uint64_t>> reads_;
};

inline void write_ppm(const std::string& path, const std::vector<uint32_t>& rgba, uint32_t w, uint32_t h) {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return;
    std::fprintf(fp, "P6\n%u %u\n255\n", w, h);
    for (uint32_t px : rgba) { const uint8_t c[3] = {uint8_t(px), uint8_t(px >> 8), uint8_t(px >> 16)}; std::fwrite(c, 1, 3, fp); }
    std::fclose(fp);
}

} // namespace bwgf::sim

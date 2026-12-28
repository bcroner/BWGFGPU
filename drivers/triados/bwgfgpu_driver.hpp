#pragma once
#include <cstdint>
#include <functional>
#include <vector>
#include "../../rtl/bwgf_isa.hpp"

namespace triados::gpu {

using namespace bwgf::hw;

struct BusOps {
    std::function<void(uint32_t offset, uint32_t val)> mmio_wr;
    std::function<uint32_t(uint32_t offset)>           mmio_rd;
    std::function<void(uint64_t paddr, const void* src, size_t bytes)> dma_write;
    std::function<void(uint64_t paddr, void* dst, size_t bytes)>       dma_read;
    std::function<void(uint32_t max_cycles)>                           step_cycles;
};

class BwgfGpuDevice {
public:
    explicit BwgfGpuDevice(BusOps bus, uint64_t ring_paddr = 0x1000'0000ULL, uint32_t ring_words = 128)
        : bus_(std::move(bus)), ring_paddr_(ring_paddr), ring_words_(ring_words), tail_(0), fence_seq_(1) {}

    bool init(uint64_t fb_paddr, uint16_t width, uint16_t height) {
        if (read_reg(MmioReg::GPU_ID) != GPU_ID_EXPECTED) return false;
        fb_paddr_ = fb_paddr; fb_w_ = width; fb_h_ = height;
        write_reg(MmioReg::GPU_CTRL, 0x2); // Soft reset
        write_reg(MmioReg::RING_BASE_LO, static_cast<uint32_t>(ring_paddr_ & 0xFFFF'FFFFULL));
        write_reg(MmioReg::RING_BASE_HI, static_cast<uint32_t>(ring_paddr_ >> 32));
        write_reg(MmioReg::RING_SIZE, ring_words_);
        write_reg(MmioReg::FB_BASE_LO, static_cast<uint32_t>(fb_paddr_ & 0xFFFF'FFFFULL));
        write_reg(MmioReg::FB_BASE_HI, static_cast<uint32_t>(fb_paddr_ >> 32));
        write_reg(MmioReg::FB_DIMS, (static_cast<uint32_t>(height) << 16) | width);
        write_reg(MmioReg::IRQ_MASK, 0x7);
        write_reg(MmioReg::GPU_CTRL, 0x1); // Enable command processor
        return true;
    }

    uint32_t submit_batch(const std::vector<uint64_t>& cmds) {
        const uint32_t fence_id = fence_seq_++;
        std::vector<uint64_t> packet = cmds;
        packet.push_back(pack_cmd_header(CmdOpcode::CMD_FENCE, 0, 0, fence_id));

        for (uint64_t word : packet) {
            uint32_t slot = tail_ & (ring_words_ - 1);
            bus_.dma_write(ring_paddr_ + static_cast<uint64_t>(slot) * 8ULL, &word, sizeof(word));
            tail_++;
        }
        write_reg(MmioReg::RING_TAIL, tail_);
        return fence_id;
    }

    bool wait_fence(uint32_t fence_id, uint32_t timeout_cycles = 1'000'000) {
        for (uint32_t c = 0; c < timeout_cycles; c += 64) {
            if (bus_.step_cycles) bus_.step_cycles(64);
            if (read_reg(MmioReg::FENCE_VALUE) >= fence_id) return true;
        }
        return read_reg(MmioReg::FENCE_VALUE) >= fence_id;
    }

    uint32_t read_reg(MmioReg r) const { return bus_.mmio_rd(static_cast<uint32_t>(r)); }
    void     write_reg(MmioReg r, uint32_t v) { bus_.mmio_wr(static_cast<uint32_t>(r), v); }

private:
    BusOps   bus_;
    uint64_t ring_paddr_, fb_paddr_{0};
    uint32_t ring_words_, tail_, fence_seq_;
    uint16_t fb_w_{0}, fb_h_{0};
};

} // namespace triados::gpu

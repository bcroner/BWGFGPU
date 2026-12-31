#pragma once
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <utility>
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
        : bus_(std::move(bus)), ring_paddr_(ring_paddr), ring_words_(ring_words), tail_(0), fence_seq_(1) {
        if (ring_words < 4 || (ring_words & (ring_words - 1)) != 0) throw std::invalid_argument("ring size must be a power of two, at least 4");
    }

    bool init(uint64_t fb_paddr, uint16_t width, uint16_t height) {
        if (read_reg(MmioReg::GPU_ID) != GPU_ID_EXPECTED) return false;
        tail_ = 0; fence_seq_ = 1;
        write_reg(MmioReg::GPU_CTRL, 0x2); // Soft reset: empties the ring and clears the fence
        write_reg(MmioReg::RING_BASE_LO, static_cast<uint32_t>(ring_paddr_ & 0xFFFF'FFFFULL));
        write_reg(MmioReg::RING_BASE_HI, static_cast<uint32_t>(ring_paddr_ >> 32));
        write_reg(MmioReg::RING_SIZE, ring_words_);
        write_reg(MmioReg::FB_BASE_LO, static_cast<uint32_t>(fb_paddr & 0xFFFF'FFFFULL));
        write_reg(MmioReg::FB_BASE_HI, static_cast<uint32_t>(fb_paddr >> 32));
        write_reg(MmioReg::FB_DIMS, (static_cast<uint32_t>(height) << 16) | width);
        write_reg(MmioReg::IRQ_STATUS, 0xFFFF'FFFFU);
        write_reg(MmioReg::IRQ_MASK, IRQ_FENCE | IRQ_ERRORS);
        write_reg(MmioReg::GPU_CTRL, 0x1); // Enable command processor
        return true;
    }

    // Queues commands plus a fence and returns the fence id, or 0 if the ring stayed full for
    // timeout_cycles. Batches longer than the ring are fed in as space frees up.
    uint32_t submit_batch(const std::vector<uint64_t>& cmds, uint32_t timeout_cycles = 10'000'000) {
        const uint32_t fence_id = fence_seq_;
        uint32_t waited = 0;
        auto put = [&](uint64_t word) {
            while (tail_ - read_reg(MmioReg::RING_HEAD) >= ring_words_) {
                write_reg(MmioReg::RING_TAIL, tail_);
                if (waited >= timeout_cycles) return false;
                if (bus_.step_cycles) bus_.step_cycles(64);
                waited += 64;
            }
            bus_.dma_write(ring_paddr_ + static_cast<uint64_t>(tail_ & (ring_words_ - 1)) * 8ULL, &word, sizeof(word));
            ++tail_;
            return true;
        };
        for (uint64_t word : cmds) if (!put(word)) return 0;
        if (!put(pack_cmd_header(CmdOpcode::CMD_FENCE, 0, 0, fence_id))) return 0;
        write_reg(MmioReg::RING_TAIL, tail_);
        if (++fence_seq_ == 0) fence_seq_ = 1;
        return fence_id;
    }

    bool fence_done(uint32_t fence_id) const { return static_cast<int32_t>(read_reg(MmioReg::FENCE_VALUE) - fence_id) >= 0; }

    bool wait_fence(uint32_t fence_id, uint32_t timeout_cycles = 10'000'000) {
        for (uint32_t c = 0; c < timeout_cycles && !fence_done(fence_id); c += 64)
            if (bus_.step_cycles) bus_.step_cycles(64);
        return fence_done(fence_id);
    }

    // Error bits (IRQ_ERRORS) raised since the last call
    uint32_t take_errors() {
        const uint32_t e = read_reg(MmioReg::IRQ_STATUS) & IRQ_ERRORS;
        if (e) write_reg(MmioReg::IRQ_STATUS, e);
        return e;
    }

    uint32_t read_reg(MmioReg r) const { return bus_.mmio_rd(static_cast<uint32_t>(r)); }
    void     write_reg(MmioReg r, uint32_t v) { bus_.mmio_wr(static_cast<uint32_t>(r), v); }

private:
    BusOps   bus_;
    uint64_t ring_paddr_;
    uint32_t ring_words_, tail_, fence_seq_;
};

} // namespace triados::gpu

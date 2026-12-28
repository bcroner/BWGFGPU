#pragma once
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>
#include "bwgfgpu_driver.hpp"

namespace triados::drm {

using namespace bwgf::hw;
using triados::gpu::BusOps;
using triados::gpu::BwgfGpuDevice;

// TriadOS DRM/KMS UAPI IOCTL Numbers (matching dts/bwgfgpu.dtsi reserved-memory 0x1000_0000)
enum class DrmIoctl : uint32_t {
    BWGF_GET_PARAM      = 0x40106401U,
    BWGF_GEM_CREATE     = 0xC0186402U,
    BWGF_SUBMIT         = 0xC0206403U,
    BWGF_WAIT_FENCE     = 0xC0106404U,
    MODE_SET_CRTC       = 0x40186405U,
    MODE_PAGE_FLIP      = 0x40106406U,
    BWGF_AUDIO_SUBMIT   = 0xC0186407U
};

enum class BwgfParam : uint32_t {
    GPU_ID = 1, PERF_CYCLES = 2, PERF_RAYS = 3, ACTIVE_CORES = 4
};

struct DrmBwgfGetParam {
    BwgfParam param;
    uint32_t  value{0};
};

struct DrmBwgfGemCreate {
    uint64_t size_bytes{0};
    uint32_t handle{0};
    uint64_t dma_paddr{0};
};

struct DrmBwgfSubmit {
    const uint64_t* cmd_words{nullptr};
    uint32_t        word_count{0};
    uint32_t        out_fence{0};
};

struct DrmBwgfWaitFence {
    uint32_t fence_id{0};
    uint32_t timeout_cycles{10'000'000};
    bool     signaled{false};
};

struct DrmModeCrtc {
    uint32_t fb_gem_handle{0};
    uint16_t width{0};
    uint16_t height{0};
};

struct DrmModePageFlip {
    uint32_t fb_gem_handle{0};
    uint32_t flags{0};
};

struct DrmBwgfAudioSubmit {
    uint32_t pcm_gem_handle{0};
    uint32_t word_count{0};
    uint8_t  clk_div{12};
};

struct GemBufferObject {
    uint32_t handle{0};
    uint64_t paddr{0};
    uint64_t size_bytes{0};
};

class TriadDrmDevice {
public:
    explicit TriadDrmDevice(BusOps bus, uint64_t pool_base = 0x1000'0000ULL, uint32_t ring_words = 512)
        : bus_(bus), hw_(bus, pool_base, ring_words),
          dma_cursor_(pool_base + static_cast<uint64_t>(ring_words) * 8ULL) {}

    bool probe_and_bind(uint16_t width, uint16_t height) {
        DrmBwgfGemCreate fb_bo{};
        fb_bo.size_bytes = static_cast<uint64_t>(width) * height * 4ULL;
        if (ioctl(DrmIoctl::BWGF_GEM_CREATE, &fb_bo) != 0) return false;
        scanout_handle_ = fb_bo.handle;
        width_ = width;
        height_ = height;
        return hw_.init(fb_bo.dma_paddr, width, height);
    }

    int ioctl(DrmIoctl req, void* arg) {
        if (!arg) return -1;
        switch (req) {
            case DrmIoctl::BWGF_GET_PARAM: {
                auto* p = static_cast<DrmBwgfGetParam*>(arg);
                switch (p->param) {
                    case BwgfParam::GPU_ID:       p->value = hw_.read_reg(MmioReg::GPU_ID); break;
                    case BwgfParam::PERF_CYCLES:  p->value = hw_.read_reg(MmioReg::PERF_CYCLES); break;
                    case BwgfParam::PERF_RAYS:    p->value = hw_.read_reg(MmioReg::PERF_RAYS); break;
                    case BwgfParam::ACTIVE_CORES: p->value = bus_.mmio_rd(0x07C); break;
                    default: return -2;
                }
                return 0;
            }
            case DrmIoctl::BWGF_GEM_CREATE: {
                auto* g = static_cast<DrmBwgfGemCreate*>(arg);
                uint64_t aligned = (g->size_bytes + 63ULL) & ~63ULL;
                if (aligned == 0) aligned = 64ULL;
                uint32_t h = next_handle_++;
                GemBufferObject bo{h, dma_cursor_, aligned};
                bos_[h] = bo;
                dma_cursor_ += aligned;
                g->handle = h;
                g->dma_paddr = bo.paddr;
                return 0;
            }
            case DrmIoctl::BWGF_SUBMIT: {
                auto* s = static_cast<DrmBwgfSubmit*>(arg);
                if (!s->cmd_words || s->word_count == 0) return -3;
                std::vector<uint64_t> batch(s->cmd_words, s->cmd_words + s->word_count);
                s->out_fence = hw_.submit_batch(batch);
                return 0;
            }
            case DrmIoctl::BWGF_WAIT_FENCE: {
                auto* w = static_cast<DrmBwgfWaitFence*>(arg);
                w->signaled = hw_.wait_fence(w->fence_id, w->timeout_cycles);
                if (w->signaled) hw_.write_reg(MmioReg::IRQ_STATUS, 0x1);
                return w->signaled ? 0 : -4;
            }
            case DrmIoctl::MODE_SET_CRTC: {
                auto* c = static_cast<DrmModeCrtc*>(arg);
                auto it = bos_.find(c->fb_gem_handle);
                if (it == bos_.end()) return -5;
                scanout_handle_ = c->fb_gem_handle;
                width_ = c->width;
                height_ = c->height;
                hw_.write_reg(MmioReg::FB_BASE_LO, static_cast<uint32_t>(it->second.paddr & 0xFFFF'FFFFULL));
                hw_.write_reg(MmioReg::FB_BASE_HI, static_cast<uint32_t>(it->second.paddr >> 32));
                hw_.write_reg(MmioReg::FB_DIMS, (static_cast<uint32_t>(height_) << 16) | width_);
                return 0;
            }
            case DrmIoctl::MODE_PAGE_FLIP: {
                auto* f = static_cast<DrmModePageFlip*>(arg);
                auto it = bos_.find(f->fb_gem_handle);
                if (it == bos_.end()) return -5;
                scanout_handle_ = f->fb_gem_handle;
                hw_.write_reg(MmioReg::FB_BASE_LO, static_cast<uint32_t>(it->second.paddr & 0xFFFF'FFFFULL));
                hw_.write_reg(MmioReg::FB_BASE_HI, static_cast<uint32_t>(it->second.paddr >> 32));
                return 0;
            }
            case DrmIoctl::BWGF_AUDIO_SUBMIT: {
                auto* a = static_cast<DrmBwgfAudioSubmit*>(arg);
                auto it = bos_.find(a->pcm_gem_handle);
                if (it == bos_.end() || a->word_count == 0) return -6;
                hw_.write_reg(MmioReg::AUD_CTRL, 0x2); // Soft reset audio ring
                hw_.write_reg(MmioReg::AUD_RING_BASE_LO, static_cast<uint32_t>(it->second.paddr & 0xFFFF'FFFFULL));
                hw_.write_reg(MmioReg::AUD_RING_BASE_HI, static_cast<uint32_t>(it->second.paddr >> 32));
                hw_.write_reg(MmioReg::AUD_RING_SIZE, 256);
                hw_.write_reg(MmioReg::AUD_RING_TAIL, a->word_count);
                hw_.write_reg(MmioReg::AUD_CTRL, (static_cast<uint32_t>(a->clk_div) << 8) | 0x1U);
                return 0;
            }
            default:
                return -1;
        }
    }

    bool gem_write(uint32_t handle, const void* src, size_t bytes, uint64_t offset = 0) {
        auto it = bos_.find(handle);
        if (it == bos_.end() || offset + bytes > it->second.size_bytes) return false;
        bus_.dma_write(it->second.paddr + offset, src, bytes);
        return true;
    }

    bool read_scanout(std::vector<uint32_t>& out_rgba) const {
        auto it = bos_.find(scanout_handle_);
        if (it == bos_.end()) return false;
        out_rgba.resize(static_cast<size_t>(width_) * height_);
        bus_.dma_read(it->second.paddr, out_rgba.data(), out_rgba.size() * 4ULL);
        return true;
    }

    uint32_t primary_fb_handle() const { return scanout_handle_; }

private:
    BusOps                                        bus_;
    BwgfGpuDevice                                 hw_;
    uint64_t                                      dma_cursor_;
    uint32_t                                      next_handle_{1};
    uint32_t                                      scanout_handle_{0};
    uint16_t                                      width_{0}, height_{0};
    std::unordered_map<uint32_t, GemBufferObject> bos_;
};

} // namespace triados::drm

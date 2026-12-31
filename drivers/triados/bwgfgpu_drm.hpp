#pragma once
#include <algorithm>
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
    BWGF_AUDIO_SUBMIT   = 0xC0186407U,
    BWGF_GEM_CLOSE      = 0x40046408U
};

enum class BwgfParam : uint32_t {
    GPU_ID = 1, PERF_CYCLES = 2, PERF_RAYS = 3, ACTIVE_CORES = 4, FRAME_COUNT = 5, DDG_OUT_TRIS = 6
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
    uint8_t  clk_div{12};   // clocks per I2S BCLK half-period; a stereo frame is 64 * clk_div clocks
};

struct GemBufferObject {
    uint32_t handle{0};
    uint64_t paddr{0};
    uint64_t size_bytes{0};
};

// Negative return codes of TriadDrmDevice::ioctl
enum DrmError : int { DRM_OK = 0, DRM_EINVAL = -1, DRM_ENOPARAM = -2, DRM_EBADBATCH = -3, DRM_ETIMEDOUT = -4, DRM_ENOBUF = -5, DRM_EBADAUDIO = -6, DRM_ENOMEM = -7, DRM_EFAULT = -8, DRM_EBUSY = -9 };

class TriadDrmDevice {
public:
    explicit TriadDrmDevice(BusOps bus, uint64_t pool_base = 0x1000'0000ULL, uint32_t ring_words = 512,
                            uint64_t pool_bytes = 0x2400'0000ULL)   // the reserved-memory node in dts/bwgfgpu.dtsi
        : bus_(bus), hw_(bus, pool_base, ring_words),
          free_{{pool_base + static_cast<uint64_t>(ring_words) * 8ULL, pool_bytes - static_cast<uint64_t>(ring_words) * 8ULL}} {}

    bool probe_and_bind(uint16_t width, uint16_t height) {
        DrmBwgfGemCreate fb_bo{};
        fb_bo.size_bytes = static_cast<uint64_t>(width) * height * 4ULL;
        if (ioctl(DrmIoctl::BWGF_GEM_CREATE, &fb_bo) != 0) return false;
        scanout_handle_ = fb_bo.handle;
        width_ = width;
        height_ = height;
        if (!hw_.init(fb_bo.dma_paddr, width, height)) return false;
        DrmModeCrtc crtc{fb_bo.handle, width, height};
        return ioctl(DrmIoctl::MODE_SET_CRTC, &crtc) == DRM_OK;
    }

    int ioctl(DrmIoctl req, void* arg) {
        if (!arg) return DRM_EINVAL;
        switch (req) {
            case DrmIoctl::BWGF_GET_PARAM: {
                auto* p = static_cast<DrmBwgfGetParam*>(arg);
                switch (p->param) {
                    case BwgfParam::GPU_ID:       p->value = hw_.read_reg(MmioReg::GPU_ID); break;
                    case BwgfParam::PERF_CYCLES:  p->value = hw_.read_reg(MmioReg::PERF_CYCLES); break;
                    case BwgfParam::PERF_RAYS:    p->value = hw_.read_reg(MmioReg::PERF_RAYS); break;
                    case BwgfParam::ACTIVE_CORES: p->value = hw_.read_reg(MmioReg::ACTIVE_CORES); break;
                    case BwgfParam::FRAME_COUNT:  p->value = hw_.read_reg(MmioReg::FRAME_COUNT); break;
                    case BwgfParam::DDG_OUT_TRIS: p->value = hw_.read_reg(MmioReg::DDG_OUT_TRIS); break;
                    default: return DRM_ENOPARAM;
                }
                return DRM_OK;
            }
            case DrmIoctl::BWGF_GEM_CREATE: {
                auto* g = static_cast<DrmBwgfGemCreate*>(arg);
                const uint64_t aligned = std::max<uint64_t>((g->size_bytes + 63ULL) & ~63ULL, 64ULL);
                if (aligned < g->size_bytes) return DRM_ENOMEM;
                auto slot = std::find_if(free_.begin(), free_.end(), [&](const Range& r) { return r.bytes >= aligned; });
                if (slot == free_.end()) return DRM_ENOMEM;
                const uint32_t h = next_handle_++;
                bos_[h] = GemBufferObject{h, slot->base, aligned};
                g->handle = h;
                g->dma_paddr = slot->base;
                slot->base += aligned; slot->bytes -= aligned;
                if (slot->bytes == 0) free_.erase(slot);
                return DRM_OK;
            }
            case DrmIoctl::BWGF_GEM_CLOSE: {      // the caller must have waited for work that uses the buffer
                auto it = bos_.find(*static_cast<uint32_t*>(arg));
                if (it == bos_.end()) return DRM_ENOBUF;
                if (it->first == scanout_handle_ || it->first == audio_handle_) return DRM_EBUSY;
                auto pos = std::lower_bound(free_.begin(), free_.end(), it->second.paddr, [](const Range& r, uint64_t a) { return r.base < a; });
                pos = free_.insert(pos, Range{it->second.paddr, it->second.size_bytes});
                if (auto nxt = pos + 1; nxt != free_.end() && pos->base + pos->bytes == nxt->base) { pos->bytes += nxt->bytes; free_.erase(nxt); }
                if (pos != free_.begin()) if (auto prv = pos - 1; prv->base + prv->bytes == pos->base) { prv->bytes += pos->bytes; free_.erase(pos); }
                bos_.erase(it);
                return DRM_OK;
            }
            case DrmIoctl::BWGF_SUBMIT: {
                auto* s = static_cast<DrmBwgfSubmit*>(arg);
                if (!s->cmd_words || s->word_count == 0) return DRM_EBADBATCH;
                std::vector<uint64_t> batch(s->cmd_words, s->cmd_words + s->word_count);
                s->out_fence = hw_.submit_batch(batch);
                return s->out_fence ? DRM_OK : DRM_ETIMEDOUT;
            }
            case DrmIoctl::BWGF_WAIT_FENCE: {
                auto* w = static_cast<DrmBwgfWaitFence*>(arg);
                w->signaled = hw_.wait_fence(w->fence_id, w->timeout_cycles);
                if (!w->signaled) return DRM_ETIMEDOUT;
                hw_.write_reg(MmioReg::IRQ_STATUS, IRQ_FENCE);
                last_errors_ = hw_.take_errors();
                return last_errors_ ? DRM_EFAULT : DRM_OK;   // finished, but a command in it was rejected or faulted
            }
            // SET_CRTC and PAGE_FLIP choose what the display reads. The render target is separate:
            // bind it in the command stream with CMD_BIND_TARGET.
            case DrmIoctl::MODE_SET_CRTC: {
                auto* c = static_cast<DrmModeCrtc*>(arg);
                auto it = bos_.find(c->fb_gem_handle);
                if (it == bos_.end()) return DRM_ENOBUF;
                if (c->width == 0 || c->height == 0 || uint64_t(c->width) * c->height * 4ULL > it->second.size_bytes) return DRM_EINVAL;
                width_ = c->width; height_ = c->height;
                hw_.write_reg(MmioReg::SCAN_DIMS, (static_cast<uint32_t>(height_) << 16) | width_);
                set_scanout(it->second);
                return DRM_OK;
            }
            case DrmIoctl::MODE_PAGE_FLIP: {      // takes effect at the next vertical blank
                auto* f = static_cast<DrmModePageFlip*>(arg);
                auto it = bos_.find(f->fb_gem_handle);
                if (it == bos_.end()) return DRM_ENOBUF;
                if (uint64_t(width_) * height_ * 4ULL > it->second.size_bytes) return DRM_EINVAL;
                set_scanout(it->second);
                return DRM_OK;
            }
            case DrmIoctl::BWGF_AUDIO_SUBMIT: {   // word_count 64-bit words, two stereo frames each
                auto* a = static_cast<DrmBwgfAudioSubmit*>(arg);
                auto it = bos_.find(a->pcm_gem_handle);
                if (it == bos_.end() || a->word_count == 0 || uint64_t(a->word_count) * 8ULL > it->second.size_bytes) return DRM_EBADAUDIO;
                uint32_t ring = 1;
                while (ring < a->word_count) ring <<= 1;
                hw_.write_reg(MmioReg::AUD_CTRL, 0x2);
                hw_.write_reg(MmioReg::AUD_RING_BASE_LO, static_cast<uint32_t>(it->second.paddr & 0xFFFF'FFFFULL));
                hw_.write_reg(MmioReg::AUD_RING_BASE_HI, static_cast<uint32_t>(it->second.paddr >> 32));
                hw_.write_reg(MmioReg::AUD_RING_SIZE, ring);
                hw_.write_reg(MmioReg::AUD_RING_TAIL, a->word_count);
                hw_.write_reg(MmioReg::AUD_CTRL, (static_cast<uint32_t>(a->clk_div) << 8) | 0x1U);
                audio_handle_ = a->pcm_gem_handle;
                return DRM_OK;
            }
            default:
                return DRM_EINVAL;
        }
    }

    bool gem_write(uint32_t handle, const void* src, size_t bytes, uint64_t offset = 0) {
        auto it = bos_.find(handle);
        if (it == bos_.end() || offset > it->second.size_bytes || bytes > it->second.size_bytes - offset) return false;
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
    uint32_t last_errors() const { return last_errors_; }     // IRQ_ERRORS bits behind the last DRM_EFAULT

private:
    struct Range { uint64_t base, bytes; };
    void set_scanout(const GemBufferObject& bo) {
        scanout_handle_ = bo.handle;
        hw_.write_reg(MmioReg::SCAN_BASE_LO, static_cast<uint32_t>(bo.paddr & 0xFFFF'FFFFULL));
        hw_.write_reg(MmioReg::SCAN_BASE_HI, static_cast<uint32_t>(bo.paddr >> 32));
    }

    BusOps                                        bus_;
    BwgfGpuDevice                                 hw_;
    std::vector<Range>                            free_;      // sorted by address, never adjacent
    uint32_t                                      next_handle_{1};
    uint32_t                                      scanout_handle_{0}, audio_handle_{0}, last_errors_{0};
    uint16_t                                      width_{0}, height_{0};
    std::unordered_map<uint32_t, GemBufferObject> bos_;
};

} // namespace triados::drm

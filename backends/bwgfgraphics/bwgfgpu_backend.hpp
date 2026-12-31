#pragma once
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>
#include "../../drivers/triados/bwgfgpu_driver.hpp"
#include "../../tools/bwgsl_asm.hpp"

namespace bwgf::graphics {

enum class RenderBackend : uint8_t {
    OpenGL  = 0,
    BWGFGPU = 1
};

struct FrameStats {
    uint32_t last_fence{0};
    uint32_t total_cycles{0};
    uint32_t rays_traced{0};
    uint32_t shader_out_q16{0};
    uint32_t errors{0};            // hw::IRQ_ERRORS bits
};

class BwgfGpuRenderBackend {
public:
    explicit BwgfGpuRenderBackend(triados::gpu::BusOps bus,
                                  uint64_t fb_paddr    = 0x3000'0000ULL,
                                  uint64_t asset_paddr = 0x2000'0000ULL,
                                  uint64_t shd_paddr   = 0x2500'0000ULL)
        : bus_(bus), dev_(std::move(bus)), fb_paddr_(fb_paddr),
          asset_paddr_(asset_paddr), asset_cursor_(asset_paddr), shd_paddr_(shd_paddr), shd_cursor_(shd_paddr) {}

    bool initialize(uint16_t width, uint16_t height) {
        width_ = width; height_ = height;
        return dev_.init(fb_paddr_, width, height);
    }

    uint64_t upload_bdb_asset(const std::vector<uint64_t>& igdc_words, uint32_t dst_sram_byte_offset) {
        const uint64_t dma_src = asset_cursor_;
        const size_t bytes = igdc_words.size() * sizeof(uint64_t);
        bus_.dma_write(dma_src, igdc_words.data(), bytes);
        asset_cursor_ += (bytes + 63ULL) & ~63ULL;

        cmd_queue_.push_back(hw::pack_cmd_header(hw::CmdOpcode::CMD_IGDC_DECODE, 2, 0, 0));
        cmd_queue_.push_back(dma_src);
        cmd_queue_.push_back((static_cast<uint64_t>(dst_sram_byte_offset) << 32) | static_cast<uint32_t>(bytes));
        return dma_src;
    }

    bool bind_bwgsl_shader(const std::string& bwgsl_source, uint16_t icache_slot = 0) {
        auto ir = asm_ir::assemble_bwgsl(bwgsl_source);
        if (ir.empty()) return false;
        bus_.dma_write(shd_cursor_, ir.data(), ir.size() * sizeof(uint64_t));
        auto pkt = asm_ir::build_bind_shader_packet(shd_cursor_, static_cast<uint32_t>(ir.size()), icache_slot);
        shd_cursor_ += (ir.size() * sizeof(uint64_t) + 63ULL) & ~63ULL;
        cmd_queue_.insert(cmd_queue_.end(), pkt.begin(), pkt.end());
        return true;
    }

    void run_shader_wave(uint16_t entry_pc = 0) {
        cmd_queue_.push_back(hw::pack_cmd_header(hw::CmdOpcode::CMD_RUN_SHADER, 0, 1, entry_pc));
    }

    // Curvature of a half-edge mesh already in L1 (see gpu::build_halfedge_mesh); arguments are SRAM word addresses
    void dispatch_curvature(uint32_t vertex_count, uint32_t vertex_table, uint32_t halfedge_table, uint16_t mode = hw::DDG_GAUSS_MEAN) {
        cmd_queue_.push_back(hw::pack_cmd_header(hw::CmdOpcode::CMD_DDG_DISPATCH, 2, mode, vertex_count));
        cmd_queue_.push_back(vertex_table);
        cmd_queue_.push_back(halfedge_table);
    }

    void bind_mesh(uint32_t sram_word, uint32_t triangle_count) {
        cmd_queue_.push_back(hw::pack_cmd_header(hw::CmdOpcode::CMD_BIND_MESH, 2, 0, 0));
        cmd_queue_.push_back(sram_word);
        cmd_queue_.push_back(triangle_count);
    }

    void clear(uint32_t abgr, uint16_t mask = hw::CLEAR_DEPTH | hw::CLEAR_COLOR | hw::CLEAR_LIGHTING) {
        cmd_queue_.push_back(hw::pack_cmd_header(hw::CmdOpcode::CMD_CLEAR, 0, mask, abgr));
    }

    void draw_raster(uint32_t vertex_count, uint32_t instance_count = 1) {
        cmd_queue_.push_back(hw::pack_cmd_header(hw::CmdOpcode::CMD_DRAW_RASTER, 2, 0, 0));
        cmd_queue_.push_back(vertex_count);
        cmd_queue_.push_back(instance_count);
    }

    void trace_rays(uint32_t max_bounces = 2) {
        cmd_queue_.push_back(hw::pack_cmd_header(hw::CmdOpcode::CMD_TRACE_RAYS, 2, 0, 0));
        cmd_queue_.push_back((static_cast<uint64_t>(height_) << 16) | width_);
        cmd_queue_.push_back(max_bounces);
    }

    FrameStats submit_and_present(std::vector<uint32_t>& out_rgba8) {
        uint32_t fence = dev_.submit_batch(cmd_queue_);
        cmd_queue_.clear();
        if (fence == 0 || !dev_.wait_fence(fence)) throw std::runtime_error("BWGFGPU did not finish the frame");
        asset_cursor_ = asset_paddr_;
        shd_cursor_ = shd_paddr_;

        out_rgba8.resize(static_cast<size_t>(width_) * height_);
        bus_.dma_read(fb_paddr_, out_rgba8.data(), out_rgba8.size() * sizeof(uint32_t));

        return FrameStats{
            .last_fence     = fence,
            .total_cycles   = dev_.read_reg(hw::MmioReg::PERF_CYCLES),
            .rays_traced    = dev_.read_reg(hw::MmioReg::PERF_RAYS),
            .shader_out_q16 = dev_.read_reg(hw::MmioReg::SHADER_OUT_LO),
            .errors         = dev_.take_errors()
        };
    }

private:
    triados::gpu::BusOps        bus_;
    triados::gpu::BwgfGpuDevice dev_;
    uint64_t                    fb_paddr_, asset_paddr_, asset_cursor_, shd_paddr_, shd_cursor_;
    uint16_t                    width_{0}, height_{0};
    std::vector<uint64_t>       cmd_queue_;
};

} // namespace bwgf::graphics

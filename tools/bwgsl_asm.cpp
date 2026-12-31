#include <cstdio>
#include <fstream>
#include <sstream>
#include "bwgsl_asm.hpp"

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s <input.bwgsl> [output.bwgir]\n", argv[0]);
        return 1;
    }
    std::ifstream ifs(argv[1]);
    if (!ifs) { std::fprintf(stderr, "Cannot open %s\n", argv[1]); return 1; }
    std::ostringstream buf; buf << ifs.rdbuf();

    std::vector<uint64_t> code;
    try { code = bwgf::asm_ir::assemble_bwgsl(buf.str()); }
    catch (const std::exception& e) { std::fprintf(stderr, "%s: %s\n", argv[1], e.what()); return 1; }
    auto pkt  = bwgf::asm_ir::build_bind_shader_packet(0x2500'0000ULL, static_cast<uint32_t>(code.size()), 0);

    std::printf("Assembled %zu bwgf_ir instructions from %s:\n", code.size(), argv[1]);
    for (size_t i = 0; i < code.size(); ++i)
        std::printf("  [%02zu] 0x%016llX\n", i, static_cast<unsigned long long>(code[i]));

    std::printf("BwgfGpuDevice::submit_batch CMD_BIND_SHADER packet:\n");
    for (size_t i = 0; i < pkt.size(); ++i)
        std::printf("  pkt[%zu] = 0x%016llXULL;\n", i, static_cast<unsigned long long>(pkt[i]));

    if (argc >= 3) {
        std::ofstream ofs(argv[2], std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(code.data()), static_cast<std::streamsize>(code.size() * 8));
        if (!ofs) { std::fprintf(stderr, "Cannot write %s\n", argv[2]); return 1; }
        std::printf("Wrote %zu bytes to %s\n", code.size() * 8, argv[2]);
    }
    return 0;
}

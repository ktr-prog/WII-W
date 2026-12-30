// Translate shader pairs the harness dumped (/tmp/simdump/shaders) to GLSL with the runtime's
// translator, to read what each one computes.  usage: shaderdump <dir> <vs hash> <ps hash>
#include "../../runtime/gx2_shader.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
static std::vector<uint8_t> load(const std::string &p) {
    std::vector<uint8_t> v; FILE *f = fopen(p.c_str(), "rb"); if (!f) return v;
    fseek(f, 0, SEEK_END); v.resize(ftell(f)); fseek(f, 0, SEEK_SET); fread(v.data(), 1, v.size(), f); fclose(f); return v;
}
static std::vector<uint32_t> words(const std::vector<uint8_t> &b) {
    std::vector<uint32_t> w(b.size() / 4);
    for (size_t i = 0; i < w.size(); i++) w[i] = uint32_t(b[4*i]) << 24 | uint32_t(b[4*i+1]) << 16 | uint32_t(b[4*i+2]) << 8 | b[4*i+3];
    return w;
}
int main(int argc, char **argv) {
    std::string d = argv[1];
    auto vsS = words(load(d + "/vs_" + argv[2] + ".struct")), psS = words(load(d + "/ps_" + argv[3] + ".struct"));
    auto vsC = load(d + "/vs_" + argv[2] + ".code"), psC = load(d + "/ps_" + argv[3] + ".code");
    if (vsS.empty() || psS.empty() || vsC.empty() || psC.empty()) { fprintf(stderr, "missing files\n"); return 1; }
    gx2::ShaderSource v{}, p{};
    v.code = vsC.data(); v.size = vsC.size(); v.regs = vsS.data();
    p.code = psC.data(); p.size = psC.size(); p.regs = psS.data();
    for (int i = 0; i < 16; i++) { v.block_sizes[i] = 0x1000; p.block_sizes[i] = 0x1000; }
    uint32_t dims[16] = {};
    auto t = gx2::translate_program(v, p, dims, dims, 0);
    if (!t.error.empty()) printf("// ERROR %s\n", t.error.c_str());
    printf("// ===== VERTEX\n%s\n// ===== PIXEL\n%s\n", t.vertex.c_str(), t.pixel.c_str());
    return 0;
}

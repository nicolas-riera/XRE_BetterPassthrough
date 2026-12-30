// Runs the depth engine on recorded frames, on the headset: depth_tool <dir with calib.bin mesh.raw> <left.raw> <right.raw> <out prefix> [repeats]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>

#include "depth.h"
#include "stereo_dense.h"

static std::vector<uint8_t> slurp(const std::string &p) {
    std::vector<uint8_t> b;
    if (FILE *f = fopen(p.c_str(), "rb")) { fseek(f, 0, SEEK_END); b.resize(ftell(f)); rewind(f); if (fread(b.data(), 1, b.size(), f) != b.size()) b.clear(); fclose(f); }
    return b;
}
static void put(const std::string &p, const void *d, size_t n) { if (FILE *f = fopen(p.c_str(), "wb")) fwrite(d, 1, n, f), fclose(f); }

int main(int argc, char **argv) {
    if (argc < 5) return 2;
    const std::string dir = argv[1], pre = argv[4];
    const auto cb = slurp(dir + "/calib.bin"), mb = slurp(dir + "/mesh.raw"), l = slurp(argv[2]), r = slurp(argv[3]);
    if (cb.size() < 100 || mb.size() < 100 || l.size() != 0x68 + 640 * 480 || r.size() != l.size()) { puts("bad input"); return 1; }
    Calib c;
    size_t o = 12;
    for (int i = 0; i < 5; i++) {
        CamModel &m = c.cam[i];
        memcpy(&m.w, &cb[o], 4), memcpy(&m.h, &cb[o + 4], 4), o += 8;
        memcpy(m.R, &cb[o], 72), memcpy(m.t, &cb[o + 72], 24), o += 96;
        m.uv.resize(CamModel::N * CamModel::N * 2), memcpy(m.uv.data(), &cb[o], m.uv.size() * 4), o += m.uv.size() * 4;
    }
    c.count = 5, c.ok = true;
    uint32_t h[2];
    memcpy(h, mb.data(), 8);
    std::vector<float> mesh(h[1]);
    memcpy(mesh.data(), &mb[8 + 2 * h[0]], 4 * h[1]);
    IrGeometry g;
    g.set(c);
    IrDepth d;
    if (!d.init(c, g, mesh.data(), mesh.size() / 3)) { puts("init failed"); return 1; }
    std::vector<float> out;
    const double I[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    for (int i = 0, n = argc > 5 ? atoi(argv[5]) : 1; i < n; i++) {
        d.compute(l.data() + 0x68, r.data() + 0x68, I, 1.0 / 25, true, out);
        const auto &s = d.stats();
        printf("match %.2f ms grid %.2f ms, cells known %d/%d, pixels matched %d/%d\n", s.match_ms, s.grid_ms, s.known, s.cells, s.matched, s.pixels);
    }
    const auto &rig = d.rig();
    const size_t px = (size_t)rig.Width() * rig.Height();
    put(pre + "_depth.raw", out.data(), out.size() * 4), put(pre + "_grid.raw", d.grid().data(), d.grid().size() * 4);
    put(pre + "_left.raw", rig.RectifiedLeft(), px), put(pre + "_right.raw", rig.RectifiedRight(), px), put(pre + "_disp.raw", rig.Disparity(), px * 2);
}

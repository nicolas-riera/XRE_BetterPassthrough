// Runs NightVision on recorded pictures, on the headset: night_tool <calib.bin> <out dir> <night_*.raw ...in order>
#include <stdio.h>
#include <string.h>

#include <string>

#include "night.h"

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    Calib c;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 1;
    fseek(f, 12, SEEK_SET);
    size_t got = 0;
    for (auto &m : c.cam) {
        got += fread(&m.w, 4, 1, f) + fread(&m.h, 4, 1, f) + fread(m.R, 8, 9, f) + fread(m.t, 8, 3, f);
        m.uv.resize(CamModel::N * CamModel::N * 2), got += fread(m.uv.data(), 4, m.uv.size(), f);
    }
    fclose(f);
    if (got < 1000) return 1;
    IrGeometry g;
    g.set(c);
    NightVision n;
    n.init(c, g);
    for (int i = 3; i < argc; i++) {
        IrSet s;
        if (!(f = fopen(argv[i], "rb"))) return 1;
        got = fread(&s.ts, 8, 1, f) + fread(s.exposure, 4, 4, f) + fread(s.pose, 8, 12, f);
        for (auto &m : s.img) m.resize(kIrW * kIrH), got += fread(m.data(), 1, m.size(), f);
        fclose(f);
        if (got != 17 + 4 * kIrW * kIrH) return 1;
        s.posed = true;
        n.process(s);
        const char *b = strrchr(argv[i], '/');
        if ((f = fopen((std::string(argv[2]) + "/out_" + (b ? b + 1 : argv[i])).c_str(), "wb"))) fwrite(s.show[0].data(), 1, s.show[0].size(), f), fwrite(s.show[1].data(), 1, s.show[1].size(), f), fclose(f);
        printf("%s stacked %.1f noise %.2f black %.1f %.1f ms\n", b ? b + 1 : argv[i], n.depth, n.noise, n.black(), n.ms);
    }
}

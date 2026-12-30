#include "calib.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <string>

#include "elfhook.h"
#include "log.h"

namespace {
// The two OpenCV types that cross the API, with OpenCV 4's memory layout. HTC's renderer builds them inline the same way.
struct CvMat {
    int flags = 0x42ff0000, dims = 0, rows = 0, cols = 0;
    uint8_t *data = nullptr;
    const uint8_t *datastart = nullptr, *dataend = nullptr, *datalimit = nullptr;
    void *allocator = nullptr, *u = nullptr;
    int *sizep = &rows;
    size_t *stepp = stepbuf, stepbuf[2] = {0, 0};
    CvMat() = default;
    CvMat(int r, int c, int type, int elem, void *p) {
        flags = 0x42ff0000 | 0x4000 | type, dims = 2, rows = r, cols = c;
        data = (uint8_t *)p, datastart = data, dataend = datalimit = data + (size_t)r * c * elem;
        stepbuf[0] = (size_t)c * elem, stepbuf[1] = elem;
    }
    CvMat(const CvMat &) = delete;
    double at(int r, int c) const {
        const uint8_t *p = data + r * stepbuf[0] + c * stepbuf[1];
        return (flags & 7) == 6 ? *(const double *)p : *(const float *)p;
    }
    bool is(int n) const { return data && rows * cols * (((flags >> 3) & 511) + 1) == n && ((flags & 7) == 5 || (flags & 7) == 6); }
};
static_assert(sizeof(CvMat) == 96, "cv::Mat layout");
struct CvArr { // cv::_InputArray / _OutputArray holding a Mat
    int flags;
    void *obj;
    int sz[2] = {0, 0};
    CvArr(CvMat &m, bool out) : flags(out ? 0x2010000 : 0x1010000), obj(&m) {}
};
constexpr int CV_32FC3_ = 5 + (2 << 3), CV_64F_ = 6;

using Ctor = void (*)(void *, const std::string &);
using Count = int (*)(const void *);
using GetSize = void (*)(const void *, int, int *);
using GetExt = void (*)(void *, int, int, const CvArr &, const CvArr &, int);
using Project = void (*)(void *, int, const CvArr &, const CvArr &, const CvArr &, const CvArr &);

// <section>.m5: the string HTC's renderer gives this API. see_thru holds IR camera 0 and the colour one, tracking_calib_data
// the four IR ones; both are expressed relative to IR camera 0.
std::string encoded_calibration(const std::string &json, const char *section) {
    size_t p = json.find(std::string("\"") + section + "\"");
    if (p == std::string::npos || (p = json.find("\"m5\"", p)) == std::string::npos) return "";
    if ((p = json.find('"', json.find(':', p))) == std::string::npos) return "";
    std::string o;
    for (p++; p < json.size() && json[p] != '"'; p++) {
        if (json[p] == '\\' && p + 1 < json.size()) {
            const char e = json[++p];
            o += e == 'n' ? '\n' : e;
        } else
            o += json[p];
    }
    return o;
}
} // namespace

bool CamModel::project_dir(const double d[3], double &u, double &v) const {
    const double r = sqrt(d[0] * d[0] + d[1] * d[1]), th = atan2(r, d[2]);
    if (th >= kMaxTheta || uv.empty()) return false;
    const double k = r > 1e-9 ? th / r / kMaxTheta : 0;
    const double gx = (d[0] * k + 1) * 0.5 * (N - 1), gy = (d[1] * k + 1) * 0.5 * (N - 1);
    const int x = (int)gx, y = (int)gy;
    if (x < 0 || y < 0 || x + 1 >= N || y + 1 >= N) return false;
    const double fx = gx - x, fy = gy - y;
    const float *a = &uv[(size_t)(y * N + x) * 2], *b = a + 2, *c = a + N * 2, *e = c + 2;
    u = (a[0] * (1 - fx) + b[0] * fx) * (1 - fy) + (c[0] * (1 - fx) + e[0] * fx) * fy;
    v = (a[1] * (1 - fx) + b[1] * fx) * (1 - fy) + (c[1] * (1 - fx) + e[1] * fx) * fy;
    return !isnan(u) && !isnan(v) && u >= 0 && v >= 0 && u <= w - 1 && v <= h - 1;
}

static Ctor ctor;
static Count count;
static GetSize size;
static GetExt ext;
static Project project;

static bool load_camera(CamModel &m, void *obj, int c, int id) {
    int wh[2] = {0, 0};
    size(obj, c, wh);
    m.w = wh[0], m.h = wh[1];
    CvMat R, t;
    ext(obj, c, 0, CvArr(R, true), CvArr(t, true), 0);
    if (!R.is(9) || !t.is(3)) {
        BP_LOGE("camera %d: extrinsic %dx%d type %x", id, R.rows, R.cols, R.flags);
        return false;
    }
    for (int i = 0; i < 9; i++) m.R[i] = R.at(i / 3, i % 3);
    for (int i = 0; i < 3; i++) m.t[i] = t.rows == 3 ? t.at(i, 0) : t.at(0, i);
    const int N = CamModel::N;
    std::vector<float> pts((size_t)N * N * 3);
    m.uv.assign((size_t)N * N * 2, NAN);
    std::vector<uint8_t> valid((size_t)N * N, 0);
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            const double a = (2.0 * x / (N - 1) - 1) * CamModel::kMaxTheta, b = (2.0 * y / (N - 1) - 1) * CamModel::kMaxTheta;
            const double th = sqrt(a * a + b * b), s = th > 1e-9 ? sin(th) / th : 1;
            float *p = &pts[(size_t)(y * N + x) * 3];
            valid[(size_t)y * N + x] = th < 1.45;
            if (th < 1.45) p[0] = a * s, p[1] = b * s, p[2] = cos(th);
            else p[0] = p[1] = 0, p[2] = 1;
        }
    double zero[3] = {0, 0, 0};
    CvMat mp(N * N, 1, CV_32FC3_, 12, pts.data()), rv(3, 1, CV_64F_, 8, zero), tv(3, 1, CV_64F_, 8, zero), im;
    project(obj, c, CvArr(mp, false), CvArr(im, true), CvArr(rv, false), CvArr(tv, false));
    if (!im.is(N * N * 2)) {
        BP_LOGE("camera %d: projection gave %dx%d type %x", id, im.rows, im.cols, im.flags);
        return false;
    }
    const bool dbl = (im.flags & 7) == 6;
    for (int i = 0; i < N * N; i++)
        if (valid[i])
            for (int k = 0; k < 2; k++) m.uv[i * 2 + k] = dbl ? (float)((double *)im.data)[i * 2 + k] : ((float *)im.data)[i * 2 + k];
    BP_LOGI("camera %d: %dx%d t=(%.4f %.4f %.4f) R=(%.3f %.3f %.3f / %.3f %.3f %.3f / %.3f %.3f %.3f)", id, m.w, m.h, m.t[0], m.t[1], m.t[2],
            m.R[0], m.R[1], m.R[2], m.R[3], m.R[4], m.R[5], m.R[6], m.R[7], m.R[8]);
    return true;
}

bool calib_load(Calib &out) {
    const ElfImage api = elf_find("libViveCalibrationApi.so");
    ctor = (Ctor)elf_sym(api, "_ZN15ViveCalibration11CalibrationC1ERKNSt6__ndk112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEE");
    count = (Count)elf_sym(api, "_ZNK15ViveCalibration11Calibration14getCameraCountEv");
    size = (GetSize)elf_sym(api, "_ZNK15ViveCalibration11Calibration12getImageSizeEiRN2cv5Size_IiEE");
    ext = (GetExt)elf_sym(api, "_ZN15ViveCalibration11Calibration12getExtrinsicENS_14ReferencePointES1_RKN2cv12_OutputArrayES5_NS_10CoordinateE");
    project = (Project)elf_sym(api, "_ZN15ViveCalibration11Calibration13projectPointsEiRKN2cv11_InputArrayERKNS1_12_OutputArrayES4_S4_");
    if (!ctor || !count || !size || !ext || !project) {
        BP_LOGE("calibration API not found (lib %d)", api.ok());
        return false;
    }
    std::string json;
    if (FILE *f = fopen("/data/tracking_calib_data.json", "r")) {
        char b[8192];
        for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) json.append(b, n);
        fclose(f);
    }
    if (json.empty()) {
        BP_LOGE("calibration file not readable");
        return false;
    }
    std::string ir = encoded_calibration(json, "tracking_calib_data"), rgb = encoded_calibration(json, "see_thru");
    if (ir.empty() || rgb.empty()) {
        BP_LOGE("no encoded camera calibration in the file");
        return false;
    }
    // The object is one pointer wide in HTC's callers (8 bytes); kept for the life of the process.
    static void *obj[2][4];
    try {
        ctor(obj[0], ir), ctor(obj[1], rgb);
        const int n0 = count(obj[0]), n1 = count(obj[1]);
        BP_LOGI("calibration: %d IR cameras, %d in see_thru", n0, n1);
        if (n0 < 4 || n1 < 2) return false;
        for (int c = 0; c < 5; c++)
            if (!load_camera(out.cam[c], obj[c == 4], c == 4 ? 1 : c, c)) return false;
    } catch (...) {
        BP_LOGE("calibration API threw");
        return false;
    }
    out.count = 5, out.ok = true;
    return out.ok;
}

bool calib_dump(const Calib &c, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    const int head[3] = {c.count, CamModel::N, (int)(CamModel::kMaxTheta * 1000)};
    fwrite(head, 4, 3, f);
    for (int i = 0; i < c.count && i < 5; i++) {
        const int wh[2] = {c.cam[i].w, c.cam[i].h};
        fwrite(wh, 4, 2, f), fwrite(c.cam[i].R, 8, 9, f), fwrite(c.cam[i].t, 8, 3, f), fwrite(c.cam[i].uv.data(), 4, c.cam[i].uv.size(), f);
    }
    fclose(f);
    return true;
}

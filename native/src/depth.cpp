#include "depth.h"

#include <math.h>
#include <string.h>

#include <algorithm>
#include <chrono>

#include "stereo_dense.h"

// Rectified picture: rows, and how many raw rows each of them averages
#ifndef BP_RECT_H
#define BP_RECT_H 112
#define BP_ROW_PX 2
#endif

namespace {
double now_ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void mul(const double a[9], const double b[9], double o[9]) {
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) o[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
}
void transpose(const double a[9], double o[9]) {
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) o[r * 3 + c] = a[c * 3 + r];
}
void apply(const double a[9], const double v[3], double o[3]) {
    for (int r = 0; r < 3; r++) o[r] = a[r * 3] * v[0] + a[r * 3 + 1] * v[1] + a[r * 3 + 2] * v[2];
}
// The renderer's own rectification: colour camera direction = kRgbFromMesh * mesh direction. HTC's code applies the same fixed turn on
// this headset model; measured by tools/solve_mesh_frame.py from its map (0.7 px of 2328 rms).
const double kRgbFromMesh[9] = {0.99968, -0.01861, -0.01741, 0.01829, 0.99967, -0.01805, 0.01774, 0.01772, 0.99969};
const double kRgbCentre[3] = {0, 0, 0.0527}; // the renderer's `offset`
} // namespace

void IrGeometry::set(const Calib &k) {
    double R4t[9], RmT[9];
    mul(k.cam[4].R, kRgbFromMesh, R4t); // camera-0 direction = R4 * Rm * mesh direction
    transpose(R4t, RmT);
    for (int i = 0; i < 5; i++) {
        double Rt[9], d[3], e[3];
        transpose(k.cam[i].R, Rt);
        mul(Rt, R4t, cam[i].R);
        for (int j = 0; j < 3; j++) d[j] = k.cam[i].t[j] - k.cam[4].t[j];
        apply(RmT, d, e);
        for (int j = 0; j < 3; j++) cam[i].c[j] = kRgbCentre[j] + e[j];
    }
}

struct IrDepth::Impl {
    StereoDenseRig rig;
    StereoDense grid;
    int cols = 0, rows = 0;
    std::vector<float> grays;
    struct Tap { int32_t i; float w[4]; float fade, most; }; // most: the nearest (1/m) at which the colour camera still sees that direction
    std::vector<Tap> taps;       // where each vertex reads the grid
    std::vector<int32_t> cellPx; // per cell: pixel of the half-size left picture, -1 = outside
    int halfW = 320;
    std::vector<float> tmp;
    void widen(std::vector<float> &g) {
        tmp = g;
        for (int r = 0; r < rows; r++)
            for (int c = 0; c < cols; c++) {
                float v = tmp[r * cols + c];
                if (c) v = std::max(v, tmp[r * cols + c - 1]);
                if (c + 1 < cols) v = std::max(v, tmp[r * cols + c + 1]);
                if (r) v = std::max(v, tmp[(r - 1) * cols + c]);
                if (r + 1 < rows) v = std::max(v, tmp[(r + 1) * cols + c]);
                g[r * cols + c] = v;
            }
    }
    void soften(std::vector<float> &g) { // 1 4 6 4 1, both ways
        for (int way = 0; way < 2; way++) {
            const int step = way ? cols : 1, n = way ? rows : cols, lines = way ? cols : rows, next = way ? 1 : cols;
            tmp = g;
            for (int l = 0; l < lines; l++)
                for (int k = 0; k < n; k++) {
                    auto at = [&](int j) { return tmp[l * next + std::max(0, std::min(n - 1, j)) * step]; };
                    g[l * next + k * step] = (at(k - 2) + at(k + 2) + 4 * (at(k - 1) + at(k + 1)) + 6 * at(k)) / 16;
                }
        }
    }
};

IrDepth::IrDepth() : p_(new Impl) {}
IrDepth::~IrDepth() {}
int IrDepth::cols() const { return p_->cols; }
int IrDepth::rows() const { return p_->rows; }
const StereoDenseRig &IrDepth::rig() const { return p_->rig; }

bool IrDepth::init(const Calib &k, const IrGeometry &geo, const float *mesh, size_t n) {
    Impl &m = *p_;
    // Twice the Quest 1's rectified resolution along the rows: the baseline is 13 cm and these cameras overlap almost entirely.
    StereoDenseRig::Params rp;
    rp.rectW = 256, rp.rectH = BP_RECT_H, rp.focal = 84, rp.rowPixels = BP_ROW_PX;
    rp.maxDisparities = 64;
    rp.nearM = 0.18, rp.nearestM = 0.17, rp.aloneM = 0.2, rp.farthestM = 12;
    rp.speckleMin = 24 * 2 / BP_ROW_PX, rp.guessMin = 48 * 2 / BP_ROW_PX, rp.maxGap = 56;
    auto fn = [&k, &geo](int c) {
        const CamModel cam = k.cam[c];
        const CamPose g = geo.cam[c];
        return [cam, g](const double p[3], double &u, double &v) {
            const double d[3] = {p[0] - g.c[0], -p[1] - g.c[1], -p[2] - g.c[2]};
            double e[3];
            apply(g.R, d, e);
            return cam.project_dir(e, u, v);
        };
    };
    const double tl[3] = {geo.cam[0].c[0], -geo.cam[0].c[1], -geo.cam[0].c[2]}, tr[3] = {geo.cam[1].c[0], -geo.cam[1].c[1], -geo.cam[1].c[2]};
    const double view[3] = {0, -0.18, -0.98}; // both look 10 degrees down
    if (!m.rig.Configure(rp, fn(0), fn(1), tl, tr, view, 640, 480)) return false;
    StereoDense::Params gp;
    gp.cols = 96, gp.rows = 72;
    gp.azMinDeg = -62, gp.azMaxDeg = 62, gp.elMinDeg = -62, gp.elMaxDeg = 48;
    gp.nearM = 0.15, gp.defaultDepthM = 2.0, gp.priorM = 2.0f;
    m.grid.Configure(gp);
    m.grid.AddRig(&m.rig);
    m.cols = gp.cols, m.rows = gp.rows;
    m.grays.assign(m.cols * m.rows, 0), grid_.assign(m.cols * m.rows, 2.0f);

    // the left picture where each cell looks, for the edges of the fill
    m.cellPx.assign(m.cols * m.rows, -1);
    const auto left = fn(0);
    for (int i = 0; i < m.cols * m.rows; i++) {
        const double *d = m.grid.Direction(i), p[3] = {d[0] * 1.5, d[1] * 1.5, d[2] * 1.5};
        double u, v;
        if (left(p, u, v)) m.cellPx[i] = std::min(238, (int)(v / 2)) * m.halfW + std::min(318, (int)(u / 2));
    }
    m.taps.resize(n);
    const double az0 = gp.azMinDeg, azs = gp.cols / (gp.azMaxDeg - gp.azMinDeg), el1 = gp.elMaxDeg, els = gp.rows / (gp.elMaxDeg - gp.elMinDeg);
    for (size_t i = 0; i < n; i++) {
        const double x = mesh[i * 3], y = -mesh[i * 3 + 1], z = -mesh[i * 3 + 2];
        const double az = atan2(x, -z) * 180 / M_PI, el = atan2(y, hypot(x, z)) * 180 / M_PI;
        const double c = std::max(0.0, std::min(gp.cols - 1.001, (az - az0) * azs - 0.5)), r = std::max(0.0, std::min(gp.rows - 1.001, (el1 - el) * els - 0.5));
        const int ci = (int)c, ri = (int)r;
        const float fx = (float)(c - ci), fy = (float)(r - ri);
        Impl::Tap &t = m.taps[i];
        t.i = ri * gp.cols + ci;
        t.w[0] = (1 - fx) * (1 - fy), t.w[1] = fx * (1 - fy), t.w[2] = (1 - fx) * fy, t.w[3] = fx * fy;
        // past the grid the border's depth goes on, easing to the prior
        const double out = std::max({gp.azMinDeg - az, az - gp.azMaxDeg, gp.elMinDeg - el, el - gp.elMaxDeg, 0.0});
        t.fade = (float)std::min(1.0, out / 25.0);
        // Brought nearer, a direction near the edge leaves the colour picture (that camera sits 5 cm in front of the eyes) and turns black
        t.most = 6;
        const CamModel &rgb = k.cam[4];
        const CamPose &g = geo.cam[4];
        auto seen = [&](double inv) {
            const double q[3] = {mesh[i * 3] / inv - g.c[0], mesh[i * 3 + 1] / inv - g.c[1], mesh[i * 3 + 2] / inv - g.c[2]};
            double e[3], u, v;
            apply(g.R, q, e);
            return rgb.project_dir(e, u, v) && u > 110 && v > 110 && u < rgb.w - 110 && v < rgb.h - 110;
        };
        if (!seen(0.3)) t.most = 0.3f;
        else if (!seen(6)) {
            double lo = 0.3, hi = 6;
            for (int j = 0; j < 12; j++) (seen((lo + hi) / 2) ? lo : hi) = (lo + hi) / 2;
            t.most = (float)lo;
        }
    }
    return true;
}

bool IrDepth::compute(const uint8_t *left, const uint8_t *right, const double *pose, double dt, bool colour, std::vector<float> &out) {
    Impl &m = *p_;
    const double t0 = now_ms();
    if (!m.rig.Compute(left, right, 640)) return false;
    const double t1 = now_ms();
    const uint8_t *h = m.rig.HalfLeft();
    for (int i = 0; i < m.cols * m.rows; i++) {
        const int px = m.cellPx[i];
        if (px < 0) { m.grays[i] = 0; continue; }
        const int s = h[px] + h[px + 1] + h[px + m.halfW] + h[px + m.halfW + 1];
        m.grays[i] = sqrtf(s / 1020.0f);
    }
    m.grid.SetGrays(m.grays.data());
    m.grid.SetPose(pose);
    m.grid.Update(dt);
    int known = 0;
    for (int i = 0; i < m.cols * m.rows; i++) grid_[i] = 1.0f / m.grid.Depth(i), known += m.grid.Known(i);
    // The mesh has a vertex every 1.7 degrees: a step of depth between two of them draws a saw along the edge of an arm. The near side
    // is widened by a cell, then the step is eased over the next ones: the edge itself stays whole and straight, and the stretch falls
    // on what is behind it.
    m.widen(grid_), m.soften(grid_);
    out.resize(m.taps.size());
    for (size_t i = 0; i < m.taps.size(); i++) {
        const Impl::Tap &t = m.taps[i];
        const float *g = &grid_[t.i];
        float v = g[0] * t.w[0] + g[1] * t.w[1] + g[m.cols] * t.w[2] + g[m.cols + 1] * t.w[3];
        v += (0.5f - v) * t.fade;
        if (colour) v = std::min(v, t.most);
        out[i] = 1.0f / std::max(0.08f, std::min(6.0f, v));
    }
    const double t2 = now_ms();
    const auto &rs = m.rig.LastStats();
    stats_ = {(float)(t1 - t0), (float)(t2 - t1), m.cols * m.rows, known, rs.matched, rs.pixels};
    return true;
}

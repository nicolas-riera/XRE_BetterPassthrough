#include "night.h"

#include <math.h>
#include <string.h>

#include <algorithm>
#include <chrono>

static constexpr int BW = kIrW / 16, BH = kIrH / 16; // blocks of the exposure

void NightVision::init(const Calib &calib, const IrGeometry &geo) {
    geo_ = geo;
    const int N = CamModel::N;
    for (int c = 0; c < 4; c++) {
        const CamModel &m = model_[c] = calib.cam[c];
        cam_[c].ray.assign((size_t)C * R * 3, 0);
        for (int r = 0; r < R; r++)
            for (int k = 0; k < C; k++) {
                // the lens the other way round: walk on the equidistant plane until the pixel is met
                const double tu = k * 16, tv = r * 16;
                double x = (tu - 320) / 241, y = (tv - 240) / 241;
                bool ok = false;
                for (int i = 0; i < 40; i++) {
                    const double gx = (x / CamModel::kMaxTheta + 1) * 0.5 * (N - 1), gy = (y / CamModel::kMaxTheta + 1) * 0.5 * (N - 1);
                    const int ix = (int)gx, iy = (int)gy;
                    if (ix < 0 || iy < 0 || ix + 1 >= N || iy + 1 >= N) break;
                    const float *a = &m.uv[(size_t)(iy * N + ix) * 2], *b = a + N * 2;
                    const double fx = gx - ix, fy = gy - iy;
                    const double u = (a[0] * (1 - fx) + a[2] * fx) * (1 - fy) + (b[0] * (1 - fx) + b[2] * fx) * fy;
                    const double v = (a[1] * (1 - fx) + a[3] * fx) * (1 - fy) + (b[1] * (1 - fx) + b[3] * fx) * fy;
                    if (std::isnan(u) || std::isnan(v)) break;
                    if (fabs(u - tu) + fabs(v - tv) < 0.1) { ok = true; break; }
                    x += (tu - u) / 260, y += (tv - v) / 260;
                }
                if (!ok) continue;
                const double th = sqrt(x * x + y * y), s = th > 1e-6 ? sin(th) / th : 1, d[3] = {x * s, y * s, cos(th)};
                for (int i = 0; i < 3; i++) // camera -> mesh
                    cam_[c].ray[(size_t)(r * C + k) * 3 + i] = (float)(geo.cam[c].R[i] * d[0] + geo.cam[c].R[3 + i] * d[1] + geo.cam[c].R[6 + i] * d[2]);
            }
        cam_[c].sum.assign((size_t)W * H, 0), cam_[c].count.assign((size_t)W * H, 0);
    }
    for (auto *v : {&now_, &soft_, &was_, &wasN_, &wasSoft_, &tmp_}) v->assign((size_t)W * H, 0);
    node_.assign((size_t)C * R * 2, 0);
}

// 1 4 6 4 1, both ways
void NightVision::soften(const std::vector<float> &in, std::vector<float> &out, std::vector<float> &tmp) {
    for (int y = 0; y < H; y++) {
        const float *p = &in[(size_t)y * W];
        float *o = &tmp[(size_t)y * W];
        for (int x = 2; x < W - 2; x++) o[x] = (p[x - 2] + p[x + 2] + 4 * (p[x - 1] + p[x + 1]) + 6 * p[x]) * (1 / 16.0f);
        o[0] = o[1] = o[2], o[W - 1] = o[W - 2] = o[W - 3];
    }
    for (int y = 0; y < H; y++) {
        auto row = [&](int j) { return &tmp[(size_t)std::max(0, std::min(H - 1, j)) * W]; };
        const float *a = row(y - 2), *b = row(y - 1), *c = row(y), *d = row(y + 1), *e = row(y + 2);
        float *__restrict o = &out[(size_t)y * W];
        for (int x = 0; x < W; x++) o[x] = (a[x] + e[x] + 4 * (b[x] + d[x]) + 6 * c[x]) * (1 / 16.0f);
    }
}

void NightVision::process(IrSet &set) {
    const auto t0 = std::chrono::steady_clock::now();
    const bool turn = have_ && set.posed && set.ts > ts_ && set.ts - ts_ < 700000;
    double M[9]; // mesh frame now -> then
    if (turn)
        for (int r = 0; r < 3; r++)
            for (int k = 0; k < 3; k++) {
                double v = 0;
                for (int j = 0; j < 3; j++) v += pose_[j * 4 + r] * set.pose[j * 4 + k];
                M[r * 3 + k] = (r ? -1 : 1) * (k ? -1 : 1) * v;
            }
    uint32_t hist[1024] = {0}, total = 0;
    float sigmas = 0, stacked = 0;
    for (int c = 0; c < 4; c++) {
        Cam &cam = cam_[c];
        const uint8_t *img = set.img[c].data();
        for (int y = 0; y < H; y++) {
            const uint8_t *a = img + (size_t)2 * y * kIrW, *b = a + kIrW;
            float *__restrict o = &now_[(size_t)y * W];
            for (int x = 0; x < W; x++) o[x] = (a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1]) * 0.25f;
        }
        // hot pixels stand alone
        tmp_ = now_;
        for (int y = 1; y < H - 1; y++)
            for (int x = 1; x < W - 1; x++) {
                const float *p = &tmp_[(size_t)y * W + x];
                const float most = std::max({p[-1], p[1], p[-W], p[W], p[-W - 1], p[-W + 1], p[W - 1], p[W + 1]});
                if (p[0] > most + 2.5f) now_[(size_t)y * W + x] = (p[-1] + p[1] + p[-W] + p[W]) * 0.25f;
            }
        soften(now_, soft_, tmp_);
        // the noise of one picture: the usual distance to the neighbourhood
        uint32_t of[256] = {0}, n = 0, below = 0;
        for (size_t i = 0; i < now_.size(); i += 7) of[std::min(255, (int)(fabsf(now_[i] - soft_[i]) * 32))]++, n++;
        int mid = 0;
        while (mid < 255 && (below += of[mid]) < n / 2) mid++;
        const float sigma = std::max(0.25f, (mid + 0.5f) / 32 * 1.6f);
        sigmas += sigma / 4;

        if (turn) {
            const double *Rm = geo_.cam[c].R;
            for (int i = 0; i < C * R; i++) {
                const float *d = &cam.ray[(size_t)i * 3];
                node_[i * 2] = NAN;
                if (d[0] == 0 && d[1] == 0 && d[2] == 0) continue;
                // The turn of the head only (the gyroscope's): where the head is comes from these same cameras, and in the dark they are lost
                double q[3], e[3], u, v;
                for (int r = 0; r < 3; r++) q[r] = M[r * 3] * d[0] + M[r * 3 + 1] * d[1] + M[r * 3 + 2] * d[2];
                for (int r = 0; r < 3; r++) e[r] = Rm[r * 3] * q[0] + Rm[r * 3 + 1] * q[1] + Rm[r * 3 + 2] * q[2];
                if (model_[c].project_dir(e, u, v)) node_[i * 2] = (float)((u - 0.5) * 0.5), node_[i * 2 + 1] = (float)((v - 0.5) * 0.5);
            }
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) {
                    const size_t at = (size_t)y * W + x;
                    const float *p = &node_[(size_t)((y >> 3) * C + (x >> 3)) * 2], *q = p + C * 2, fx = ((x & 7) + 0.25f) / 8, fy = ((y & 7) + 0.25f) / 8;
                    const float u = (p[0] * (1 - fx) + p[2] * fx) * (1 - fy) + (q[0] * (1 - fx) + q[2] * fx) * fy;
                    const float v = (p[1] * (1 - fx) + p[3] * fx) * (1 - fy) + (q[1] * (1 - fx) + q[3] * fx) * fy;
                    if (!(u >= 0 && v >= 0 && u < W - 1 && v < H - 1)) { was_[at] = now_[at], wasN_[at] = 0; continue; }
                    const int iu = (int)u, iv = (int)v;
                    const float gu = u - iu, gv = v - iv;
                    const size_t s = (size_t)iv * W + iu;
                    const float *a = &cam.sum[s], *b = &cam.count[s];
                    was_[at] = (a[0] * (1 - gu) + a[1] * gu) * (1 - gv) + (a[W] * (1 - gu) + a[W + 1] * gu) * gv;
                    wasN_[at] = std::min({b[0], b[1], b[W], b[W + 1]});
                }
            soften(was_, wasSoft_, tmp_);
            // Something moved, or was hidden: the stack starts again there. Looked for twice: on softened pixels, for what is bright; and
            // on means of 8 x 8, whose noise is an eighth, for what is faint: without it things a metre away stood still for two seconds.
            wide_.assign((size_t)BW * BH, 0), base_.assign((size_t)BW * BH, 0);
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) {
                    const size_t at = (size_t)y * W + x, block = (size_t)(y / 8) * BW + x / 8;
                    if (wasN_[at] > 0) wide_[block] += now_[at] - was_[at], base_[block] += 1;
                }
            for (size_t i = 0; i < wide_.size(); i++)
                wide_[i] = base_[i] > 8 ? fabsf(wide_[i]) / base_[i] / (sigma * sqrtf(1.4f / base_[i]) + 0.02f * soft_[(i / BW * 8 + 4) * W + i % BW * 8 + 4]) : 0;
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) {
                    const size_t i = (size_t)y * W + x;
                    // the block and the nearest ones beside it: an edge that comes in from there counts already
                    const int bx = x / 8, by = y / 8, sx = std::max(0, std::min(BW - 1, bx + ((x & 7) < 4 ? -1 : 1))), sy = std::max(0, std::min(BH - 1, by + ((y & 7) < 4 ? -1 : 1)));
                    const float w = std::max({wide_[(size_t)by * BW + bx], 0.7f * wide_[(size_t)by * BW + sx], 0.7f * wide_[(size_t)sy * BW + bx]});
                    const float d = fabsf(soft_[i] - wasSoft_[i]) / (0.6f * sigma + 0.04f * soft_[i]);
                    const float keep = std::max(0.0f, std::min(1.0f, 2 - std::max(d, w * 0.4f))), k = wasN_[i] * keep;
                    cam.sum[i] = (was_[i] * k + now_[i]) / (k + 1);
                    cam.count[i] = std::min(k + 1, 4.0f);
                }
        } else {
            cam.sum = now_;
            std::fill(cam.count.begin(), cam.count.end(), 1.0f);
        }
        for (size_t i = 0; i < cam.count.size(); i += 64) stacked += cam.count[i] / (4.0f * cam.count.size() / 64);
        // For the eyes: a Wiener filter. Where a neighbourhood varies by more than its noise the detail stays, elsewhere it fades into a
        // plain soft picture. (An edge-keeping blur was here: on so faint a picture it makes flat patches, like an oil painting.)
        soften(cam.sum, was_, tmp_);
        for (size_t i = 0; i < was_.size(); i++) wasSoft_[i] = (cam.sum[i] - was_[i]) * (cam.sum[i] - was_[i]);
        soften(wasSoft_, wasN_, tmp_);
        for (size_t i = 0; i < was_.size(); i++) {
            const float own = 0.8f * sigma * sigma / cam.count[i], keep = std::max(0.0f, 1 - 1.3f * own / std::max(1e-6f, wasN_[i]));
            was_[i] += keep * (cam.sum[i] - was_[i]);
        }
        if (c < 2)
            for (int y = 10; y < H - 10; y += 2)
                for (int x = 20; x < W - 20; x += 2) hist[std::max(0, std::min(1023, (int)((was_[(size_t)y * W + x] - 2) * 16)))]++, total++;
        set.show[c].resize(kIrW * kIrH);
        // Exposure, place by place: the projector gives a hand fifty times the light of a wall, and one exposure for both burns the one
        // or loses the other. What is around a pixel (blocks of 8, softened over some 60) sets its gain, up to a floor of one gray level:
        // under that is only noise, and it stays dark. Nothing here follows the picture as a whole, so nothing pumps.
        const float black = black_;
        base_.assign((size_t)BW * BH, 0);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) base_[(size_t)(y / 8) * BW + x / 8] += std::max(0.0f, was_[(size_t)y * W + x] - black) / 64;
        for (int pass = 0; pass < 2; pass++) {
            wide_ = base_;
            for (int y = 0; y < BH; y++)
                for (int x = 0; x < BW; x++) {
                    float sum = 0;
                    for (int j = -1; j <= 1; j++)
                        for (int i = -1; i <= 1; i++)
                            sum += wide_[(size_t)std::max(0, std::min(BH - 1, y + j)) * BW + std::max(0, std::min(BW - 1, x + i))] * (i ? 1 : 2) * (j ? 1 : 2);
                    base_[(size_t)y * BW + x] = sum / 16;
                }
        }
        for (float &q : base_) q = 0.35f / powf(std::max(1.0f, q), 0.88f);
        for (int y = 0; y < H; y++) {
            const float v = std::max(0.0f, std::min(BH - 1.001f, (y + 0.5f) / 8 - 0.5f));
            const int iv = (int)v;
            const float gv = v - iv, *a = &base_[(size_t)iv * BW], *b = a + BW;
            float *__restrict o = &was_[(size_t)y * W];
            for (int x = 0; x < W; x++) {
                const float u = std::max(0.0f, std::min(BW - 1.001f, (x + 0.5f) / 8 - 0.5f));
                const int iu = (int)u;
                const float gu = u - iu;
                o[x] = std::max(0.0f, o[x] - black) * ((a[iu] * (1 - gu) + a[iu + 1] * gu) * (1 - gv) + (b[iu] * (1 - gu) + b[iu + 1] * gu) * gv);
            }
        }
        for (int y = 0; y < kIrH; y++) {
            const float v = std::max(0.0f, std::min(H - 1.001f, y * 0.5f - 0.25f));
            const int iv = (int)v;
            const float gv = v - iv, *a = &was_[(size_t)iv * W], *b = a + W;
            uint8_t *__restrict o = &set.show[c][(size_t)y * kIrW];
            float line[W + 1];
            for (int x = 0; x < W; x++) {
                const float t = a[x] * (1 - gv) + b[x] * gv;
                line[x] = 255 * t / (1 + t); // soft shoulder: a screen does not burn out
            }
            line[W] = line[W - 1];
            for (int x = 0; x < W; x++) o[2 * x] = (uint8_t)(0.25f * line[std::max(0, x - 1)] + 0.75f * line[x] + 0.5f), o[2 * x + 1] = (uint8_t)(0.75f * line[x] + 0.25f * line[x + 1] + 0.5f);
        }
    }
    // Black: what the darkest fiftieth has
    uint32_t below = 0;
    int lo = 0;
    while (lo < 1023 && (below += hist[lo]) < total / 50) lo++;
    const float b = std::min(6.0f, 2 + lo / 16.0f);
    black_ += (have_ ? 0.2f : 1.0f) * (b - black_);
    memcpy(pose_, set.pose, sizeof pose_), ts_ = set.ts, have_ = set.posed;
    noise = sigmas, depth = stacked;
    ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

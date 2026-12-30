// XRE Better Passthrough: stands in for HTC's libscene_api.so (kept, under another name, as this library's own dependency) in the tracking
// service. The service's renderer asks that library for the depth of its passthrough mesh and draws the mesh with the colour camera:
//   stock      nothing changes
//   infrared   the mesh gets the depth of depth.cpp and is drawn with the infrared cameras (ir_render.cpp)
//   colour     the mesh gets the depth of depth.cpp, the colour picture stays
// Whatever fails falls back to the stock call.
#include <GLES3/gl32.h>
#include <arm_neon.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "calib.h"
#include "depth.h"
#include "elfhook.h"
#include "frames.h"
#include "ir_render.h"
#include "log.h"
#include "night.h"

#define EXPORT extern "C" __attribute__((visibility("default")))

namespace {
const char *kPropMode = "persist.passthrough.xrebp.mode", *kPropGain = "persist.passthrough.xrebp.gain", *kPropNight = "persist.passthrough.xrebp.night";
const char *kStatus = "debug.passthrough.xrebp.status";
const char *kDir = "/data/user_de/0/com.htc.vr.device.ser/files/xrebp";

uint64_t now_us() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000ull + t.tv_nsec / 1000;
}
int prop_int(const char *n, int def) {
    char b[PROP_VALUE_MAX] = {0};
    return __system_property_get(n, b) > 0 ? atoi(b) : def;
}

std::atomic<int> g_mode{0};
std::atomic<int> g_gain{100}, g_night{0};
std::atomic<uint64_t> g_drawn{0}; // when the passthrough was last drawn: no depth, no copies, no projector while it is not
std::atomic<bool> g_ready{false};
Calib g_calib;
IrGeometry g_geo;
IrDepth g_depth;
NightVision g_sight; // worker only
bool g_depth_ready = false; // worker only

std::mutex g_mesh_m;
std::vector<float> g_mesh; // unit directions

// ---- pictures
std::mutex g_m;
std::condition_variable g_cv;
std::shared_ptr<IrSet> g_filling[3];
IrSetPtr g_latest;                    // newest complete tracking-exposure set
struct Result { IrSetPtr set; DepthPtr depth; uint64_t made = 0; } g_result;

bool active() { return g_mode != kStock && g_ready && now_us() - g_drawn < 500000; }

// ---- head pose: the service's own latest pose, sampled as the pictures come in
struct PoseAt { uint64_t t; float p[3], q[4]; };
std::mutex g_pose_m;
PoseAt g_poses[128];
uint32_t g_npose = 0;
void (*g_get_pose)(int, void *) = nullptr;

void sample_pose() {
    static thread_local uint8_t raw[0x1000];
    if (!g_get_pose) return;
    g_get_pose(0, raw);
    PoseAt a;
    a.t = now_us();
    memcpy(a.p, raw + 4, 12), memcpy(a.q, raw + 0x1c, 16);
    const float n = a.q[0] * a.q[0] + a.q[1] * a.q[1] + a.q[2] * a.q[2] + a.q[3] * a.q[3];
    if (!(n > 0.9f && n < 1.1f)) return;
    std::lock_guard<std::mutex> l(g_pose_m);
    if (g_npose && a.t - g_poses[(g_npose - 1) % 128].t < 2000) return;
    g_poses[g_npose++ % 128] = a;
}
// world from "device" (x right, y up, z backward), row-major 3x4
bool pose_at(uint64_t t, double o[12]) {
    std::lock_guard<std::mutex> l(g_pose_m);
    const uint32_t n = std::min(g_npose, 128u);
    for (uint32_t i = 1; i < n; i++) {
        const PoseAt &b = g_poses[(g_npose - i) % 128], &a = g_poses[(g_npose - i - 1) % 128];
        if (a.t > t) continue;
        if (t - a.t > 60000) return false;
        const float k = std::min(1.5f, (float)(t - a.t) / (float)(b.t - a.t));
        float q[4], dot = 0, len = 0;
        for (int j = 0; j < 4; j++) dot += a.q[j] * b.q[j];
        for (int j = 0; j < 4; j++) q[j] = a.q[j] * (1 - k) + (dot < 0 ? -b.q[j] : b.q[j]) * k, len += q[j] * q[j];
        len = 1 / sqrtf(len);
        const double x = q[0] * len, y = q[1] * len, z = q[2] * len, w = q[3] * len;
        const double R[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y), 2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x),
                             2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)};
        for (int r = 0; r < 3; r++) {
            for (int c = 0; c < 3; c++) o[r * 4 + c] = R[r * 3 + c];
            o[r * 4 + 3] = a.p[r] * (1 - k) + b.p[r] * k;
        }
        return true;
    }
    return false;
}

std::atomic<int> g_record{0};
std::atomic<int> g_fake_leds{0}, g_fake_dark{0};
std::atomic<bool> g_rawlit{false}; // only the exposure the projector should light
std::atomic<int> g_rawdump{0}; // development: the next picture sets of any exposure go to files

bool g_lit = false; // under g_light_m
constexpr int kFlashEvery = 5; // cycles of the cameras to a flash: 5 a second at 25 cycles. HTC's limit is 6.25; at just that the chip cut once
std::atomic<bool> g_dim{false}; // too dark for the cameras alone
std::atomic<float> g_flash{0};  // how much brighter the picture with the flash is, in gray levels
std::atomic<int> g_light_group{1}, g_cycles{0}; // the exposure the projector should light; cycles of three exposures a second

// ---- hook: every camera frame passes here on its way to the tracking (libhorusd's call to its own function)
void (*o_player_image)(const uint8_t *) = nullptr;
// Sensor noise: a pixel goes towards its neighbours' mean, the less the more it differs from it (an edge stays). Once per picture here
// instead of once per display pixel in the shader.
// 16 pixels at a time: 300 pictures a second come through (plain C took more than a whole core).
template <int kShift> void quieter_rows(const uint8_t *in, uint8_t *out) {
    const uint8x16_t reach = vdupq_n_u8(1 << kShift);
    for (int y = 1; y < kIrH - 1; y++) {
        const uint8_t *p = in + y * kIrW;
        uint8_t *o = out + y * kIrW;
        for (int i = 1; i < kIrW - 1; i += 16) {
            const int x = std::min(i, kIrW - 17);
            const uint8x16_t v = vld1q_u8(p + x);
            const uint8x16_t m = vrhaddq_u8(vrhaddq_u8(vld1q_u8(p + x - kIrW), vld1q_u8(p + x + kIrW)), vhaddq_u8(vld1q_u8(p + x - 1), vld1q_u8(p + x + 1)));
            const uint8x16_t e = vabdq_u8(m, v), k = vqsubq_u8(reach, e);
            const uint8x16_t by = vcombine_u8(vrshrn_n_u16(vmull_u8(vget_low_u8(e), vget_low_u8(k)), kShift), vrshrn_n_u16(vmull_high_u8(e, k), kShift));
            vst1q_u8(o + x, vbslq_u8(vcgtq_u8(m, v), vaddq_u8(v, by), vsubq_u8(v, by)));
        }
    }
}
void quieter(const std::vector<uint8_t> &in, std::vector<uint8_t> &out, bool night) {
    out = in; // the border stays as it is
    night ? quieter_rows<5>(in.data(), out.data()) : quieter_rows<4>(in.data(), out.data());
}
void take_frame(const uint8_t *d) {
    const uint32_t cam = *(const uint32_t *)d;
    if (cam > 3 || !active()) return;
    if (*(const uint32_t *)(d + 0x2c) != kIrW || *(const uint32_t *)(d + 0x30) != kIrH || *(const uint32_t *)(d + 0x34) != kIrW * kIrH) return;
    const uint8_t *img = *(const uint8_t *const *)(d + 8);
    if (!img) return;
    sample_pose();
    const uint32_t frame = *(const uint32_t *)(d + 4);
    std::shared_ptr<IrSet> s;
    {
        std::lock_guard<std::mutex> l(g_m);
        for (auto &f : g_filling)
            if (f && f->frame == frame) s = f;
        if (!s) {
            // Sets nobody holds any more are used again: fresh megabytes at every frame cost more than the copies
            static std::vector<std::shared_ptr<IrSet>> pool; // under g_m
            for (auto &f : pool)
                if (f.use_count() == 1) { s = f; break; }
            if (!s) {
                s = std::make_shared<IrSet>();
                for (auto &i : s->img) i.resize(kIrW * kIrH);
                for (auto &i : s->show) i.resize(kIrW * kIrH);
                if (pool.size() < 12) pool.push_back(s);
            }
            s->have = 0, s->dark = false, s->shown = g_mode == kInfrared, s->mean = 0;
            s->frame = frame, s->ts = *(const uint64_t *)(d + 0x10), s->group = *(const int *)(d + 0x48);
            auto *old = &g_filling[0];
            for (auto &f : g_filling)
                if (!f || (*old && f->frame < (*old)->frame)) old = &f;
            *old = s;
        }
    }
    memcpy(s->img[cam].data(), img, kIrW * kIrH); // each camera has its own slot: no lock
    if (s->shown) quieter(s->img[cam], s->show[cam], g_night);
    const uint32_t lines = *(const uint32_t *)(d + 0x24), gain = *(const uint32_t *)(d + 0x38);
    std::lock_guard<std::mutex> l(g_m);
    s->exposure[cam] = (float)lines * (float)gain;
    s->have |= 1 << cam;
    if (s->have == 15) {
        for (auto &f : g_filling)
            if (f == s) f.reset();
        if (g_rawdump > 0 && (!g_rawlit || s->group == g_light_group)) {
            g_rawdump--;
            char p[200];
            snprintf(p, sizeof p, "%s/raw_%06u_g%d.raw", kDir, s->frame, s->group);
            if (FILE *f = fopen(p, "wb")) {
                fwrite(&s->ts, 8, 1, f), fwrite(s->exposure, 4, 4, f);
                for (auto &i : s->img) fwrite(i.data(), 1, i.size(), f);
                fclose(f);
            }
        }
        // Which exposures show the room? Never by their number: with the controllers on, one of the three is far too short for anything but
        // their LEDs (16 lines against 3000). Those within the reach of the longest recent one do.
        if (g_fake_leds && s->group == 2) { // development: what the third exposure is with the controllers on
            for (int c = 0; c < 4; c++) s->exposure[c] = 16, std::fill(s->img[c].begin(), s->img[c].end(), 16), s->show[c] = s->img[c];
        }
        static float longest[3]; // by group, under g_m
        const float ex = std::max(s->exposure[0], s->exposure[1]);
        if (s->group >= 0 && s->group < 3) longest[s->group] = ex;
        const float most = std::max({longest[0], longest[1], longest[2]});
        const bool night = g_night;
        // The projector lights the third exposure when it is a long one (hands), as HTC does: the tracking does not use it. With the
        // controllers on that one is too short: the second then, as when HTC scans a room.
        if (longest[2] > 0) g_light_group = longest[2] >= 0.5f * most ? 2 : 1;
        static uint64_t before[3];
        if (s->group >= 0 && s->group < 3) {
            // the fastest pace of the last pictures: a dropped one must never make it look slower than it is
            if (const uint64_t gap = s->ts - before[s->group]; before[s->group] && gap > 10000) {
                static int pace[16], at = 0;
                pace[at++ % 16] = (int)lroundf(1e6f / gap);
                g_cycles = at < 16 ? 0 : *std::max_element(pace, pace + 16);
            }
            before[s->group] = s->ts;
        }
        bool room = s->group != 2 && ex >= 0.5f * std::max(longest[0], longest[1]); // groups 0 and 1, alike: the picture does not flicker
        if (night) {
            uint32_t sum = 0, n = 0, of[256] = {0};
            for (int c = 0; c < 2; c++)
                for (int y = 60; y < kIrH - 60; y += 5)
                    for (int x = 80; x < kIrW - 80; x += 5) {
                        const uint8_t v = s->img[c][y * kIrW + x];
                        sum += v, n++, of[v]++;
                    }
            s->mean = (float)sum / n;
            uint32_t below = 0;
            int mid = 0;
            while (mid < 255 && (below += of[mid]) < n / 2) mid++;
            s->mid = (float)mid;
            // Is it dark? By the first exposure, which the projector never lights (its own light must not switch it off), and by the
            // median: one bright screen in a black room does not make it light. A second's wait to go dark, none to come back
            // when a lamp is lit.
            if (s->group == 0) {
                static float level = 60;
                static uint64_t turned = 0;
                level += 0.15f * (s->mid - level);
                const bool lamp = g_dim && s->mid > 30 && !g_fake_dark;
                const bool dim = !lamp && (level < (g_dim ? 20 : 12) || g_fake_dark);
                if (dim == g_dim) turned = s->ts;
                else if (lamp || s->ts - turned > 1000000) {
                    g_dim = dim, turned = s->ts;
                    if (lamp) level = s->mid; // and the whole wait again before the next dark
                }
            }
            s->dark = false;
            if (g_dim) {
                // One picture in kFlashEvery of the longest exposure: the one the projector's flash is in, whose place is found from the
                // pictures, as the driver does not tell it. No flash to be seen: any of them, it stays dark.
                room = false;
                if (s->group == g_light_group) {
                    static float seen[kFlashEvery];
                    const int at = (int)(s->frame / 3 % kFlashEvery);
                    seen[at] += 0.25f * (s->mean - seen[at]);
                    int best = 0;
                    float rest = 0;
                    for (int i = 1; i < kFlashEvery; i++) best = seen[i] > seen[best] ? i : best;
                    for (int i = 0; i < kFlashEvery; i++) rest += i == best ? 0 : seen[i] / (kFlashEvery - 1);
                    g_flash = seen[best] - rest;
                    static int held = 0; // changes place only for a clear reason
                    if (best != held && seen[best] > seen[held] + 0.25f) held = best;
                    room = s->dark = at == held;
                }
            }
        }
        static float sum1 = 0, turn = 0, old = 0; // how much the picture's brightness jumps from one shown to the next
        static int shown = 0;
        if (room && night) {
            if (shown++) turn += fabsf(s->mean - old);
            old = s->mean, sum1 += s->mean;
        }
        static uint64_t said = 0;
        if (s->ts - said > 5000000) {
            said = s->ts;
            BP_LOGI("exposures by group: %.0f %.0f %.0f, night %d, dark %d, mean %.1f, median %.0f, flash %.2f", longest[0], longest[1], longest[2], night, (int)g_dim, s->mean, s->mid, g_flash.load());
            if (shown > 1) BP_LOGI("shown: %.1f pictures a second, brightness %.1f, jumps of %.2f %%", shown / 5.0f, sum1 / shown, 100 * turn / (shown - 1) / (sum1 / shown));
            sum1 = turn = 0, shown = 0;
        }
        if (room) s->posed = pose_at(s->ts, s->pose);
        if (room && (!g_latest || s->ts > g_latest->ts)) g_latest = s, g_cv.notify_all();
    }
}

// ---- the infrared dot projector: commanded while night vision is on, the passthrough is shown and it is too dark without
// The orders go through HTC's own camera_set_struct_light, whose checks (check_ir_safety: flashes a second at each power and their
// length; lib_ir::eye_safe_verify: 0.776 mW on average) refuse what is over their limits. The pattern is HTC's own for scanning a room:
// flashes at power 3, as often as those checks allow (power 1 gives next to nothing in the pictures).
//
// If the laser is ever cut by its protection chip (SLG_INT in the kernel's log, laser_cuts in ctl.sh), only a full restart of the headset
// brings it back: a new start of the service is not enough, though the driver then reports the power as applied (2026-12-30).
using LightFn = uint64_t (*)(char *, unsigned, int, int);
LightFn o_light = nullptr;
void *(*o_concierge)() = nullptr;
int (*o_camera_fps)(void *) = nullptr;
struct Light { char p[16]; unsigned n = 0; int lines = 187, rate = 25; bool any = false; } g_htc_light; // what HTC's code last asked for
std::mutex g_light_m;
int g_lit_as = -1;

uint64_t h_light(char *p, unsigned n, int lines, int rate) {
    std::lock_guard<std::mutex> l(g_light_m);
    bool any = false;
    for (unsigned i = 0; i < n; i++) any |= p[i] != 0;
    if (n <= sizeof g_htc_light.p) memcpy(g_htc_light.p, p, n), g_htc_light.n = n, g_htc_light.lines = lines, g_htc_light.rate = rate;
    g_htc_light.any = any;
    if (any) g_lit = false; // HTC wants light itself (room scan, hands): its order goes through untouched and ours waits
    return g_lit ? 1 : o_light(p, n, lines, rate);
}
void project() { // on the camera thread, as HTC's own orders are
    static uint64_t tried = 0;
    const uint64_t now = now_us();
    std::lock_guard<std::mutex> l(g_light_m);
    if (!o_light) return;
    bool want = g_night && active() && g_dim && !g_htc_light.any;
    const int group = g_light_group;
    // Cycles a second, as HTC's code works them out for its own orders. Never from a measurement: one dropped picture once halved it, the
    // flashes came twice too often, and the laser's protection chip rightly cut it until the next start of the service (2026-12-30).
    void *hc = o_concierge ? o_concierge() : nullptr;
    const int fps = hc && o_camera_fps ? o_camera_fps(hc) : 0, rate = fps > 1 ? fps / 2 : 30;
    if (g_lit && g_lit_as != group * 1000 + rate) want = false; // another exposure (controllers taken up or put down): off at once, on again later
    if (g_lit) tried = now;
    if (want && !g_lit) {
        if (now - tried < 1500000 || rate < 20 || rate > 45 || !g_cycles || g_cycles > rate + 1) return; // in doubt, dark
        tried = now;
        char p[16] = {0};
        const unsigned n = kFlashEvery;
        if (rate > 6.25f * n) return;
        p[0] = (char)(3 << (2 * group));
        g_lit = o_light(p, n, 187, rate) & 1;
        g_lit_as = group * 1000 + rate;
        BP_LOGI("projector %s: group %d, %d cycles a second, 1 flash in %u", g_lit ? "on" : "REFUSED", group, rate, n);
    } else if (!want && g_lit) {
        char off[2] = {0, 0};
        g_lit = false;
        if (g_htc_light.n) o_light(g_htc_light.p, g_htc_light.n, g_htc_light.lines, g_htc_light.rate);
        else o_light(off, 2, 187, 25);
        BP_LOGI("projector handed back to HTC");
    }
}
void h_player_image(const uint8_t *d) {
    if (d) take_frame(d);
    o_player_image(d);
    if (d && *(const uint32_t *)d == 0) project();
}

// ---- worker: depth of the newest pictures
void save(const Result &r) { // for tools/: one set of pictures with its depth
    char p[200];
    snprintf(p, sizeof p, "%s/set_%06u.raw", kDir, r.set->frame);
    if (FILE *f = fopen(p, "wb")) {
        fwrite(&r.set->ts, 8, 1, f), fwrite(r.set->exposure, 4, 4, f);
        for (auto &i : r.set->img) fwrite(i.data(), 1, i.size(), f);
        fwrite(r.depth->data(), 4, r.depth->size(), f), fclose(f);
    }
}
void worker() {
    pthread_setname_np(pthread_self(), "xrebp-depth");
    setpriority(PRIO_PROCESS, 0, -4);
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int i = 4; i < 7; i++) CPU_SET(i, &set); // the big cores, not the prime one (the compositor's)
    sched_setaffinity(0, sizeof set, &set);
    uint64_t last = 0, said = 0, lit_said = 0;
    int runs = 0, dump = prop_int("debug.passthrough.xrebp.dump", 0), dumping = 0;
    float ms = 0;
    for (;;) {
        IrSetPtr s;
        {
            std::unique_lock<std::mutex> l(g_m);
            g_cv.wait_for(l, std::chrono::milliseconds(300), [&] { return g_latest && g_latest->ts > last; });
            if (g_latest && g_latest->ts > last) s = g_latest;
        }
        if (!s || !active()) {
            std::lock_guard<std::mutex> l(g_m);
            if (!active()) g_result = {}, g_latest.reset(), last = 0;
            continue;
        }
        if (last && s->ts - last < 30000) { usleep(2000); continue; } // 25 to 30 depths a second; the pictures themselves are newer
        if (!g_depth_ready) {
            std::lock_guard<std::mutex> l(g_mesh_m);
            if (g_mesh.empty()) continue;
            g_sight.init(g_calib, g_geo);
            if (!(g_depth_ready = g_depth.init(g_calib, g_geo, g_mesh.data(), g_mesh.size() / 3))) {
                BP_LOGE("depth engine: init failed, staying on stock");
                g_ready = false;
                return;
            }
        }
        double pose[12];
        const bool have = pose_at(s->ts, pose);
        const double dt = last ? (s->ts - last) * 1e-6 : 0.04;
        last = s->ts;
        auto out = std::make_shared<std::vector<float>>();
        if (s->dark && g_record > 0) { // development: what comes in, for night_tool.cpp
            char p[200];
            snprintf(p, sizeof p, "%s/night_%06u.raw", kDir, s->frame);
            if (FILE *f = fopen(p, "wb")) {
                fwrite(&s->ts, 8, 1, f), fwrite(s->exposure, 4, 4, f), fwrite(s->pose, 8, 12, f);
                for (auto &i : s->img) fwrite(i.data(), 1, i.size(), f);
                fclose(f);
            }
            g_record--;
        }
        if (s->dark) { // nobody reads this set's `show` before it is in g_result
            g_sight.process(*std::const_pointer_cast<IrSet>(s));
            if (s->ts - lit_said > 5000000) {
                lit_said = s->ts;
                BP_LOGI("dark: %.1f pictures stacked, noise %.2f gray levels, black %.1f, %.1f ms", g_sight.depth, g_sight.noise, g_sight.black(), g_sight.ms);
            }
        } else
            g_sight.reset();
        const auto &eyes = s->dark ? s->show : s->img;
        if (!g_depth.compute(eyes[0].data(), eyes[1].data(), have ? pose : nullptr, dt, g_mode == kColourIrDepth, *out)) continue;
        Result r{s, out, now_us()};
        {
            std::lock_guard<std::mutex> l(g_m);
            g_result = r;
        }
        const DepthStats &st = g_depth.stats();
        ms += st.match_ms + st.grid_ms, runs++;
        const int d = prop_int("debug.passthrough.xrebp.dump", 0);
        if (d != dump) dump = d, dumping = d % 100;
        if (dumping > 0) dumping--, save(r);
        if (r.made - said > 5000000) {
            char b[PROP_VALUE_MAX];
            snprintf(b, sizeof b, "mode=%d hz=%.0f ms=%.1f known=%d pose=%d", g_mode.load(), said ? runs * 1e6 / (r.made - said) : 0.0, ms / runs, st.known * 100 / st.cells, have);
            // the head's up and forward in the world, as the engine takes them
            BP_LOGI("%s latency=%.0f ms matched=%d%% up=(%.3f %.3f %.3f) fwd=(%.3f %.3f %.3f)", b, (r.made - s->ts) / 1000.0, st.matched * 100 / std::max(1, st.pixels),
                    have ? pose[1] : 0, have ? pose[5] : 0, have ? pose[9] : 0, have ? -pose[2] : 0, have ? -pose[6] : 0, have ? -pose[10] : 0);
            __system_property_set(kStatus, b);
            said = r.made, runs = 0, ms = 0;
        }
    }
}

// ---- what this frame is drawn with; set by the depth call, read by the two draws that follow on the same thread
thread_local IrSetPtr t_set;

void (*o_draw)(GLenum, GLsizei, GLenum, const void *) = nullptr;

// Development: what the renderer has just drawn, both eyes at a quarter of the size (screencap does not see the VR layers)
std::atomic<int> g_shot{0};
void shot() {
    GLint vp[4], rf, df, tex, unit;
    glGetIntegerv(GL_VIEWPORT, vp);
    if (vp[0] == 0) return; // after the second eye only
    g_shot = 0;
    const int w = vp[2] * 2 / 4, h = vp[3] / 4;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rf), glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &df), glGetIntegerv(GL_ACTIVE_TEXTURE, &unit), glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    GLuint t, f;
    glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t), glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    glGenFramebuffers(1, &f), glBindFramebuffer(GL_READ_FRAMEBUFFER, df), glBindFramebuffer(GL_DRAW_FRAMEBUFFER, f);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
    const GLboolean sc = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST), glBlitFramebuffer(0, 0, vp[2] * 2, vp[3], 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    std::vector<uint8_t> px((size_t)w * h * 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, f), glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    if (sc) glEnable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, rf), glBindFramebuffer(GL_DRAW_FRAMEBUFFER, df), glBindTexture(GL_TEXTURE_2D, tex);
    glDeleteFramebuffers(1, &f), glDeleteTextures(1, &t);
    if (FILE *o = fopen((std::string(kDir) + "/shot.raw").c_str(), "wb")) {
        const int hd[2] = {w, h};
        fwrite(hd, 4, 2, o), fwrite(px.data(), 1, px.size(), o), fclose(o);
    }
    BP_LOGI("shot %dx%d mode %d, gl error %x", w, h, g_mode.load(), glGetError());
}

void draw_one(GLenum mode, GLsizei n, GLenum type, const void *at) {
    if (t_set && g_mode == kInfrared && mode == GL_TRIANGLES && type == GL_UNSIGNED_SHORT && !at) {
        GLint prog = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
        IrLook look;
        look.gain = g_gain * 0.01f, look.night = g_night;
        if (look.night) { // dark pictures are brought up, slowly enough not to pump
            thread_local float up = 1;
            const float to = t_set->dark ? 1.0f : std::min(3.5f, 70.0f / std::max(4.0f, t_set->mid)); // NightVision has its own exposure
            up += 0.03f * (std::max(1.0f, to) - up);
            look.gain *= t_set->dark ? 1 : up;
        }
        if (prog && t_set->shown && ir_is_passthrough_program(prog) && ir_draw(prog, n, g_calib, g_geo, *t_set, look, o_draw)) return;
    }
    o_draw(mode, n, type, at);
}
void h_draw(GLenum mode, GLsizei n, GLenum type, const void *at) {
    if (mode == GL_TRIANGLES && type == GL_UNSIGNED_SHORT && !at) g_drawn = now_us(); // the only indexed draws of that library are its passthrough
    draw_one(mode, n, type, at);
    if (g_shot) shot();
}

// ---- the stock functions
using DepthFn = void (*)(void *, std::vector<float> &, unsigned long &, int &);
using InitFn = void (*)(void *, std::vector<unsigned short> &, std::vector<float> &);
using EnableFn = void (*)(void *, bool);
DepthFn o_depth;
InitFn o_init;
EnableFn o_enable;
std::atomic<bool> g_wanted{false}; // whether HTC's code wants its own depth computed
std::atomic<bool> g_paused{false};

// While ours is shown, the stock depth is not computed (8 ms of CPU, 30 times a second); it is back as soon as ours is not.
void pause_stock(void *self, bool pause) {
    if (!o_enable || !g_wanted || g_paused == pause) return;
    g_paused = pause;
    o_enable(self, !pause);
}

// A crash loop is worse than no feature: three starts within two minutes and this one stays stock.
bool too_many_starts() {
    const std::string p = std::string(kDir) + "/starts";
    long t[3] = {0, 0, 0}, now = (long)(now_us() / 1000000);
    if (FILE *f = fopen(p.c_str(), "r")) {
        if (fscanf(f, "%ld %ld %ld", t, t + 1, t + 2) < 1) t[0] = 0;
        fclose(f);
    }
    if (FILE *f = fopen(p.c_str(), "w")) fprintf(f, "%ld %ld %ld\n", now, t[0], t[1]), fclose(f);
    return t[1] && now >= t[1] && now - t[1] < 120 && prop_int("debug.passthrough.xrebp.dev", 0) == 0;
}

void setup() {
    pthread_setname_np(pthread_self(), "xrebp");
    mkdir(kDir, 0700);
    if (too_many_starts()) {
        BP_LOGE("the service restarted three times within two minutes: stock passthrough until the next start");
        __system_property_set(kStatus, "safety");
        return;
    }
    ElfImage horusd;
    for (int i = 0; i < 600 && !(horusd = elf_find("libhorusd.so")).ok(); i++) usleep(100000);
    if (!calib_load(g_calib)) return;
    g_geo.set(g_calib);
    calib_dump(g_calib, (std::string(kDir) + "/calib.bin").c_str());
    g_get_pose = (void (*)(int, void *))elf_sym(horusd, "_Z15horusd_get_poseiP11HorusPose_t");
    // the originals first: a hook must never run without its way back
    o_player_image = (void (*)(const uint8_t *))elf_sym(horusd, "_Z21player_image_callbackPK20hd_hmd_cam_data_type");
    o_draw = glDrawElements;
    void *was = nullptr;
    const int a = o_player_image ? elf_hook_import(horusd, "_Z21player_image_callbackPK20hd_hmd_cam_data_type", (void *)h_player_image, &was) : 0;
    const int b = elf_hook_import(elf_find("libdefish_eya_jni.so"), "glDrawElements", (void *)h_draw, &was);
    o_light = (LightFn)elf_sym(horusd, "_Z23camera_set_struct_lightPcjii");
    o_concierge = (void *(*)())elf_sym(horusd, "_ZN14HorusConcierge11GetInstanceEv");
    o_camera_fps = (int (*)(void *))elf_sym(horusd, "_ZN14HorusConcierge14get_camera_fpsEv");
    if (!o_concierge || !o_camera_fps || elf_hook_import(horusd, "_Z23camera_set_struct_lightPcjii", (void *)h_light, &was) != 1) o_light = nullptr;
    BP_LOGI("hooks: camera %d, draw %d, pose %d, projector %d", a, b, g_get_pose != nullptr, o_light != nullptr);
    if (a != 1 || b != 1) return;
    g_ready = true;
    std::thread(worker).detach();
    int recs = prop_int("debug.passthrough.xrebp.rec", 0);
    int shots = prop_int("debug.passthrough.xrebp.shot", 0), raws = prop_int("debug.passthrough.xrebp.raw", 0);
    for (int was_mode = -1;; usleep(400000)) {
        const int k = prop_int("debug.passthrough.xrebp.shot", 0);
        if (k != shots) shots = k, g_shot = 1;
        if (const int r = prop_int("debug.passthrough.xrebp.rec", 0); r != recs) recs = r, g_record = 40;
        const int rd = prop_int("debug.passthrough.xrebp.raw", 0);
        g_fake_leds = prop_int("debug.passthrough.xrebp.leds", 0), g_fake_dark = prop_int("debug.passthrough.xrebp.dark", 0);
        if (rd != raws) raws = rd, g_rawdump = rd % 10 == 7 ? 40 : 6, g_rawlit = rd % 10 == 7;
        const int m = prop_int(kPropMode, 0);
        g_gain = std::max(20, std::min(400, prop_int(kPropGain, 100))), g_night = prop_int(kPropNight, 0);
        if (m != was_mode) {
            BP_LOGI("mode %d", m);
            g_mode = m == kInfrared || m == kColourIrDepth ? m : kStock;
            if (g_mode == kStock) __system_property_set(kStatus, "mode=0");
            was_mode = m;
        }
    }
}
} // namespace

EXPORT void bp_depth(void *self, std::vector<float> &v, unsigned long &ts, int &st) __asm__("_ZN6htrack14PassThroughApi19getPassthroughDepthERNSt6__ndk16vectorIfNS1_9allocatorIfEEEERmRNS_11DepthStatusE");
EXPORT void bp_depth(void *self, std::vector<float> &v, unsigned long &ts, int &st) {
    o_depth(self, v, ts, st);
    t_set.reset();
    if (g_mode == kStock || !g_ready) return pause_stock(self, false);
    IrSetPtr set;
    DepthPtr depth;
    uint64_t dts = 0;
    {
        std::lock_guard<std::mutex> l(g_m);
        if (g_result.depth) depth = g_result.depth, dts = g_result.set->ts, set = g_mode == kInfrared && g_latest && !g_latest->dark ? g_latest : g_result.set;
    }
    if (!depth || depth->size() != v.size() || now_us() - dts > 400000) return pause_stock(self, false); // nothing recent: this frame stays stock
    memcpy(v.data(), depth->data(), v.size() * sizeof(float));
    ts = set->ts; // the renderer turns the mesh from here to the head's pose at display
    st = 0;
    t_set = set;
    pause_stock(self, true);
}
EXPORT void bp_enable(void *self, bool on) __asm__("_ZN6htrack14PassThroughApi22enablePassthroughDepthEb");
EXPORT void bp_enable(void *self, bool on) {
    g_wanted = on, g_paused = false;
    o_enable(self, on);
}
EXPORT void bp_init(void *self, std::vector<unsigned short> &idx, std::vector<float> &pos) __asm__("_ZN6htrack14PassThroughApi22getPassthroughInitDataERNSt6__ndk16vectorItNS1_9allocatorItEEEERNS2_IfNS3_IfEEEE");
EXPORT void bp_init(void *self, std::vector<unsigned short> &idx, std::vector<float> &pos) {
    o_init(self, idx, pos);
    std::lock_guard<std::mutex> l(g_mesh_m);
    if (g_mesh.empty()) g_mesh = pos;
}

__attribute__((constructor)) static void start() {
    const ElfImage stock = elf_find("libscene_ap0.so");
    o_depth = (DepthFn)elf_sym(stock, "_ZN6htrack14PassThroughApi19getPassthroughDepthERNSt6__ndk16vectorIfNS1_9allocatorIfEEEERmRNS_11DepthStatusE");
    o_init = (InitFn)elf_sym(stock, "_ZN6htrack14PassThroughApi22getPassthroughInitDataERNSt6__ndk16vectorItNS1_9allocatorItEEEERNS2_IfNS3_IfEEEE");
    o_enable = (EnableFn)elf_sym(stock, "_ZN6htrack14PassThroughApi22enablePassthroughDepthEb");
    BP_LOGI("loaded, stock functions %d %d %d", o_depth != nullptr, o_init != nullptr, o_enable != nullptr);
    std::thread(setup).detach();
}

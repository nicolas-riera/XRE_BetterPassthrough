// Development probe: loads in place of libscene_api.so, records what the stock pipeline sees. Not part of the release build.
#include <stdio.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <GLES3/gl32.h>
#include <unistd.h>
#include <GLES2/gl2ext.h>

#include "calib.h"
#include "elfhook.h"
#include "log.h"

#define EXPORT extern "C" __attribute__((visibility("default")))
static const char *kDir = "/data/user_de/0/com.htc.vr.device.ser/files/xrebp";
static std::atomic<int> g_dump{0};
static std::atomic<uint32_t> g_seen[8];
static void (*o_player_image)(const uint8_t *);

static bool readable(const void *p, size_t n) { // through a pipe: never faults
    int fd[2];
    if (pipe(fd)) return false;
    bool ok = true;
    for (size_t i = 0; ok && i < n; i += 4096) { char c; ok = write(fd[1], (const char *)p + i, 1) == 1 && read(fd[0], &c, 1) == 1; }
    ok = ok && write(fd[1], (const char *)p + n - 1, 1) == 1;
    close(fd[0]), close(fd[1]);
    return ok;
}

static void h_player_image(const uint8_t *d) {
    if (d) {
        const uint32_t cam = *(const uint32_t *)d;
        const uint32_t k = cam < 8 ? g_seen[cam]++ : 0;
        if (cam < 8 && k % 1500 < 3) {
            char s[400]; int o = 0;
            for (int i = 0; i < 0x68; i += 4) o += snprintf(s + o, sizeof s - o, "%x ", *(const uint32_t *)(d + i));
            BP_LOGI("img cam %u #%u: %s", cam, k, s);
        }
        const int want = g_dump.load();
        if (want > 0 && cam < 4) {
            const uint8_t *img = *(const uint8_t *const *)(d + 8);
            const uint32_t frame = *(const uint32_t *)(d + 4);
            if (img && readable(img, 640 * 480)) {
                char p[256];
                snprintf(p, sizeof p, "%s/cam%u_%06u.raw", kDir, cam, frame);
                if (FILE *f = fopen(p, "wb")) { fwrite(d, 1, 0x68, f), fwrite(img, 1, 640 * 480, f), fclose(f); }
                if (cam == 3) g_dump--;
            }
        }
    }
    o_player_image(d);
}

// getPassthroughDepth(vector<float>&, ulong&, DepthStatus&)
using DepthFn = void (*)(void *, std::vector<float> &, unsigned long &, int &);
using InitFn = void (*)(void *, std::vector<unsigned short> &, std::vector<float> &);
static DepthFn o_depth;
static InitFn o_init;

EXPORT void bp_depth(void *self, std::vector<float> &v, unsigned long &ts, int &st) __asm__("_ZN6htrack14PassThroughApi19getPassthroughDepthERNSt6__ndk16vectorIfNS1_9allocatorIfEEEERmRNS_11DepthStatusE");
EXPORT void bp_depth(void *self, std::vector<float> &v, unsigned long &ts, int &st) {
    o_depth(self, v, ts, st);
    static uint32_t n;
    static unsigned long last;
    if (n++ % 900 == 0) {
        timespec a; clock_gettime(CLOCK_MONOTONIC, &a);
        BP_LOGI("depth #%u: n=%zu ts=%lu status=%d now=%ld us", n, v.size(), ts, st, a.tv_sec * 1000000L + a.tv_nsec / 1000);
    }
    if (g_dump > 0 && ts != last) {
        char p[256];
        snprintf(p, sizeof p, "%s/depth_%lu.raw", kDir, ts);
        if (FILE *f = fopen(p, "wb")) { fwrite(v.data(), 4, v.size(), f), fclose(f); }
    }
    last = ts;
}
EXPORT void bp_init(void *self, std::vector<unsigned short> &idx, std::vector<float> &pos) __asm__("_ZN6htrack14PassThroughApi22getPassthroughInitDataERNSt6__ndk16vectorItNS1_9allocatorItEEEERNS2_IfNS3_IfEEEE");
EXPORT void bp_init(void *self, std::vector<unsigned short> &idx, std::vector<float> &pos) {
    o_init(self, idx, pos);
    BP_LOGI("unit mesh: %zu indices, %zu floats", idx.size(), pos.size());
    if (FILE *f = fopen((std::string(kDir) + "/mesh.raw").c_str(), "wb")) {
        const uint32_t h[2] = {(uint32_t)idx.size(), (uint32_t)pos.size()};
        fwrite(h, 4, 2, f), fwrite(idx.data(), 2, idx.size(), f), fwrite(pos.data(), 4, pos.size(), f), fclose(f);
    }
}

static void dump_gl(GLint prog) { // shader sources, and the rectification map sampled on a 64 x 64 grid
    GLuint sh[4]; GLsizei ns = 0;
    glGetAttachedShaders(prog, 4, &ns, sh);
    BP_LOGI("attached shaders %d", ns);
    for (int i = 0; i < ns; i++) {
        std::vector<char> b(20000);
        glGetShaderSource(sh[i], b.size(), nullptr, b.data());
        if (FILE *f = fopen((std::string(kDir) + "/shader" + std::to_string(i) + ".glsl").c_str(), "wb")) fputs(b.data(), f), fclose(f);
    }
    GLint act, tex, ofbo, rfbo, ovp[4], vao, buf;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &act), glActiveTexture(GL_TEXTURE0), glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    GLint tw = 0, th = 0, tf = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &tw), glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &th), glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &tf);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &ofbo), glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rfbo), glGetIntegerv(GL_VIEWPORT, ovp), glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao), glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buf);
    auto mk = [](GLenum t, const char *src) { GLuint s = glCreateShader(t); glShaderSource(s, 1, &src, nullptr); glCompileShader(s); return s; };
    GLuint p = glCreateProgram();
    glAttachShader(p, mk(GL_VERTEX_SHADER, "#version 310 es\nout vec2 uv; void main(){ vec2 q=vec2(float((gl_VertexID&1)<<2)-1.0,float((gl_VertexID&2)<<1)-1.0); uv=q*0.5+0.5; gl_Position=vec4(q,0,1);} "));
    glAttachShader(p, mk(GL_FRAGMENT_SHADER, "#version 310 es\nprecision highp float; layout(binding=0) uniform highp sampler2D t; in vec2 uv; out vec4 o; void main(){ o=vec4(texture(t,uv).rgb,1);} "));
    glLinkProgram(p);
    GLuint t2, fb, va; glGenTextures(1, &t2), glActiveTexture(GL_TEXTURE1); GLint t1; glGetIntegerv(GL_TEXTURE_BINDING_2D, &t1); glBindTexture(GL_TEXTURE_2D, t2), glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, 64, 64);
    glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t2, 0);
    glGenVertexArrays(1, &va), glBindVertexArray(va), glUseProgram(p), glViewport(0, 0, 64, 64);
    const GLenum caps[] = {GL_CULL_FACE, GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_BLEND, GL_RASTERIZER_DISCARD};
    GLboolean was[6]; for (int i = 0; i < 6; i++) was[i] = glIsEnabled(caps[i]), glDisable(caps[i]);
    GLint lk = 0, fn = 0; glGetProgramiv(p, GL_LINK_STATUS, &lk); glActiveTexture(GL_TEXTURE0); glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &fn);
    BP_LOGI("caps cull %d scissor %d depth %d stencil %d blend %d discard %d link %d minfilter %x", was[0], was[1], was[2], was[3], was[4], was[5], lk, fn);
    glClearColor(0, 0, 0, 0.5f), glClear(GL_COLOR_BUFFER_BIT), glDrawArrays(GL_TRIANGLES, 0, 3);
    for (int i = 0; i < 6; i++) if (was[i]) glEnable(caps[i]);
    glActiveTexture(GL_TEXTURE1);
    std::vector<float> px(64 * 64 * 4); glReadPixels(0, 0, 64, 64, GL_RGBA, GL_FLOAT, px.data());
    BP_LOGI("rectifyMap %dx%d fmt %x, fbo %x err %x", tw, th, tf, glCheckFramebufferStatus(GL_FRAMEBUFFER), glGetError());
    if (FILE *f = fopen((std::string(kDir) + "/rectify.raw").c_str(), "wb")) fwrite(px.data(), 4, px.size(), f), fclose(f);
    glBindTexture(GL_TEXTURE_2D, t1), glActiveTexture(act), glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ofbo), glBindFramebuffer(GL_READ_FRAMEBUFFER, rfbo), glViewport(ovp[0], ovp[1], ovp[2], ovp[3]), glBindVertexArray(vao), glBindBuffer(GL_ARRAY_BUFFER, buf), glUseProgram(prog);
    glDeleteTextures(1, &t2), glDeleteFramebuffers(1, &fb), glDeleteVertexArrays(1, &va), glDeleteProgram(p);
}
static void (*o_draw)(GLenum, GLsizei, GLenum, const void *);
static void h_draw(GLenum m, GLsizei n, GLenum t, const void *p) {
    static int k;
    GLint prog = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
    if (k == 10) dump_gl(prog);
    if (k++ % 2000 < 4) {
        GLint vp[4], cnt = 0, fbo = 0, tex = 0, blend = 0;
        glGetIntegerv(GL_VIEWPORT, vp), glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo), glGetProgramiv(prog, GL_ACTIVE_UNIFORMS, &cnt), glGetIntegerv(GL_BLEND, &blend);
        BP_LOGI("draw #%d prog %d n=%d type %x vp %d %d %d %d fbo %d blend %d uniforms %d", k, prog, n, t, vp[0], vp[1], vp[2], vp[3], fbo, blend, cnt);
        for (int i = 0; i < cnt; i++) {
            char name[64]; GLint sz; GLenum ty; float v[16] = {0};
            glGetActiveUniform(prog, i, 64, nullptr, &sz, &ty, name);
            const GLint loc = glGetUniformLocation(prog, name);
            if (ty == GL_FLOAT_MAT4 || ty == GL_FLOAT || ty == GL_FLOAT_VEC3) {
                glGetUniformfv(prog, loc, v);
                char b[300]; int o = 0;
                for (int j = 0; j < (ty == GL_FLOAT ? 1 : ty == GL_FLOAT_VEC3 ? 3 : 16); j++) o += snprintf(b + o, sizeof b - o, "%.4f ", v[j]);
                BP_LOGI("  %s @%d = %s", name, loc, b);
            } else {
                GLint unit = 0, act; glGetUniformiv(prog, loc, &unit), glGetIntegerv(GL_ACTIVE_TEXTURE, &act), glActiveTexture(GL_TEXTURE0 + unit);
                glGetIntegerv(ty == GL_SAMPLER_2D ? GL_TEXTURE_BINDING_2D : GL_TEXTURE_BINDING_EXTERNAL_OES, &tex);
                glActiveTexture(act);
                BP_LOGI("  %s @%d type %x unit %d tex %d", name, loc, ty, unit, tex);
            }
        }
    }
    o_draw(m, n, t, p);
}

static int prop_int(const char *n, int def) {
    char b[PROP_VALUE_MAX] = {0};
    return __system_property_get(n, b) > 0 ? atoi(b) : def;
}

__attribute__((constructor)) static void start() {
    const ElfImage stock = elf_find("libscene_ap0.so");
    o_depth = (DepthFn)elf_sym(stock, "_ZN6htrack14PassThroughApi19getPassthroughDepthERNSt6__ndk16vectorIfNS1_9allocatorIfEEEERmRNS_11DepthStatusE");
    o_init = (InitFn)elf_sym(stock, "_ZN6htrack14PassThroughApi22getPassthroughInitDataERNSt6__ndk16vectorItNS1_9allocatorItEEEERNS2_IfNS3_IfEEEE");
    BP_LOGI("probe loaded, stock %s depth %p init %p", stock.path ? stock.path : "?", (void *)o_depth, (void *)o_init);
    if (!o_depth || !o_init) return; // the linker would not have bound them either; nothing to do
    std::thread([] {
        mkdir(kDir, 0700);
        for (int i = 0; i < 300; i++, usleep(200000)) {
            const ElfImage h = elf_find("libhorusd.so");
            if (!h.ok()) continue;
            const int n = elf_hook_import(h, "_Z21player_image_callbackPK20hd_hmd_cam_data_type", (void *)h_player_image, (void **)&o_player_image);
            const int k = elf_hook_import(elf_find("libdefish_eya_jni.so"), "glDrawElements", (void *)h_draw, (void **)&o_draw);
            BP_LOGI("player_image_callback: %d slots, glDrawElements %d", n, k);
            break;
        }
        static Calib c;
        if (calib_load(c)) calib_dump(c, (std::string(kDir) + "/calib.bin").c_str());
        if (auto gp = (void (*)(int, void *))elf_sym(elf_find("libhorusd.so"), "_Z15horusd_get_poseiP11HorusPose_t")) {
            static uint8_t buf[0x2000];
            sleep(12);
            for (int k = 0; k < 5; k++, usleep(500000)) {
                timespec a; clock_gettime(CLOCK_MONOTONIC, &a);
                gp(0, buf);
                BP_LOGI("pose now=%ld us", a.tv_sec * 1000000L + a.tv_nsec / 1000);
                for (int r = 0; r < 0x140; r += 0x40) {
                    char b[600]; int o = 0;
                    for (int i = 0; i < 0x40; i += 4) o += snprintf(b + o, sizeof b - o, "%x/%.4g ", *(uint32_t *)(buf + r + i), *(float *)(buf + r + i));
                    BP_LOGI("pose+%x: %s", r, b);
                }
            }
        }
        int last = prop_int("debug.passthrough.xrebp.dump", 0);
        for (;; usleep(300000)) {
            const int v = prop_int("debug.passthrough.xrebp.dump", 0);
            if (v != last && v > 0) g_dump = v % 100;
            last = v;
        }
    }).detach();
}

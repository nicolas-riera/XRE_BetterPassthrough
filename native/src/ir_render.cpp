#include "ir_render.h"

#include <EGL/egl.h>
#include <GLES3/gl32.h>
#include <math.h>
#include <string.h>
#include <time.h>

#include <map>
#include <vector>

#include "log.h"

namespace {
uint64_t now_us() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000ull + t.tv_nsec / 1000;
}
// Everything about the lenses is worked out per vertex, as HTC's own shader does: over the 1.7 degrees between two of them a lens is as
// good as straight. A display pixel then costs one texture read (two to four where cameras blend); per pixel, this same work took a
// quarter of the GPU and the headset's menus stuttered.
const char *kVert = R"(#version 310 es
precision highp float;
layout(location = 0) in vec3 v3Position;
layout(location = 1) in float fDepth;
layout(location = 0) uniform mat4 pro;
layout(location = 1) uniform mat4 e2c;
layout(location = 2) uniform mat4 pose;
layout(location = 3) uniform mat4 cam[4];   // mesh frame -> camera
layout(location = 7) uniform int eye;
layout(binding = 8) uniform highp sampler2DArray lens;    // direction -> picture coordinates
layout(location = 10) uniform mat4 before;  // this mesh frame -> that of the pictures before
layout(location = 11) uniform float fade;   // 1 = these pictures alone
out highp vec4 uv01;
out highp vec4 uv23;
out mediump vec4 weight;
out highp vec4 old01;
out highp vec4 old23;
out mediump vec4 oldWeight;
vec2 look_(int i, vec3 d, out float w) {
    float r = length(d.xy), th = atan(r, d.z);
    vec2 g = d.xy * (r > 1e-5 ? min(th, 1.44) / r : 0.0) / 1.5;
    vec2 uv = textureLod(lens, vec3((g * 0.5 + 0.5) * (128.0 / 129.0) + 0.5 / 129.0, float(i)), 0.0).rg;
    vec2 e = min(uv, 1.0 - uv) * vec2(640.0, 480.0);
    w = smoothstep(4.0, 44.0, min(e.x, e.y)) * smoothstep(1.36, 1.2, th);
    return uv;
}
void place(vec4 p, out vec4 a, out vec4 b, out vec4 o) {
    vec2 uv[4];
    float w[4];
    for (int i = 0; i < 4; i++) uv[i] = look_(i, (cam[i] * p).xyz, w[i]);
    // each eye takes the front camera of its own side; where that one sees nothing, the other front one, then the side cameras
    int order[4] = int[4](eye, 1 - eye, 2 + eye, 3 - eye);
    float left = 1.0;
    o = vec4(0.0);
    for (int k = 0; k < 4; k++) {
        int i = order[k];
        o[i] = w[i] * left;
        left -= o[i];
    }
    a = vec4(uv[0], uv[1]), b = vec4(uv[2], uv[3]);
}
void main() {
    vec4 p = vec4(v3Position * fDepth, 1.0);
    place(p, uv01, uv23, weight);
    if (fade < 1.0) place(before * p, old01, old23, oldWeight);
    else old01 = uv01, old23 = uv23, oldWeight = weight;
    gl_Position = pro * e2c * pose * vec4(p.x, -p.y, -p.z, 1.0);
}
)";
const char *kFrag = R"(#version 310 es
precision mediump float;
in highp vec4 uv01;
in highp vec4 uv23;
in mediump vec4 weight;
in highp vec4 old01;
in highp vec4 old23;
in mediump vec4 oldWeight;
layout(location = 8) uniform vec4 gain;
layout(location = 9) uniform vec4 look;     // gamma, black level, -, alpha
layout(location = 11) uniform highp float fade;
layout(binding = 9) uniform mediump sampler2DArray pics;
layout(binding = 10) uniform mediump sampler2DArray last;
out vec4 oColor;
float all_(mediump sampler2DArray t, vec4 a, vec4 b, vec4 w) {
    float v = 0.0;
    if (w.x > 0.004) v += w.x * gain.x * max(textureLod(t, vec3(a.xy, 0.0), 0.0).r - look.y, 0.0);
    if (w.y > 0.004) v += w.y * gain.y * max(textureLod(t, vec3(a.zw, 1.0), 0.0).r - look.y, 0.0);
    if (w.z > 0.004) v += w.z * gain.z * max(textureLod(t, vec3(b.xy, 2.0), 0.0).r - look.y, 0.0);
    if (w.w > 0.004) v += w.w * gain.w * max(textureLod(t, vec3(b.zw, 3.0), 0.0).r - look.y, 0.0);
    return v;
}
void main() {
    float v = all_(pics, uv01, uv23, weight);
    if (fade < 1.0) v = mix(all_(last, old01, old23, oldWeight), v, fade);
    oColor = vec4(vec3(pow(min(v, 1.0), look.x)), look.w);
}
)";

struct Ctx {
    GLuint prog = 0, lens = 0, pics[3] = {0, 0, 0}; // three in turn: the GPU may still be reading the last ones
    int turn = 0;
    uint64_t shown = 0;
    // the pictures before the ones shown: in the dark new ones come with the projector's flashes only, and fade in over the time between two
    uint64_t since = 0, gap = 0;
    float before[16];
    double pose[12];
    bool posed = false, dark = false;
    bool failed = false;
};
Ctx &ctx() {
    thread_local std::map<EGLContext, Ctx> all;
    return all[eglGetCurrentContext()];
}
GLuint shader(GLenum type, const char *src) {
    const GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr), glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char b[1000] = {0};
        glGetShaderInfoLog(s, sizeof b, nullptr, b);
        BP_LOGE("shader: %s", b);
    }
    return s;
}
bool create(Ctx &c, const Calib &k) {
    const GLuint v = shader(GL_VERTEX_SHADER, kVert), f = shader(GL_FRAGMENT_SHADER, kFrag);
    c.prog = glCreateProgram();
    glAttachShader(c.prog, v), glAttachShader(c.prog, f), glLinkProgram(c.prog);
    glDeleteShader(v), glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(c.prog, GL_LINK_STATUS, &ok);
    if (!ok) return false;
    const int N = CamModel::N;
    GLint pbo = 0, align = 4;
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo), glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0), glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glGenTextures(1, &c.lens), glActiveTexture(GL_TEXTURE8), glBindTexture(GL_TEXTURE_2D_ARRAY, c.lens);
    glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RG16F, N, N, 4);
    std::vector<float> uv((size_t)N * N * 2);
    for (int i = 0; i < 4; i++) {
        for (size_t j = 0; j < uv.size(); j++) {
            const float p = k.cam[i].uv[j];
            // pixel centres; what the lens does not reach is far outside the picture
            uv[j] = std::isnan(p) ? -4.0f : std::max(-4.0f, std::min(5.0f, (p + 0.5f) / (j & 1 ? kIrH : kIrW)));
        }
        glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, N, N, 1, GL_RG, GL_FLOAT, uv.data());
    }
    glGenTextures(3, c.pics), glActiveTexture(GL_TEXTURE9);
    for (GLuint t : c.pics) glBindTexture(GL_TEXTURE_2D_ARRAY, t), glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_R8, kIrW, kIrH, 4);
    for (int i = 0; i < 4; i++) {
        glBindTexture(GL_TEXTURE_2D_ARRAY, i < 3 ? c.pics[i] : c.lens);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR), glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE), glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo), glPixelStorei(GL_UNPACK_ALIGNMENT, align);
    BP_LOGI("infrared renderer ready, gl error %x", glGetError());
    return true;
}
} // namespace

bool ir_is_passthrough_program(int program) {
    return glGetUniformLocation(program, "depthWeight") == 8 && glGetUniformLocation(program, "relat") == 3 && glGetUniformLocation(program, "e2c") == 1;
}

bool ir_draw(int program, int count, const Calib &calib, const IrGeometry &geo, const IrSet &set, const IrLook &look,
             void (*draw)(unsigned, int, unsigned, const void *)) {
    Ctx &c = ctx();
    // A new context may have the address of a dead one, whose objects are gone with it
    if (c.prog && (!glIsProgram(c.prog) || glGetUniformLocation(c.prog, "look") != 9)) c = Ctx();
    if (c.failed) return false;
    GLint unit = GL_TEXTURE0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
    if (!c.prog && !create(c, calib)) {
        c.failed = true;
        glActiveTexture(unit);
        return false;
    }
    float pro[16], e2c[16], pose[16], alpha = 1, ratio = 1;
    glGetUniformfv(program, 0, pro), glGetUniformfv(program, 1, e2c), glGetUniformfv(program, 2, pose);
    glGetUniformfv(program, 6, &alpha), glGetUniformfv(program, 7, &ratio);

    glActiveTexture(GL_TEXTURE8), glBindTexture(GL_TEXTURE_2D_ARRAY, c.lens);
    glActiveTexture(GL_TEXTURE9);
    if (c.shown != set.ts) {
        c.gap = 0;
        if (c.dark && set.dark && c.posed && set.posed && set.ts > c.shown && set.ts - c.shown < 400000) {
            c.gap = 70000, c.since = now_us(); // short: over the whole time between two flashes, a moving hand showed twice
            // before^-1 * now, in the mesh frame (y and z the other way round)
            for (int r = 0; r < 3; r++) {
                for (int k = 0; k < 4; k++) {
                    double v = 0;
                    if (k < 3) // the turn only, as NightVision does
                        for (int j = 0; j < 3; j++) v += c.pose[j * 4 + r] * set.pose[j * 4 + k];
                    c.before[k * 4 + r] = (float)((r ? -1 : 1) * (k == 1 || k == 2 ? -1 : 1) * v);
                }
            }
            c.before[3] = c.before[7] = c.before[11] = 0, c.before[15] = 1;
        }
        memcpy(c.pose, set.pose, sizeof c.pose), c.posed = set.posed, c.dark = set.dark;
        glActiveTexture(GL_TEXTURE10), glBindTexture(GL_TEXTURE_2D_ARRAY, c.pics[c.turn]), glActiveTexture(GL_TEXTURE9);
        c.turn = (c.turn + 1) % 3;
    } else {
        glActiveTexture(GL_TEXTURE10), glBindTexture(GL_TEXTURE_2D_ARRAY, c.pics[(c.turn + 2) % 3]), glActiveTexture(GL_TEXTURE9);
    }
    glBindTexture(GL_TEXTURE_2D_ARRAY, c.pics[c.turn]);
    if (c.shown != set.ts) {
        GLint pbo = 0, align = 4;
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo), glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0), glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (int i = 0; i < 4; i++)
            glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, kIrW, kIrH, 1, GL_RED, GL_UNSIGNED_BYTE, set.show[i].data());
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo), glPixelStorei(GL_UNPACK_ALIGNMENT, align);
        c.shown = set.ts;
    }
    float cam[4][16], gain[4];
    for (int i = 0; i < 4; i++) {
        const CamPose &p = geo.cam[i];
        for (int col = 0; col < 3; col++) {
            for (int r = 0; r < 3; r++) cam[i][col * 4 + r] = (float)p.R[r * 3 + col];
            cam[i][col * 4 + 3] = 0;
        }
        for (int r = 0; r < 3; r++) cam[i][12 + r] = -(float)(p.R[r * 3] * p.c[0] + p.R[r * 3 + 1] * p.c[1] + p.R[r * 3 + 2] * p.c[2]);
        cam[i][15] = 1;
        const float even = set.exposure[i] > 0 ? set.exposure[0] / set.exposure[i] : 1;
        gain[i] = look.gain * ratio * std::max(0.5f, std::min(2.0f, even));
    }
    glUseProgram(c.prog);
    glUniformMatrix4fv(0, 1, GL_FALSE, pro), glUniformMatrix4fv(1, 1, GL_FALSE, e2c), glUniformMatrix4fv(2, 1, GL_FALSE, pose);
    glUniformMatrix4fv(3, 4, GL_FALSE, &cam[0][0]);
    glUniform1i(7, e2c[12] >= 0 ? 0 : 1); // the left eye is at -x: its translation is positive
    glUniform4fv(8, 1, gain);
    glUniform4f(9, look.night ? 0.55f : 0.65f, look.black, 0, alpha);
    const float fade = c.gap ? std::min(1.0f, (float)(now_us() - c.since) / (float)c.gap) : 1.0f;
    glUniform1f(11, fade);
    if (fade < 1) glUniformMatrix4fv(10, 1, GL_FALSE, c.before);
    draw(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, nullptr);
    glUseProgram(program), glActiveTexture(unit);
    return true;
}

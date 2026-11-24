#!/usr/bin/env python3
"""Regenerate the FSR 1.0 (EASU + RCAS) and bilinear-scale SPIR-V word arrays
embedded in android/app/src/main/cpp/se64_present_ahb_driver64.h.

usage: present_ahb_fsr_spirv64.py [--check]
Requires glslc (and optionally spirv-val) on PATH.
MIT-licensed clean-room GLSL 450 implementation of AMD FidelityFX FSR 1.0
EASU (12-tap directional Lanczos-2 with anti-ringing clamp) and RCAS (5-tap
robust contrast-adaptive sharpening with noise suppression), combined with
integer affine pre-rotation (rot = 0 / 90 / 270)."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile

EASU_FS = """#version 450
#extension GL_EXT_samplerless_texture_functions : require
layout(set = 0, binding = 0) uniform texture2D src;
layout(push_constant) uniform P {
    ivec4 rot_a;
    ivec4 rot_b;
    vec4  scale;
} pc;
layout(location = 0) out vec4 o;

float easuLuma(vec3 c) {
    return c.b * 0.5 + (c.r * 0.5 + c.g);
}

void easuSet(inout vec2 dir, inout float len, vec2 pp, bool biS, bool biT, bool biU, bool biV,
             float lA, float lB, float lC, float lD, float lE) {
    float w = 0.0;
    if (biS) w = (1.0 - pp.x) * (1.0 - pp.y);
    if (biT) w =        pp.x  * (1.0 - pp.y);
    if (biU) w = (1.0 - pp.x) *        pp.y;
    if (biV) w =        pp.x  *        pp.y;
    float dc = lD - lC;
    float cb = lC - lB;
    float lenX = max(abs(dc), abs(cb));
    float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = clamp(abs(dirX) / max(lenX, 1e-6), 0.0, 1.0);
    lenX *= lenX;
    len += lenX * w;
    float ec = lE - lC;
    float ca = lC - lA;
    float lenY = max(abs(ec), abs(ca));
    float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = clamp(abs(dirY) / max(lenY, 1e-6), 0.0, 1.0);
    lenY *= lenY;
    len += lenY * w;
}

void easuTap(inout vec3 aC, inout float aW, vec2 off, vec2 dir, vec2 len2, float lob, float clp, vec3 c) {
    vec2 v;
    v.x = (off.x * ( dir.x)) + (off.y * dir.y);
    v.y = (off.x * (-dir.y)) + (off.y * dir.x);
    v *= len2;
    float d2 = min(v.x * v.x + v.y * v.y, clp);
    float wB = (2.0 / 5.0) * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = (25.0 / 16.0) * wB - (25.0 / 16.0 - 1.0);
    float w = wB * wA;
    aC += c * w;
    aW += w;
}

void main() {
    ivec2 d = ivec2(gl_FragCoord.xy);
    ivec2 p = ivec2(pc.rot_a.x * d.x + pc.rot_a.y * d.y + pc.rot_a.z,
                    pc.rot_b.x * d.x + pc.rot_b.y * d.y + pc.rot_b.z);
    ivec2 smax = ivec2(pc.rot_a.w, pc.rot_b.w);
    vec2 pp = (vec2(p) + 0.5) * pc.scale.xy - 0.5;
    vec2 fp_f = floor(pp);
    ivec2 fp = ivec2(fp_f);
    vec2 fxy = pp - fp_f;

    vec4 b   = texelFetch(src, clamp(fp + ivec2( 0, -1), ivec2(0), smax), 0);
    vec4 c   = texelFetch(src, clamp(fp + ivec2( 1, -1), ivec2(0), smax), 0);
    vec4 e   = texelFetch(src, clamp(fp + ivec2(-1,  0), ivec2(0), smax), 0);
    vec4 f   = texelFetch(src, clamp(fp + ivec2( 0,  0), ivec2(0), smax), 0);
    vec4 g   = texelFetch(src, clamp(fp + ivec2( 1,  0), ivec2(0), smax), 0);
    vec4 h   = texelFetch(src, clamp(fp + ivec2( 2,  0), ivec2(0), smax), 0);
    vec4 i   = texelFetch(src, clamp(fp + ivec2(-1,  1), ivec2(0), smax), 0);
    vec4 j   = texelFetch(src, clamp(fp + ivec2( 0,  1), ivec2(0), smax), 0);
    vec4 k   = texelFetch(src, clamp(fp + ivec2( 1,  1), ivec2(0), smax), 0);
    vec4 l   = texelFetch(src, clamp(fp + ivec2( 2,  1), ivec2(0), smax), 0);
    vec4 n   = texelFetch(src, clamp(fp + ivec2( 0,  2), ivec2(0), smax), 0);
    vec4 o_t = texelFetch(src, clamp(fp + ivec2( 1,  2), ivec2(0), smax), 0);

    float bL = easuLuma(b.rgb), cL = easuLuma(c.rgb);
    float eL = easuLuma(e.rgb), fL = easuLuma(f.rgb), gL = easuLuma(g.rgb), hL = easuLuma(h.rgb);
    float iL = easuLuma(i.rgb), jL = easuLuma(j.rgb), kL = easuLuma(k.rgb), lL = easuLuma(l.rgb);
    float nL = easuLuma(n.rgb), oL = easuLuma(o_t.rgb);

    vec2 dir = vec2(0.0);
    float len = 0.0;
    easuSet(dir, len, fxy, true,  false, false, false, bL, eL, fL, gL, jL);
    easuSet(dir, len, fxy, false, true,  false, false, cL, fL, gL, hL, kL);
    easuSet(dir, len, fxy, false, false, true,  false, fL, iL, jL, kL, nL);
    easuSet(dir, len, fxy, false, false, false, true,  gL, jL, kL, lL, oL);

    float dir2 = dot(dir, dir);
    if (dir2 < (1.0 / 32768.0)) {
        dir = vec2(1.0, 0.0);
        len = 0.0;
    } else {
        dir *= inversesqrt(dir2);
    }
    len *= 0.5;
    len *= len;

    float stretch = (dir.x * dir.x + dir.y * dir.y) / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;

    vec3 min4 = min(min(f.rgb, g.rgb), min(j.rgb, k.rgb));
    vec3 max4 = max(max(f.rgb, g.rgb), max(j.rgb, k.rgb));

    vec3 aC = vec3(0.0);
    float aW = 0.0;
    easuTap(aC, aW, vec2( 0.0, -1.0) - fxy, dir, len2, lob, clp, b.rgb);
    easuTap(aC, aW, vec2( 1.0, -1.0) - fxy, dir, len2, lob, clp, c.rgb);
    easuTap(aC, aW, vec2(-1.0,  0.0) - fxy, dir, len2, lob, clp, e.rgb);
    easuTap(aC, aW, vec2( 0.0,  0.0) - fxy, dir, len2, lob, clp, f.rgb);
    easuTap(aC, aW, vec2( 1.0,  0.0) - fxy, dir, len2, lob, clp, g.rgb);
    easuTap(aC, aW, vec2( 2.0,  0.0) - fxy, dir, len2, lob, clp, h.rgb);
    easuTap(aC, aW, vec2(-1.0,  1.0) - fxy, dir, len2, lob, clp, i.rgb);
    easuTap(aC, aW, vec2( 0.0,  1.0) - fxy, dir, len2, lob, clp, j.rgb);
    easuTap(aC, aW, vec2( 1.0,  1.0) - fxy, dir, len2, lob, clp, k.rgb);
    easuTap(aC, aW, vec2( 2.0,  1.0) - fxy, dir, len2, lob, clp, l.rgb);
    easuTap(aC, aW, vec2( 0.0,  2.0) - fxy, dir, len2, lob, clp, n.rgb);
    easuTap(aC, aW, vec2( 1.0,  2.0) - fxy, dir, len2, lob, clp, o_t.rgb);

    vec3 col = clamp(aC / max(aW, 1e-6), min4, max4);
    float cg = pc.scale.z;
    if (cg > 0.5) {
        float contrast = (cg < 1.5) ? 0.14 : ((cg < 2.5) ? 0.26 : 0.32);
        float sat      = (cg < 1.5) ? 1.10 : ((cg < 2.5) ? 1.16 : 1.28);
        float split    = (cg < 1.5) ? 0.025 : ((cg < 2.5) ? 0.055 : 0.045);
        vec3 sc = col * col * (3.0 - 2.0 * col);
        col = mix(col, sc, contrast);
        float luma = dot(col, vec3(0.2126, 0.7152, 0.0722));
        float w = 4.0 * luma * (1.0 - luma);
        float hi = max(luma - 0.5, 0.0) * 2.0 * w;
        float lo = max(0.5 - luma, 0.0) * 2.0 * w;
        col += hi * split * vec3(1.0, 0.35, -0.85) + lo * split * vec3(-0.75, 0.15, 0.95);
        float l2 = dot(col, vec3(0.2126, 0.7152, 0.0722));
        col = clamp(mix(vec3(l2), col, sat), 0.0, 1.0);
    }
    float a = mix(mix(f.a, g.a, fxy.x), mix(j.a, k.a, fxy.x), fxy.y);
    o = vec4(col, a);
}
"""

RCAS_FS = """#version 450
#extension GL_EXT_samplerless_texture_functions : require
layout(set = 0, binding = 0) uniform texture2D src;
layout(push_constant) uniform P {
    ivec4 rot_a;
    ivec4 rot_b;
    vec4  params;
} pc;
layout(location = 0) out vec4 o;

float rcasLuma(vec3 c) {
    return c.b * 0.5 + (c.r * 0.5 + c.g);
}

void main() {
    ivec2 d = ivec2(gl_FragCoord.xy);
    ivec2 p = ivec2(pc.rot_a.x * d.x + pc.rot_a.y * d.y + pc.rot_a.z,
                    pc.rot_b.x * d.x + pc.rot_b.y * d.y + pc.rot_b.z);
    ivec2 omax = ivec2(pc.rot_a.w, pc.rot_b.w);

    vec3 b = texelFetch(src, clamp(p + ivec2( 0, -1), ivec2(0), omax), 0).rgb;
    vec3 l = texelFetch(src, clamp(p + ivec2(-1,  0), ivec2(0), omax), 0).rgb;
    vec4 e = texelFetch(src, clamp(p,                 ivec2(0), omax), 0);
    vec3 f = texelFetch(src, clamp(p + ivec2( 1,  0), ivec2(0), omax), 0).rgb;
    vec3 h = texelFetch(src, clamp(p + ivec2( 0,  1), ivec2(0), omax), 0).rgb;

    float bL = rcasLuma(b);
    float lL = rcasLuma(l);
    float eL = rcasLuma(e.rgb);
    float fL = rcasLuma(f);
    float hL = rcasLuma(h);

    float nz = 0.25 * (bL + lL + fL + hL) - eL;
    float mxL = max(max(max(bL, lL), max(eL, fL)), hL);
    float mnL = min(min(min(bL, lL), min(eL, fL)), hL);
    nz = clamp(abs(nz) / max(mxL - mnL, 1e-6), 0.0, 1.0);
    nz = -0.5 * nz + 1.0;

    vec3 mn4 = min(min(b, l), min(f, h));
    vec3 mx4 = max(max(b, l), max(f, h));

    vec3 hitMin = min(mn4, e.rgb) / max(4.0 * mx4, vec3(1e-6));
    vec3 hitMax = (1.0 - max(mx4, e.rgb)) / max(4.0 * (1.0 - mn4), vec3(1e-6));
    vec3 lobeRGB = max(-hitMin, -hitMax);
    float lobe = max(-0.1875, min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0)) * pc.params.x * nz;

    float rcpL = 1.0 / (4.0 * lobe + 1.0);
    vec3 col = clamp((lobe * (b + l + f + h) + e.rgb) * rcpL, 0.0, 1.0);
    float cg = pc.params.z;
    if (cg > 0.5) {
        float contrast = (cg < 1.5) ? 0.14 : ((cg < 2.5) ? 0.26 : 0.32);
        float sat      = (cg < 1.5) ? 1.10 : ((cg < 2.5) ? 1.16 : 1.28);
        float split    = (cg < 1.5) ? 0.025 : ((cg < 2.5) ? 0.055 : 0.045);
        vec3 sc = col * col * (3.0 - 2.0 * col);
        col = mix(col, sc, contrast);
        float luma = dot(col, vec3(0.2126, 0.7152, 0.0722));
        float w = 4.0 * luma * (1.0 - luma);
        float hi = max(luma - 0.5, 0.0) * 2.0 * w;
        float lo = max(0.5 - luma, 0.0) * 2.0 * w;
        col += hi * split * vec3(1.0, 0.35, -0.85) + lo * split * vec3(-0.75, 0.15, 0.95);
        float l2 = dot(col, vec3(0.2126, 0.7152, 0.0722));
        col = clamp(mix(vec3(l2), col, sat), 0.0, 1.0);
    }
    o = vec4(col, e.a);
}
"""

BILIN_FS = """#version 450
#extension GL_EXT_samplerless_texture_functions : require
layout(set = 0, binding = 0) uniform texture2D src;
layout(push_constant) uniform P {
    ivec4 rot_a;
    ivec4 rot_b;
    vec4  scale;
} pc;
layout(location = 0) out vec4 o;

void main() {
    ivec2 d = ivec2(gl_FragCoord.xy);
    ivec2 p = ivec2(pc.rot_a.x * d.x + pc.rot_a.y * d.y + pc.rot_a.z,
                    pc.rot_b.x * d.x + pc.rot_b.y * d.y + pc.rot_b.z);
    ivec2 smax = ivec2(pc.rot_a.w, pc.rot_b.w);
    vec2 pp = (vec2(p) + 0.5) * pc.scale.xy - 0.5;
    vec2 fp_f = floor(pp);
    ivec2 fp = ivec2(fp_f);
    vec2 fxy = pp - fp_f;

    vec4 f = texelFetch(src, clamp(fp + ivec2(0, 0), ivec2(0), smax), 0);
    vec4 g = texelFetch(src, clamp(fp + ivec2(1, 0), ivec2(0), smax), 0);
    vec4 j = texelFetch(src, clamp(fp + ivec2(0, 1), ivec2(0), smax), 0);
    vec4 k = texelFetch(src, clamp(fp + ivec2(1, 1), ivec2(0), smax), 0);
    vec4 res = mix(mix(f, g, fxy.x), mix(j, k, fxy.x), fxy.y);
    float cg = pc.scale.z;
    if (cg > 0.5) {
        vec3 col = res.rgb;
        float contrast = (cg < 1.5) ? 0.14 : ((cg < 2.5) ? 0.26 : 0.32);
        float sat      = (cg < 1.5) ? 1.10 : ((cg < 2.5) ? 1.16 : 1.28);
        float split    = (cg < 1.5) ? 0.025 : ((cg < 2.5) ? 0.055 : 0.045);
        vec3 sc = col * col * (3.0 - 2.0 * col);
        col = mix(col, sc, contrast);
        float luma = dot(col, vec3(0.2126, 0.7152, 0.0722));
        float w = 4.0 * luma * (1.0 - luma);
        float hi = max(luma - 0.5, 0.0) * 2.0 * w;
        float lo = max(0.5 - luma, 0.0) * 2.0 * w;
        col += hi * split * vec3(1.0, 0.35, -0.85) + lo * split * vec3(-0.75, 0.15, 0.95);
        float l2 = dot(col, vec3(0.2126, 0.7152, 0.0722));
        res.rgb = clamp(mix(vec3(l2), col, sat), 0.0, 1.0);
    }
    o = res;
}
"""


def compile_spv(src, ext):
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, "s." + ext)
        with open(p, "w", encoding="utf-8") as f:
            f.write(src)
        spv = p + ".spv"
        subprocess.check_call(["glslc", "--target-env=vulkan1.0", "-O", p, "-o", spv])
        if shutil.which("spirv-val"):
            subprocess.check_call(["spirv-val", "--target-env", "vulkan1.0", spv])
        b = open(spv, "rb").read()
    return list(struct.unpack("<%dI" % (len(b) // 4), b))


def emit(name, w):
    out = ["static const uint32_t %s[%d] = {" % (name, len(w))]
    for i in range(0, len(w), 8):
        out.append("    " + ", ".join("0x%08xu" % x for x in w[i:i + 8]) + ",")
    return "\n".join(out + ["};"])


def main():
    words = {
        "se64_ahb_fsr_easu_fs_spv": compile_spv(EASU_FS, "frag"),
        "se64_ahb_fsr_rcas_fs_spv": compile_spv(RCAS_FS, "frag"),
        "se64_ahb_fsr_bilin_fs_spv": compile_spv(BILIN_FS, "frag"),
    }
    if "--check" in sys.argv:
        hdr = open(
            os.path.join(os.path.dirname(os.path.abspath(__file__)),
                         "android/app/src/main/cpp/se64_present_ahb_driver64.h"),
            encoding="utf-8",
        ).read()
        ok = all(emit(n, w) in hdr for n, w in words.items())
        print("FSR_SPIRV_MATCH" if ok else "FSR_SPIRV_DIFFER")
        return 0 if ok else 1
    for n, w in words.items():
        print(emit(n, w))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

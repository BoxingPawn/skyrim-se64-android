#!/usr/bin/env python3
"""Regenerate the prerot1 SPIR-V word arrays embedded in se64_present_ahb_driver64.h.
usage: present_ahb_rot_spirv64.py [--check]   (needs glslc on PATH; shaderc 2026.1 produced the shipped words)
The GLSL is the text quoted in the header comment; --check compares the header arrays with a fresh compile."""
import os, re, struct, subprocess, sys, tempfile
VS = """#version 450
void main() {
    vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
"""
FS = """#version 450
#extension GL_EXT_samplerless_texture_functions : require
layout(set = 0, binding = 0) uniform texture2D src;
layout(push_constant) uniform P { ivec4 a; ivec4 b; } pc;
layout(location = 0) out vec4 o;
void main() {
    ivec2 d = ivec2(gl_FragCoord.xy);
    ivec2 s = ivec2(pc.a.x * d.x + pc.a.y * d.y + pc.a.z, pc.b.x * d.x + pc.b.y * d.y + pc.b.z);
    o = texelFetch(src, s, 0);
}
"""
def compile(src, ext):
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, "s." + ext); open(p, "w").write(src)
        subprocess.check_call(["glslc", "--target-env=vulkan1.0", "-O", p, "-o", p + ".spv"])
        b = open(p + ".spv", "rb").read()
    return list(struct.unpack("<%dI" % (len(b) // 4), b))
def emit(name, w):
    out = ["static const uint32_t %s[%d] = {" % (name, len(w))]
    for i in range(0, len(w), 8): out.append("    " + ", ".join("0x%08xu" % x for x in w[i:i + 8]) + ",")
    return "\n".join(out + ["};"])
words = {"se64_ahb_rot_vs_spv": compile(VS, "vert"), "se64_ahb_rot_fs_spv": compile(FS, "frag")}
if "--check" in sys.argv:
    hdr = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "android/app/src/main/cpp/se64_present_ahb_driver64.h")).read()
    ok = all(emit(n, w) in hdr for n, w in words.items())
    print("SPIRV_MATCH" if ok else "SPIRV_DIFFER"); sys.exit(0 if ok else 1)
for n, w in words.items(): print(emit(n, w))

#!/usr/bin/env python3
"""Fail-closed patcher that updates the inlined SE64_PREFS_WINDOW_PROFILE64_H
block in an existing generated driver C file to the current prefs_window_profile64.h
(adding opt-in SE64_RENDER_RES=<W>x<H> support without changing default behavior).

usage: render_res_driver_patch64.py <in.c> --output <out.c>"""
import argparse
import os
import sys

OLD_BLOCK = (
    "#ifndef SE64_PREFS_WINDOW_PROFILE64_H\n"
    "#define SE64_PREFS_WINDOW_PROFILE64_H\n"
    "#include <stdint.h>\n"
    "#include <string.h>\n"
    "\n"
    "/* Dimensions of the one declared headless client surface. The native shell\n"
    " * owns fullscreen/borderless presentation; these are internal render sizes.\n"
    " * Invalid selectors and null outputs leave the caller's values unchanged. */\n"
    "static inline int se_prefs_window_size64(const char *profile, int *width, int *height)\n"
    "{\n"
    "    int w, h;\n"
    "    if (!width || !height) return 0;\n"
    "    if (!profile || !*profile || !strcmp(profile, \"default\")) { w = 1920; h = 1080; }\n"
    "    else if (!strcmp(profile, \"low-1280x800\")) { w = 1280; h = 800; }\n"
    "    else if (!strcmp(profile, \"low-1600x1000\")) { w = 1600; h = 1000; }\n"
    "    else return 0;\n"
    "    *width = w; *height = h;\n"
    "    return 1;\n"
    "}\n"
    "\n"
    "static inline int se_prefs_window_matches64(const char *profile, int64_t width, int64_t height)\n"
    "{\n"
    "    int w, h;\n"
    "    return se_prefs_window_size64(profile, &w, &h) && width == w && height == h;\n"
    "}\n"
    "#endif\n"
)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("driver_c")
    ap.add_argument("--output", required=True)
    here = os.path.dirname(os.path.abspath(__file__))
    ap.add_argument("--header", default=os.path.join(here, "prefs_window_profile64.h"))
    args = ap.parse_args()

    text = open(args.driver_c, "r", encoding="utf-8").read()
    new_block = open(args.header, "r", encoding="utf-8").read()
    if not new_block.endswith("\n"):
        new_block += "\n"
    if "se_prefs_parse_res64" in text:
        sys.stderr.write("render_res_driver_patch64: FAIL-CLOSED already patched\n")
        return 2
    if text.count(OLD_BLOCK) != 1:
        sys.stderr.write("render_res_driver_patch64: FAIL-CLOSED anchor count=%d (want 1)\n" % text.count(OLD_BLOCK))
        return 2
    out = text.replace(OLD_BLOCK, new_block, 1)
    with open(args.output, "w", encoding="utf-8") as f:
        f.write(out)
    print("render_res_driver_patch64: OK out=%s" % args.output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

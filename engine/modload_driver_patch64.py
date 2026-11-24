#!/usr/bin/env python3
"""modload (R21 se64-opus-modload): opt-in Data mods overlay + managed Plugins.txt.

Splices #include "mods_overlay64.h" right after #include "directory64.h" and
calls se_mods_overlay64_arm(platform_mapping.native_directory,
folder_mappings[0].native_directory) immediately after the post-prefix
checkpoint anchor (so android_save_recipe64.py, which inserts the persistent
profile bind right after the same anchor, always runs BEFORE arming).

Default OFF: without SE64_MODS_DIR or ./se64.mods, behavior is unchanged.
Fail-closed text patch.
usage: modload_driver_patch64.py <in.c> <out.c>"""
import sys

INC_ANCHOR = '#include "directory64.h"\n'
INC_ADD = '#include "mods_overlay64.h" /* opt-in Data mods overlay (se64-opus-modload), default OFF */\n'

HOOK_ANCHORS = (
    '        child_stop_main64=&c;child_after_strict_prefix=1;se64_direct_lane_republish64(); /* post-prefix profiles (advancing QPC) start here */\n',
    '        child_stop_main64=&c;child_after_strict_prefix=1; /* post-prefix profiles (advancing QPC) start here */\n',
)
HOOK_ADD = '        se_mods_overlay64_arm(platform_mapping.native_directory,folder_mappings[0].native_directory); /* after the Android persistent-profile bind (recipe hook) */\n'


def patch(text):
    if 'se_mods_overlay64_arm' in text or '#include "mods_overlay64.h"' in text:
        raise SystemExit('modload_driver_patch64: already applied')
    if text.count(INC_ANCHOR) != 1:
        raise SystemExit('modload_driver_patch64: include anchor count %d != 1' % text.count(INC_ANCHOR))
    hook = next((h for h in HOOK_ANCHORS if text.count(h) == 1), None)
    if hook is None:
        raise SystemExit('modload_driver_patch64: post-prefix hook anchor not uniquely found')
    text = text.replace(INC_ANCHOR, INC_ANCHOR + INC_ADD, 1)
    text = text.replace(hook, hook + HOOK_ADD, 1)
    return text


if __name__ == '__main__':
    if len(sys.argv) != 3:
        raise SystemExit('usage: modload_driver_patch64.py <in.c> <out.c>')
    src = open(sys.argv[1]).read()
    open(sys.argv[2], 'w').write(patch(src))
    print('modload_driver_patch64: OK')

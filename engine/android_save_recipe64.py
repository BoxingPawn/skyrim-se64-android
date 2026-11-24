#!/usr/bin/env python3
"""Private Android driver recipe; shared root routing generators stay untouched.

The accepted prefix uses its original relative directories and output guards.
Only after that output, while the main guest turn is still held, switch the
shared folder mapping buffers. No guest registers/memory/return are edited.
The helper is embedded, so staged driver dependency closure stays unchanged.
"""
import argparse
from pathlib import Path

MAPPING = 'static const SeFolder64 folder_mappings[]={{28,"Z:\\\\SE64\\\\LocalAppData","./LocalAppData"},{5,"Z:\\\\SE64\\\\Documents","./Documents"}};'
# input78b drivers republish the direct-call lane word at the post-prefix swap
# point (direct_calls64.h), so the accepted anchor has the republish call in
# front of the same comment; both driver generations are accepted.
HOOKS = ('child_after_strict_prefix=1;se64_direct_lane_republish64(); /* post-prefix profiles (advancing QPC) start here */',
         'child_after_strict_prefix=1; /* post-prefix profiles (advancing QPC) start here */')


def patch_android_save64(source):
    hook = next((h for h in HOOKS if source.count(h) == 1), None)
    if hook is None:
        raise ValueError('expected exactly one Android save anchor: ' + HOOKS[-1][:80])
    HOOK = hook
    for anchor in (MAPPING, HOOK):
        if source.count(anchor) != 1:
            raise ValueError('expected exactly one Android save anchor: ' + anchor[:80])
    if 'SE64_ANDROID_SAVE_PROFILE64_H' in source:
        raise ValueError('Android save recipe already applied')
    helper = Path(__file__).with_name('android_save_profile64.h').read_text()
    mapping = MAPPING.replace('"./LocalAppData"', 'se64_persistent_local64').replace('"./Documents"', 'se64_persistent_documents64')
    source = source.replace(MAPPING, helper + '\n' +
                            'static char se64_persistent_documents64[SE64_PROFILE_PATH_MAX]="./Documents";\n' +
                            'static char se64_persistent_local64[SE64_PROFILE_PATH_MAX]="./LocalAppData";\n' + mapping)
    hook = '''{
 se64_profile_identity64(getenv("SE64_PERSISTENT_PROFILE"));
 int se64_bound=se64_profile_bind64(getenv("SE64_PERSISTENT_PROFILE"),".",se64_persistent_documents64,se64_persistent_local64);
 if(se64_bound<0){fprintf(stderr,"persistent_save_profile_failed errno=%d\\n",errno);return 7;}
 if(se64_bound)fprintf(stderr,"persistent_save_profile_bound documents=%s local=%s after_strict_prefix=1\\n",se64_persistent_documents64,se64_persistent_local64);
}
'''
    return source.replace(HOOK, HOOK + '\n' + hook)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('source', type=Path)
    p.add_argument('--output', required=True, type=Path)
    a = p.parse_args()
    if a.source.resolve() == a.output.resolve():
        p.error('output must be an owned copy, never the staged input')
    a.output.write_text(patch_android_save64(a.source.read_text()))


if __name__ == '__main__':
    main()

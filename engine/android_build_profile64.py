#!/usr/bin/env python3
"""Opt-in Android CPU scheduling/ISA profile; source, ABI and FP rules unchanged.

The default emits no flags. sd8gen1 targets ARMv8.2-A + LSE (not SVE), tunes
for Cortex-X2, and emits inline LSE atomics on that declared hardware ceiling.
Do not use it on a baseline ARMv8.0-only device. Body DSOs must retain dynamic
TLS; this profile deliberately does not change TLS, visibility or interposition.
"""
import argparse
import json

PROFILES = {'default': [], 'sd8gen1': ['-march=armv8.2-a+lse', '-mtune=cortex-x2', '-mno-outline-atomics']}

def android_build_flags64(profile='default'):
    if profile not in PROFILES:
        raise ValueError('unknown Android build profile: ' + profile)
    return list(PROFILES[profile])

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('profile', choices=PROFILES, nargs='?', default='default')
    p.add_argument('--json', action='store_true')
    a = p.parse_args()
    flags = android_build_flags64(a.profile)
    print(json.dumps(dict(profile=a.profile, flags=flags, default=False if flags else True,
                         FP_contract='off; no fast math', TLS='unchanged')) if a.json else ' '.join(flags))

if __name__ == '__main__':
    main()

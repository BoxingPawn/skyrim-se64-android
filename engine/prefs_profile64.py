#!/usr/bin/env python3
"""Compose private tablet preferences from the user's GOG preset and game INI.

No Bethesda settings or files are embedded in this tool. A game-generated base
is required: Low.ini is an overlay, not a complete launcher preferences file.
"""
import argparse
import configparser
import hashlib
import io
import json
from pathlib import Path

LOW_SHA256 = 'f045a0165b9d09d167ea11a228401e21c517497d0a333939db0a2e9ab7a25c9b'
RESOLUTIONS = {'low-1280x800': (1280, 800), 'low-1600x1000': (1600, 1000)}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def parse(data):
    if not data or len(data) > 65536 or b'\0' in data:
        raise ValueError('INI must be nonempty, NUL-free and at most 64 KiB')
    # Windows section/key names are case insensitive; preserve original spelling.
    result = configparser.RawConfigParser(strict=True, delimiters=('=',),
                                         comment_prefixes=(';', '#'))
    result.optionxform = str
    result.read_string(data.decode('utf-8-sig'))
    if result.defaults():
        raise ValueError('DEFAULT inheritance is outside this profile')
    sections, keys = set(), set()
    for section in result.sections():
        if section.casefold() in sections:
            raise ValueError('case-insensitive duplicate section')
        sections.add(section.casefold())
        for key, value in result.items(section):
            identity = (section.casefold(), key.casefold())
            if identity in keys or any(ord(c) < 32 for c in key + value):
                raise ValueError('duplicate key or control character')
            keys.add(identity)
    return result


def set_value(ini, section, key, value):
    section = next((s for s in ini.sections() if s.casefold() == section.casefold()), section)
    if not ini.has_section(section):
        ini.add_section(section)
    key = next((k for k in ini[section] if k.casefold() == key.casefold()), key)
    ini.set(section, key, value)


def compose(base, low, profile):
    width, height = RESOLUTIONS[profile]
    ini, overlay = parse(base), parse(low)
    # The existing native shell supplies the fullscreen, borderless surface.
    # Preserve the original compatible guest window mode: popup/fullscreen
    # Win32 requests are outside the current window import profile.
    display = next((s for s in ini.sections() if s.casefold() == 'display'), None)
    mode = {key.casefold(): value for key, value in ini.items(display)} if display else {}
    if mode.get('bfull screen') != '0' or mode.get('bborderless') != '0':
        raise ValueError('base requires compatible original window mode (bFull Screen=0, bBorderless=0)')
    for section in overlay.sections():
        for key, value in overlay.items(section):
            set_value(ini, section, key, value)
    # Requested tablet presentation only; all graphics-quality values above
    # come from the supplied Low.ini, including the original key spellings.
    for key, value in [('iSize W', str(width)), ('iSize H', str(height))]:
        set_value(ini, 'Display', key, value)
    out = io.StringIO()
    ini.write(out, space_around_delimiters=False)
    data = out.getvalue().replace('\n', '\r\n').encode('utf-8')
    parse(data)
    if len(data) > 65536:
        raise ValueError('composed profile exceeds shell limit')
    return data


def create(base_path, gog_root, output_root, profile):
    base, low = base_path.read_bytes(), (gog_root / 'Low.ini').read_bytes()
    if digest(low) != LOW_SHA256:
        raise ValueError('Low.ini does not match the audited original GOG template')
    data = compose(base, low, profile)
    parent = output_root / 'profiles' / profile
    parent.mkdir(parents=True, exist_ok=True)
    report = {'profile': profile, 'base_prefs_sha256': digest(base),
              'gog_low_sha256': digest(low), 'gog_low_bytes': len(low),
              'low_settings': sum(len(parse(low)[s]) for s in parse(low).sections()),
              'display_overrides': ['iSize W', 'iSize H'],
              'presentation': 'original compatible guest mode preserved; native shell owns fullscreen/borderless',
              'prefs_sha256': digest(data), 'prefs_bytes': len(data),
              'scope': 'original Low graphics overlay on original game-generated base; '
                       'requested tablet presentation; launcher byte identity not claimed'}
    # Never silently replace a profile or leave a partial preferences file.
    target = parent / 'SkyrimPrefs.ini'
    with target.open('xb') as f:
        f.write(data)
    try:
        with (parent / 'manifest.json').open('x') as f:
            json.dump(report, f, indent=2)
            f.write('\n')
    except Exception:
        target.unlink()
        raise
    return report


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--base-prefs', required=True, type=Path)
    p.add_argument('--gog-root', required=True, type=Path)
    p.add_argument('--output-root', required=True, type=Path)
    p.add_argument('--profile', choices=RESOLUTIONS, required=True)
    args = p.parse_args()
    print(json.dumps(create(args.base_prefs, args.gog_root, args.output_root, args.profile)))


if __name__ == '__main__':
    main()

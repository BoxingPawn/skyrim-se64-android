"""Final driver transform: isolate speculative hints from immutable bodies."""
import re


def patch_legacy_body_entries64(source):
    anchor = '#include "translated-declarations.h"'
    if source.count(anchor) != 1 or 'se_legacy_body_call64(' in source:
        raise ValueError('unique unwrapped legacy body entry driver required')
    source = source.replace(anchor, anchor + '\n#include "legacy_body64.h"', 1)
    source, count = re.subn(r'\b(se_f_[0-9a-f]+)\(c\)',
                            r'se_legacy_body_call64(c,\1)', source)
    if not count and __import__('os').environ.get('SE64_CLEAN_ROOM_DRIVER') != '1':
        raise ValueError('immutable guest entry routes missing')
    return source

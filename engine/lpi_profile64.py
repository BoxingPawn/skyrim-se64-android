"""Declared LPI cold profiles with exact, disjoint strict-prefix gates."""
import hashlib
import os
from pathlib import Path

PROFILES = {
    'current': (48549193, '0a31dcec8f0a834e6361345bb4d3b73a29d24069945431217b999c06bdb1cca1'),
    'legacy': (43830601, '3200ace352cd20420426ed59f07ba7aad8b2c8b962535973eaf047c4f66a23de'),
}

def profile64(value=None):
    value = os.environ.get('SE64_LPI_PROFILE', '') if value is None else value
    name = value or 'current'
    if name not in PROFILES:
        raise ValueError('SE64_LPI_PROFILE must be current or legacy')
    return name

def expected_prefix64(value=None):
    return PROFILES[profile64(value)]

def verify_prefix64(path, value=None):
    path = Path(path)
    size, sha = expected_prefix64(value)
    if path.stat().st_size != size or hashlib.sha256(path.read_bytes()).hexdigest() != sha:
        raise ValueError('strict prefix differs from declared LPI profile '+profile64(value))
    return {'profile': profile64(value), 'bytes': size, 'sha256': sha}

if __name__ == '__main__':
    import json
    import sys
    print(json.dumps(verify_prefix64(sys.argv[1])))

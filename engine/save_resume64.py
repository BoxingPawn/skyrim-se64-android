#!/usr/bin/env python3
"""Snapshot one SE64 run's save, then seed a fresh HOST run from that snapshot.

No guest calls or game serialization are replaced. A receipt records provenance
and byte identity, not proof that the original game can load the file. Keep
checkpoints private: save bytes must never be committed to the source repo.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat

SCHEMA = 'se64-own-save-v1'
PROFILES = ('Skyrim Special Edition', 'Skyrim Special Edition GOG')
MAGIC = b'TESV_SAVEGAME'
MAX_BYTES = 512 * 1024 * 1024


def slot_name(slot):
    if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_-]{0,63}', slot or ''):
        raise ValueError('explicit SE64 owner slot required')
    return slot


def own_run(run, slot):
    """Constrain both ends to an explicit slot's private per-run directory."""
    slot_name(slot)
    run = Path(os.path.abspath(run))
    if (run.name == 'asset-local-' or not re.fullmatch(r'asset-local-[A-Za-z0-9_-]+', run.name)
            or run.parent.name != 'native-local-' + slot
            or run.parent.parent.parts[-3:] != ('.work', 'agents', 'se64-fp64')):
        raise ValueError('run must be asset-local-* inside the declared native-local-<slot>')
    # Never follow a substituted Documents/profile/Saves/run path. The project
    # itself may be reached through an archive/mount alias, so anchor at its root.
    root = run.parent.parent.parent.parent.parent.resolve(strict=True)
    current = root
    for part in run.relative_to(run.parent.parent.parent.parent.parent).parts:
        current /= part
        if not stat.S_ISDIR(current.lstat().st_mode):
            raise ValueError('run ancestry must consist of real directories')
    return current


def save_name(name):
    if (not isinstance(name, str) or len(name) > 180 or not name.lower().endswith('.ess')
            or any(ord(c) < 32 or ord(c) > 126 or c in '/\\:<>"|?*' for c in name)
            or name in ('.', '..') or name.endswith((' ', '.'))):
        raise ValueError('expected one ASCII .ess filename, never a temp/backup/path')
    return name


def directory_tree(root, parts, create=False):
    current = root
    for part in parts:
        current /= part
        if create:
            try:
                current.mkdir(mode=0o700)
            except FileExistsError:
                pass
        if not stat.S_ISDIR(current.lstat().st_mode):
            raise ValueError('profile paths must be real directories')
    return current


def fingerprint(st):
    return st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns


def read_stable(path, *, save=False):
    """Open without symlink following, and reject replacement or concurrent writes."""
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK)
    before = os.fstat(fd)
    limit = MAX_BYTES if save else 65536
    if not stat.S_ISREG(before.st_mode) or not 0 < before.st_size <= limit:
        os.close(fd)
        raise ValueError('expected a bounded nonempty regular file')
    with os.fdopen(fd, 'rb') as source:
        data = source.read(limit + 1)
        after = os.fstat(source.fileno())
    if (fingerprint(before) != fingerprint(after) or fingerprint(after) != fingerprint(path.lstat())
            or len(data) != before.st_size):
        raise ValueError('source changed while snapshotting')
    if save and not data.startswith(MAGIC):
        raise ValueError('missing TESV_SAVEGAME signature; no format conversion is performed')
    return data, before


def private_destination(dest):
    dest = Path(dest).absolute()
    dest = dest.parent.resolve(strict=True) / dest.name
    # Generated game/save bytes cannot enter any Git worktree, even by accident.
    for parent in (dest.parent, *dest.parents):
        if (parent / '.git').exists():
            raise ValueError('checkpoint bytes must stay outside Git worktrees')
    if dest.exists() or dest.is_symlink():
        raise ValueError('checkpoint destination must be new')
    dest.parent.resolve(strict=True)
    return dest


def export_save(run, slot, profile, name, dest):
    run = own_run(run, slot)
    from lpi_profile64 import verify_prefix64
    if (run.parent / 'build-local-exit.txt').read_text().strip() != '0':
        raise ValueError('source slot has no completed successful build')
    prefix = verify_prefix64(run.parent / 'local-default.bin')
    if profile not in PROFILES:
        raise ValueError('unsupported Skyrim Documents profile')
    save_name(name)
    saves = directory_tree(run, ('Documents', 'My Games', profile, 'Saves'))
    # A .ess transaction can be complete while the game continues running.
    # Refuse its active temp sibling, and require a stable final file. This is
    # not a game-state freeze or a guarantee against a later original save.
    if (saves / (name + '.tmp')).exists() or (saves / (name + '.tmp')).is_symlink():
        raise ValueError('save has an active .tmp sibling')
    data, st = read_stable(saves / name, save=True)
    project = run.parent.parent.parent.parent.parent
    if Path(os.path.abspath(dest)).is_relative_to(project):
        raise ValueError('save checkpoints must be outside the source project')
    dest = private_destination(dest)
    if dest.is_relative_to(project):
        raise ValueError('save checkpoints must be outside the source project')
    if (saves / (name + '.tmp')).exists() or (saves / (name + '.tmp')).is_symlink():
        raise ValueError('save transaction started while snapshotting')
    receipt = {'schema': SCHEMA, 'source_slot': slot, 'source_run': str(run),
               'profile': profile, 'name': name, 'bytes': len(data),
               'sha256': hashlib.sha256(data).hexdigest(), 'mtime_ns': st.st_mtime_ns,
               'strict_prefix': prefix,
               'original_save_load_verified': False}
    dest.mkdir(mode=0o700)
    # A missing manifest leaves an unusable checkpoint after interruption.
    payload = dest / 'save.ess'
    with payload.open('xb') as output:
        output.write(data)
        output.flush()
        os.fsync(output.fileno())
    payload.chmod(0o400)
    os.utime(payload, ns=(st.st_mtime_ns, st.st_mtime_ns))
    (dest / 'manifest.json').write_text(json.dumps(receipt, indent=2) + '\n')
    (dest / 'manifest.json').chmod(0o400)
    return receipt


def read_checkpoint(checkpoint, owner_slot):
    slot_name(owner_slot)
    checkpoint = Path(checkpoint).absolute()
    if not stat.S_ISDIR(checkpoint.lstat().st_mode):
        raise ValueError('checkpoint must be a real directory')
    raw, _ = read_stable(checkpoint / 'manifest.json')
    receipt = json.loads(raw)
    if not isinstance(receipt, dict):
        raise ValueError('checkpoint manifest must be an object')
    if receipt.get('schema') != SCHEMA or receipt.get('source_slot') != owner_slot:
        raise ValueError('checkpoint owner/schema mismatch')
    if receipt.get('profile') not in PROFILES:
        raise ValueError('unsupported checkpoint profile')
    if receipt.get('original_save_load_verified') is not False:
        raise ValueError('a checkpoint receipt cannot attest original save/load execution')
    from lpi_profile64 import PROFILES as PREFIXES
    prefix = receipt.get('strict_prefix', {})
    if (prefix.get('profile') not in PREFIXES
            or (prefix.get('bytes'), prefix.get('sha256')) != PREFIXES[prefix['profile']]):
        raise ValueError('checkpoint lacks an accepted strict-prefix receipt')
    save_name(receipt.get('name'))
    # Validate recorded provenance structurally without reading/touching the old
    # run. A checkpoint can survive archival/removal of regenerable run builds.
    source = Path(receipt.get('source_run', ''))
    if (not source.is_absolute() or source.parent.name != 'native-local-' + owner_slot
            or not re.fullmatch(r'asset-local-[A-Za-z0-9_-]+', source.name)
            or source.parent.parent.parts[-3:] != ('.work', 'agents', 'se64-fp64')):
        raise ValueError('checkpoint does not record an owned SE64 run')
    if type(receipt.get('mtime_ns')) is not int or receipt['mtime_ns'] < 0:
        raise ValueError('invalid save timestamp')
    data, _ = read_stable(checkpoint / 'save.ess', save=True)
    if len(data) != receipt.get('bytes') or hashlib.sha256(data).hexdigest() != receipt.get('sha256'):
        raise ValueError('checkpoint size/SHA-256 mismatch')
    return receipt, data


def seed_save(checkpoint, owner_slot, run, slot):
    """Copy one verified file before launch; never overwrite a run/profile save."""
    run = own_run(run, slot)
    if any((run / name).exists() or (run / name).is_symlink() for name in ('driver.log', 'save-resume.json')):
        raise ValueError('destination run has already started or been seeded')
    # Refuse any pre-existing profile tree, including the other GOG alias. An
    # existing run must never acquire additional LOAD choices silently.
    if (run / 'Documents').exists() or (run / 'Documents').is_symlink():
        raise ValueError('destination Documents must be absent in a fresh run')
    receipt, data = read_checkpoint(checkpoint, owner_slot)
    saves = directory_tree(run, ('Documents', 'My Games', receipt['profile'], 'Saves'), create=True)
    target = saves / receipt['name']
    with target.open('xb') as output:
        output.write(data)
        output.flush()
        os.fsync(output.fileno())
    target.chmod(0o600)  # Own copy: later original autosaves/backups remain writable.
    os.utime(target, ns=(receipt['mtime_ns'], receipt['mtime_ns']))
    copied, _ = read_stable(target, save=True)
    if copied != data:
        raise ValueError('seed receiver byte comparison failed')
    proof = {**receipt, 'destination_slot': slot, 'destination_run': str(run),
             'seeded_save': str(target.relative_to(run)), 'receiver_bytes_equal': True,
             'load_input_automatic': False}
    (run / 'save-resume.json').write_text(json.dumps(proof, indent=2) + '\n')
    return proof


def patch_save_resume64(source):
    """Adapt a PRIVATE supervisor recipe copy; root's scripts remain untouched."""
    anchor = "(base/'last-local-asset-run.txt').write_text(str(run)+'\\n')"
    if source.count(anchor) != 1:
        raise ValueError('HOST fresh-run marker anchor changed')
    return source.replace(anchor, """if os.environ.get('SE64_SAVE_CHECKPOINT'):
 from save_resume64 import seed_save as _seed_save64
 _save_slot64 = os.environ.get('SE64_SLOT', '')
 _save_owner64 = os.environ.get('SE64_SAVE_OWNER_SLOT', _save_slot64)
 _save_receipt64 = _seed_save64(os.environ['SE64_SAVE_CHECKPOINT'], _save_owner64, run, _save_slot64)
 print(json.dumps({'phase': 'own_save_seed', **_save_receipt64}), flush=True)
""" + anchor, 1)


def load_script64(downs, occurrence=1, delay=600, first_save_delay=None):
    """Build explicit event-anchored UI input after the operator observes focus.

    The number of rows to LOAD is supplied, never inferred from a save existing.
    Additional Enter for a visually verified single-save list is also opt-in.
    No F9, console command, original function call or state injection is used.
    """
    if not 0 <= downs <= 4 or not 1 <= occurrence <= 0xffffffff or not 0 <= delay <= 1000000:
        raise ValueError('invalid observed menu selection/occurrence/delay')
    anchor = f'menu_show:MainMenu#{occurrence}'
    rules = []
    for i, key in enumerate(['DIK_DOWN']*downs + ['DIK_RETURN']):
        at = delay + 80*i
        rules.extend((f'{anchor}+{at}:{key}:1', f'{anchor}+{at+4}:{key}:0'))
    if first_save_delay is not None:
        if not delay + 80*downs + 8 <= first_save_delay <= 2000000:
            raise ValueError('first-save Enter must follow the LOAD-menu selection')
        rules.extend((f'{anchor}+{first_save_delay}:DIK_RETURN:1',
                      f'{anchor}+{first_save_delay+4}:DIK_RETURN:0'))
    return ','.join(rules)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    export = sub.add_parser('export')
    export.add_argument('--run', required=True, type=Path)
    export.add_argument('--slot', required=True)
    export.add_argument('--profile', choices=PROFILES, default=PROFILES[1])
    export.add_argument('--name', required=True)
    export.add_argument('--checkpoint', required=True, type=Path)
    seed = sub.add_parser('seed')
    seed.add_argument('--run', required=True, type=Path)
    seed.add_argument('--slot', required=True)
    seed.add_argument('--owner-slot', required=True)
    seed.add_argument('--checkpoint', required=True, type=Path)
    patch = sub.add_parser('patch-runner')
    patch.add_argument('source', type=Path)
    patch.add_argument('destination', type=Path)
    load = sub.add_parser('load-script')
    load.add_argument('--downs-to-load', required=True, type=int)
    load.add_argument('--main-menu-occurrence', default=1, type=int)
    load.add_argument('--start-delay', default=600, type=int)
    load.add_argument('--first-save-delay', type=int)
    args = parser.parse_args()
    if args.command == 'export':
        result = export_save(args.run, args.slot, args.profile, args.name, args.checkpoint)
    elif args.command == 'seed':
        result = seed_save(args.checkpoint, args.owner_slot, args.run, args.slot)
    elif args.command == 'load-script':
        print(load_script64(args.downs_to_load, args.main_menu_occurrence, args.start_delay, args.first_save_delay))
        return
    else:
        if args.source.resolve() == args.destination.resolve():
            parser.error('patch-runner requires a private copy; source must stay unchanged')
        result = {'patched': str(args.destination)}
        content = patch_save_resume64(args.source.read_text())
        with args.destination.open('x') as output:
            output.write(content)
    print(json.dumps(result))


if __name__ == '__main__':
    main()

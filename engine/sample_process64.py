#!/usr/bin/env python3
"""Read-only 100 ms Linux task observer. Never attaches, signals or pauses.

CPU times and scheduler delay come from /proc, not guest instruction counts.
Kernel wchan and futex syscall addresses are reported only when readable.
No permissions or ptrace policy are changed to obtain missing fields.
"""
import argparse
import json
import os
from pathlib import Path
import time


def read_task(task, ticks):
    # comm may contain spaces and parentheses; fields follow its last ')'.
    raw = (task / 'stat').read_text()
    fields = raw[raw.rindex(')') + 2:].split()
    row = dict(tid=int(task.name), state=fields[0], start_ticks=int(fields[19]),
               user_s=int(fields[11])/ticks, system_s=int(fields[12])/ticks)
    for name in ('wchan', 'schedstat', 'syscall'):
        try:
            row[name] = (task / name).read_text().strip()
        except OSError as error:
            row[name] = None
            row[name + '_errno'] = error.errno
    return row


def sample(pid, seconds, output):
    ticks = os.sysconf('SC_CLK_TCK')
    root = Path('/proc') / str(pid) / 'task'
    start = time.monotonic()
    end = start + seconds
    next_sample = start
    with output.open('x') as stream:
        while time.monotonic() < end:
            now = time.monotonic()
            if not root.exists():
                break
            rows = []
            for task in sorted(root.iterdir(), key=lambda p: int(p.name)):
                try:
                    rows.append(read_task(task, ticks))
                except (OSError, ValueError, IndexError):
                    continue  # task exited while reading; no invented zero
            stream.write(json.dumps(dict(monotonic_s=now, tasks=rows)) + '\n')
            stream.flush()
            next_sample += .1
            time.sleep(max(0, next_sample - time.monotonic()))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--pid', type=int, required=True)
    parser.add_argument('--seconds', type=float, default=60)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    if args.pid < 1 or not 0 < args.seconds <= 300:
        raise ValueError('positive PID and 0..300 second bounded observation required')
    sample(args.pid, args.seconds, args.output)


if __name__ == '__main__':
    main()

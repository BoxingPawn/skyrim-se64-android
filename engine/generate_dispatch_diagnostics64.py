#!/usr/bin/env python3
"""Extract the production diagnostic read-only helper for an authored benchmark."""
from pathlib import Path
import argparse,hashlib,json

def extract(text):
    a=text.index('typedef struct {uint64_t target,pc,rsp,steps;unsigned depth;int error;} SeBodyDispatchTrace64;')
    b=text.index('static void child_body_trace_dump64(void)',a)
    return text[a:b]

def main():
    p=argparse.ArgumentParser();p.add_argument('output');p.add_argument('--staged-driver');a=p.parse_args()
    text=extract(Path(__file__).with_name('body_driver64.py').read_text())
    if a.staged_driver and text!=extract(Path(a.staged_driver).read_text()):
        raise ValueError('production helper differs from frozen driver')
    Path(a.output).write_text(text)
    print(json.dumps(dict(sha256=hashlib.sha256(text.encode()).hexdigest(),frozen_helper_equal=bool(a.staged_driver))))
if __name__=='__main__':main()

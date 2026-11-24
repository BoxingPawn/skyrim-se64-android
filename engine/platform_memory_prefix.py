#!/usr/bin/env python3
"""Strict cold platform batch through original sparse VM activation.

Stops before the first unimplemented _splitpath_s call. Original class/window
creation, rendering, boot and original child instructions remain unverified.
"""
import json
import platform_services_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files
prepare_image=previous.prepare_image
driver_extra=previous.driver_extra
Oracle=previous.Oracle
STOP_DESCRIPTION='explicit SE_TARGET before original _splitpath_s after actual sparse VM activation'
FRONTIER_DESCRIPTION='cold original platform/sparse-memory prefix; no window/menu/boot or original child instructions'
def extend(image,functions):
    global BOUNDARY
    roots=previous.extend(image,functions)
    imports=[e for d in image.pe.DIRECTORY_ENTRY_IMPORT for e in d.imports]
    positions=[i for i,e in enumerate(imports)if e.name==b'_splitpath_s']
    if len(positions)!=1:raise ValueError('single original _splitpath_s boundary required')
    BOUNDARY=0x7001000000+16*positions[0]
    return roots

def finalize_driver(directory):
    previous.finalize_driver(directory)
    p=directory/'original-post-startup.json'
    if p.exists():
        data=json.loads(p.read_text());data.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),splitpath_executed=False,class_registration_executed=False);p.write_text(json.dumps(data,indent=2)+'\n')

#!/usr/bin/env python3
"""Exact original startup through the first loaded-module and cwd queries.

Keep a native-verifiable boundary before the next game's setup dependencies.
This neither skips callbacks nor substitutes original instructions.
"""
import json
import current_directory_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=0x140d14cf8
instruction_budget=previous.instruction_budget
support_files=previous.support_files
prepare_image=previous.prepare_image
driver_extra=previous.driver_extra
STOP_DESCRIPTION='exact pre-instruction stop0x140d14cf8 after original loaded-module and first cwd queries'
FRONTIER_DESCRIPTION='original main-first startup through first actual loaded-image and logical cwd queries; no original child instructions/window/render/boot'
def extend(im,functions):
 roots=previous.extend(im,functions)
 owners=[f for f in functions if BOUNDARY in f.instructions]
 if len(owners)!=1:raise ValueError('single original module/cwd query return owner required')
 owners[0].prefix_stops.add(BOUNDARY)
 return roots
def finalize_driver(directory):
 previous.finalize_driver(directory)
 p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),class_registration_executed=False);p.write_text(json.dumps(d,indent=2)+'\n')
class Oracle(previous.Oracle):pass

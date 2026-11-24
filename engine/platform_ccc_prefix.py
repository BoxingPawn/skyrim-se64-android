#!/usr/bin/env python3
"""Actual readonly CCC list startup, bounded before the first Galaxy SDK call."""
import json
import platform_ccc_lower_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files
prepare_image=previous.prepare_image
driver_extra=previous.driver_extra
STOP_DESCRIPTION='explicit stop before original Galaxy Init after actual CCC read/lower/tokenize/close; no Galaxy success supplied'
FRONTIER_DESCRIPTION='cold original readonly CCC list startup through80 observed token calls; no Galaxy/window/menu/boot'
def extend(image,functions):
 global BOUNDARY
 roots=previous.extend(image,functions)
 imports=[e for d in image.pe.DIRECTORY_ENTRY_IMPORT for e in d.imports]
 indices=[i for i,e in enumerate(imports)if e.name==b'?Init@api@galaxy@@YAXAEBUInitOptions@12@@Z']
 if len(indices)!=1:raise ValueError('single actual original Galaxy Init boundary required')
 BOUNDARY=0x7001000000+16*indices[0];return roots
def finalize_driver(directory):
 previous.finalize_driver(directory)
 p=directory/'original-post-startup.json';data=json.loads(p.read_text());data.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),class_registration_executed=False,Galaxy_initialization_executed=False);p.write_text(json.dumps(data,indent=2)+'\n')
class Oracle(previous.Oracle):pass

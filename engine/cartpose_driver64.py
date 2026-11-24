"""Exact-anchor optional cart/graph diagnostic integration; no files are mutated."""

def patch_cartpose_driver64(driver):
    include = '#include "guest_threads.h"'
    call = ' int rc=dispatch_impl(c,target);'
    if 'cartpose_diag64.h' in driver or 'se_cartpose_begin64(c,target' in driver:
        raise ValueError('cartpose diagnostic already integrated')
    for anchor in (include, call):
        if driver.count(anchor) != 1:
            raise ValueError('unique cartpose diagnostic anchor required: '+anchor)
    driver = driver.replace(include, include+'\n#include "cartpose_diag64.h"', 1)
    return driver.replace(call,
        ' SeCartPoseFrame64 cartpose_frame;cartpose_frame.point=SE_CARTPOSE_POINTS64;\n'
        ' if(child_dispatch_armed&&se_cartpose_enabled64())se_cartpose_begin64(c,target,&cartpose_frame);\n'
        +call+'\n se_cartpose_end64(c,&cartpose_frame,rc);', 1)

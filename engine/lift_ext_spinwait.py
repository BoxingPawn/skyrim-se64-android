"""Emit the optional scheduler hook only for bounded direct-backedge PAUSE loops."""
from lift_spinwait_patterns64 import loop_pause_sites64

HEADERS = {'spinwait64_ext.h': ('se_spinwait_pause64(',)}


def statement(fn, ins):
    if ins.mnemonic != 'pause':
        return None
    # Function validates after recovering the complete instruction dictionary.
    # Cache only on this immutable recovered Function, never across images.
    if not hasattr(fn, '_spinwait_pause_sites64'):
        fn._spinwait_pause_sites64 = loop_pause_sites64(fn.instructions)
    if ins.address not in fn._spinwait_pause_sites64:
        return None
    return 'if(se_spinwait_pause64(c))return c->error;'

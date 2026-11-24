"""Connect typed process termination to the owned executable/EXEC driver.

No guest register/stack/return editing. This post-generation recipe also
supports a frozen compatible driver closure for private original-game replay.
It is for a separate native process, never an in-process library embedding.
"""

def patch_process_shutdown64(source):
    old = 'default:{name="TerminateProcess";(void)se_winarg(c,0);(void)se_winarg(c,1);if(c->error)return c->error;c->rip=thunk;rc=SE_TARGET;break;}'
    new = 'default:{name="TerminateProcess";rc=se_terminate_process_import64(c,&child_crt_exit);break;}'
    if source.count(old) != 1:
        raise ValueError('process shutdown requires one TerminateProcess route')
    source = source.replace(old, new, 1)
    # Both observed forms finish after the parallel import bracket closes.
    # The decorated form is the frozen contention/stopdump wrapper; stopdump
    # itself already recognizes SE_PROCESS_EXIT as a non-fault status.
    anchors = (
        ' if(bracket&&se_execution_import_end(turn))return c->error=SE_TARGET;\n return rc;',
        ' if(ct_import)se_ct_end64(ct);\n return child_stop_result64(c,target,rc,&stopcall);',
    )
    matches = [old for old in anchors if source.count(old) == 1]
    if len(matches) != 1:
        raise ValueError('process shutdown requires one known executable dispatch boundary')
    old = matches[0]
    at = old.rfind('\n')
    source = source.replace(old, old[:at]+'\n if(child_dispatch_armed&&rc==SE_PROCESS_EXIT)return se_process_host_finish64(&child_crt_exit,rc);'+old[at:], 1)
    return source

"""Forward event scripts through a PRIVATE COPY of the supervisor HOST runner.
Root's scripts remain untouched. The remote stager uses this same adaptation.
"""
def patch_event_environment64(source):
    anchor="if os.environ.get('SE64_SCRIPT_KEYS'):"
    if source.count(anchor)!=1:raise ValueError('HOST script-key forwarding anchor changed')
    return source.replace(anchor,"""if os.environ.get('SE64_SCRIPT_EVENTS'):
 import shlex as _event_shlex
 cmd=cmd.replace('SE64_NATIVE_D3D11=1 ','SE64_NATIVE_D3D11=1 SE64_SCRIPT_EVENTS='+_event_shlex.quote(os.environ['SE64_SCRIPT_EVENTS'])+' ',1)
"""+anchor,1)

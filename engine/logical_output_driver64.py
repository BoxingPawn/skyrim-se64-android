"""Bind the existing headless desktop declaration before DXGI enumeration."""

def patch_logical_output64(source):
    old = '  if(se_dxgi_provider_bind_window(c,child_dxgi,child_native_window.handle,child_native_window.native_window))return c->error;'
    if source.count(old) != 1:
        raise ValueError('logical output needs one declared-window DXGI bind')
    return source.replace(old, old+'\n  if(child_headless_profile()&&se_dxgi_provider_headless_output(c,child_dxgi,1))return c->error;', 1)

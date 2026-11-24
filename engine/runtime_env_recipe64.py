"""Forward optional driver runtime keys through the staged HOST runner copy.

Root's scripts stay untouched: the remote stager adapts its private recipe the
same way script_events_host64 does. The keys reach the guest container only via
its sh -c environment, so the generic _k forwarding tuple is the only anchor.

SE64_PRESENT_MIN_INTERVAL_MS - opt-in Present pacing floor (numeric).
SE64_SCRIPT_INPUT_DIAG       - observer-only menu landmarks, no injected input.
SE64_TURN_POLICY             - fifo / main-first turn scheduling experiment.
"""
def patch_runtime_env_recipe64(script):
    patched = "for _k in ('SE64_PRESENT_MIN_INTERVAL_MS', 'SE64_SCRIPT_INPUT_DIAG', 'SE64_TURN_POLICY', 'SE64_TURN_PRIORITY', 'SE64_PRESENT_VSYNC',"
    if patched in script:
        return script
    anchor = "for _k in ('SE64_TURN_PRIORITY', 'SE64_PRESENT_VSYNC',"
    if script.count(anchor) != 1:
        raise ValueError('driver env forwarding anchor changed')
    return script.replace(anchor, patched, 1)

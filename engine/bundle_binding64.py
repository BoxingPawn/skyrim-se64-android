"""Opt-in binding of function implementations owned by one private body DSO.

The bundle loader obtains public metadata/find functions with dlsym and calls
the ABI-checked entries stored in its records. Its generated se_f_* routines
must execute that bundle's own implementation, rather than another ELF's
single-entry translation. Existing driver export audits enforce that boundary.

Function-only symbolic binding preserves every exported symbol and all data
interposition, notably weak TLS identities. Undefined runtime/FP imports keep
their normal provider binding. No runtime/source/manifest token changes.
"""


def local_function_flags64(enabled=False):
    return ['-Wl,-Bsymbolic-functions'] if enabled else []


def local_function_profile64(enabled=False):
    return {'enabled': bool(enabled), 'default': False,
            'link_flags': local_function_flags64(enabled),
            'exports_preserved': True, 'data_binding_unchanged': True,
            'undefined_runtime_providers_unchanged': True}

import os
"""Pinned redistributable DLLs executed as original guest code (no bytes here).

d3dx9_42.dll x64 from the user's GOG __redist/DirectX/Aug2009_d3dx9_42_x64.cab, extracted
privately. Export stubs jump through a CPU-dispatch table. Its init (0x18005f548) copies the
generic table, reads HKLM Software\\Microsoft\\Direct3D DisablePSGP/DisableD3DXPSGP, checks
IsProcessorFeaturePresent(PF_XMMI) and compares the CPUID vendor with GenuineIntel. Declared
profile: values absent, SSE present, vendor GenuineIntel (the guest CPUID fixture) -> Intel table
(0x180222858). The first-call lazy stubs are not executed; import thunks tail-jump directly to
the table entries that init would select under this profile.
"""
D3DX9_42 = {
    'name': 'd3dx9_42.dll',
    'sha256': '1d6f5aa25ac2f1e55d3fd89cd5b33edd4de3709bf0353c75ab8645cebc087fa5',
    'private_path': os.environ.get('SE64_D3DX9_DLL', '/gog/d3dx9_42.dll'),
    'image_base': 0x180000000,
    'size_of_image': 0x275000,
    'exception_rva': 0x265000, 'exception_size': 0xa998,
    'executable_ranges': ((0x180001000, 0x18023eee6),),
    # SkyrimSE IAT thunk -> Intel-table implementation (MatrixTranspose: generic table entry).
    'thunks': {
        0x7001002390: (0x180222db4, 'D3DXVec3TransformCoord'),
        0x70010023a0: (0x180225e74, 'D3DXMatrixMultiplyTranspose'),
        0x70010023b0: (0x180222c48, 'D3DXVec3TransformNormal'),
        0x70010023c0: (0x180225fd1, 'D3DXVec3Normalize'),
        0x70010023d0: (0x180226056, 'D3DXPlaneNormalize'),
        0x70010023e0: (0x180225c11, 'D3DXMatrixMultiply'),
        0x70010023f0: (0x1800410c4, 'D3DXMatrixTranspose'),
        0x7001002400: (0x180222fec, 'D3DXMatrixInverse'),
        0x7001002410: (0x180222e8c, 'D3DXPlaneTransform'),
    },
}

# X3DAudio1_7.dll x64 from the user's GOG __redist/DirectX/Feb2010_X3DAudio_x64.cab, extracted
# privately. Pure leaf code without CPUID dispatch or .data references; X3DAudioCalculate calls
# msvcrt math through its own IAT. The mapped copy binds those IAT slots to the SkyrimSE UCRT
# math thunks of the same names (declared profile: msvcrt == the routed UCRT/native-libm
# behaviour); every other import slot gets a distinct stop address (0x7013000000 + 16*i) so a
# call reaches an explicit unresolved dispatch. DllMain/CRT init are not executed.
X3DAUDIO1_7 = {
    'name': 'X3DAudio1_7.dll',
    'sha256': '9460709339701ad471a5cabe6365355f4d586dc4fcb86507c1331839dc555446',
    'private_path': os.environ.get('SE64_X3DAUDIO_DLL', '/gog/X3DAudio1_7.dll'),
    'image_base': 0x400000,
    'size_of_image': 0x9000,
    'exception_rva': 0x6000, 'exception_size': 0x1f8,
    'executable_ranges': ((0x4010d0, 0x404651),),  # .text after the in-section IAT
    'thunks': {
        0x7001000c50: (0x4032a0, 'X3DAudioCalculate'),
        0x7001000c60: (0x401268, 'X3DAudioInitialize'),
    },
    'iat_bindings': {'tanf': 0x7001001e50, 'cosf': 0x7001001f70, 'acosf': 0x7001001f40,
                     'atan2f': 0x7001001e20, 'sin': 0x7001001f00, 'sinf': 0x7001001f60},
}
D3DX9_42['iat_bindings'] = {}
REDIST = (D3DX9_42, X3DAUDIO1_7)
# Reuse the very same typed import routes as the main image; do not introduce
# redist-only SEH implementations or leave their CRT lookup calls unresolved.
for _spec in REDIST:
    _spec['iat_bindings'].update({
        'RtlCaptureContext': 0x7001000770,
        'RtlLookupFunctionEntry': 0x7001000780,
        'RtlVirtualUnwind': 0x7001000790,
    })
REDIST_STOP_BASE = 0x7013000000


def mapped_image(spec, image):
    """Mapped image bytes (SizeOfImage) with IAT slots bound per spec; returns (bytes, bindings)."""
    data = bytearray(image.pe.get_memory_mapped_image())
    data += bytes(max(0, image.pe.OPTIONAL_HEADER.SizeOfImage - len(data)))
    bindings = []
    index = 0
    for d in getattr(image.pe, 'DIRECTORY_ENTRY_IMPORT', []):
        for i in d.imports:
            name = i.name.decode('ascii') if i.name else f'#{i.ordinal}'
            target = spec['iat_bindings'].get(name)
            if target is None:
                target = REDIST_STOP_BASE + 16 * index
            offset = i.address - image.base
            data[offset:offset + 8] = target.to_bytes(8, 'little')
            bindings.append({'dll': d.dll.decode('ascii'), 'name': name, 'slot': hex(i.address), 'target': hex(target)})
            index += 1
    return bytes(data), bindings

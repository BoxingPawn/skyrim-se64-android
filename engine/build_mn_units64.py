#!/usr/bin/env python3
"""Overlay-build a new lib-mnXX from lib-mnPREV by recompiling only the specified unit IDs."""
import argparse, glob, os, re, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import native_tier64

EXTRA_DECLS = """
#include "nt_mnfix64.h"
static int nt_lookup_fast64_shim(void);
int nt_1401dffd0(SeCpu*);
int nt_14021cd70(SeCpu*);
int nt_140261c70(SeCpu*);
int nt_1402ff1a0(SeCpu*);
int nt_1406358b0(SeCpu*);
int nt_14065c1b0(SeCpu*);
int nt_1406694e0(SeCpu*);
int nt_14069e900(SeCpu*);
int nt_1406ad780(SeCpu*);
int nt_1406d8f40(SeCpu*);
int nt_1407707f0(SeCpu*);
int nt_140cc8350(SeCpu*);
int nt_140ccbd00(SeCpu*);
int nt_140cf80d0(SeCpu*);
int nt_140cf8210(SeCpu*);
int nt_140cf8490(SeCpu*);
int nt_140cf84a0(SeCpu*);
int nt_140cf91d0(SeCpu*);
int nt_140d1dc10(SeCpu*);
int nt_140d1df90(SeCpu*);
int nt_140d1f6a0(SeCpu*);
int nt_140d1fce0(SeCpu*);
int nt_140d28f60(SeCpu*);
int nt_140d356a0(SeCpu*);
int nt_140d39950(SeCpu*);
int nt_140d39ef0(SeCpu*);
int nt_140d3bc70(SeCpu*);
int nt_140d41930(SeCpu*);
int nt_140e15e80(SeCpu*);
int nt_140e1ad80(SeCpu*);
int nt_140e1b440(SeCpu*);
int nt_140e29db0(SeCpu*);
int nt_140e2a290(SeCpu*);
int nt_140e2a300(SeCpu*);
int nt_140e2a740(SeCpu*);
int nt_140e2ac80(SeCpu*);
int nt_140e2b190(SeCpu*);
int nt_140e2b2b0(SeCpu*);
int nt_140e31f40(SeCpu*);
int nt_140e4d070(SeCpu*);
int nt_14147b200(SeCpu*);
int nt_14147b4d0(SeCpu*);
int nt_14147c1b0(SeCpu*);
int nt_14147c880(SeCpu*);
int nt_14147c970(SeCpu*);
int nt_1414b00d0(SeCpu*);
int nt_1414b0df0(SeCpu*);
int nt_1414b3b00(SeCpu*);
int nt_1414dd380(SeCpu*);
int nt_1414de0b0(SeCpu*);
int nt_1414df440(SeCpu*);
int nt_1414e06c0(SeCpu*);
int nt_1414e1130(SeCpu*);
int nt_1414ea410(SeCpu*);
int nt_1414ea920(SeCpu*);
int nt_1414ea9f0(SeCpu*);
int nt_1414edf60(SeCpu*);
int nt_1414f3b40(SeCpu*);
int nt_1414f4780(SeCpu*);
int nt_1414f4e30(SeCpu*);
int nt_1414f6100(SeCpu*);
int nt_1414f6d60(SeCpu*);
int nt_1414fbad0(SeCpu*);
int nt_1414fbeb0(SeCpu*);
int nt_1414fcb20(SeCpu*);
int nt_1414fcda0(SeCpu*);
int nt_1414fd460(SeCpu*);
int nt_1414fdf10(SeCpu*);
int nt_14150a7d0(SeCpu*);
int nt_14150aae0(SeCpu*);
int nt_141510100(SeCpu*);
SeNtFn64 nt_lookup_fast64(uint64_t);
static inline int se64_mf_nt_bridge_call64(SeCpu *C, uint64_t t, uint64_t r){ int brc=0; if(se64_nt_bridge_range64(t)&&se64_nt_bridge_try64(C,t,r,0,&brc)) return brc; return se_call(C,t,r); }
static inline int se64_mf_nt_se_call64(SeCpu *C, uint64_t t, uint64_t r){ return se_call(C,t,r); }
"""

def find_ndk_bin():
    for pat in [
        '/opt/android-ndk*/toolchains/llvm/prebuilt/linux-x86_64/bin',
        '/opt/ndk*/toolchains/llvm/prebuilt/linux-x86_64/bin',
        '/usr/local/android-ndk*/toolchains/llvm/prebuilt/linux-x86_64/bin',
    ]:
        ms = sorted(glob.glob(pat))
        if ms:
            return ms[-1]
    raise RuntimeError('NDK llvm bin dir not found')

def wrap_unit(src_path, dst_path):
    txt = open(src_path).read()
    m = re.search(r'#include\s+"native_tier64\.h"[^\n]*\n', txt)
    if not m:
        m = re.search(r'#include[^\n]*\n', txt)
    idx = m.end()
    decls = ['#include "nt_mnfix64.h"']
    for line in EXTRA_DECLS.splitlines():
        s = line.strip()
        if not s or s.startswith('#') or 'shim' in s:
            continue
        decls.append(s)
    txt = txt[:idx] + '\n'.join(decls) + '\n' + txt[idx:]
    applied = []
    for target, (kernel, _ranges) in native_tier64.MNFIX_MAIN_SPECS.items():
        fn = native_tier64.nt_name(target)
        sig = f'int {fn}(SeCpu *C){{'
        if sig in txt:
            txt = native_tier64.wrap_mnfixes_body(target, txt, kernel)
            applied.append(hex(target))
    open(dst_path, 'w').write(txt)
    return applied

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--prev', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--units', nargs='+', required=True, help='e.g. 0019 0020 0054')
    ap.add_argument('--ref-dynsym', default='/p/.work/tmp/mn-scratch/lib-mn37/libse64native.so')
    args = ap.parse_args()

    ntsrc = '/p/.work/tmp/ntcall-scratch/lib-nc2o/private/ntsrc'
    base_arm = '/p/.work/tmp/ntcall-scratch/lib-nc2o/private/ntarm'
    ndk_bin = find_ndk_bin()
    clang = sorted(glob.glob(f'{ndk_bin}/aarch64-linux-android*-clang'))[-1]
    objdump = f'{ndk_bin}/llvm-objdump'
    readelf = f'{ndk_bin}/llvm-readelf'
    nm = f'{ndk_bin}/llvm-nm'
    strip = f'{ndk_bin}/llvm-strip'
    print(f'NDK clang={clang}', flush=True)

    os.makedirs(f'{args.out}/ntarm', exist_ok=True)
    # Copy previous overlay objects
    for obj in glob.glob(f'{args.prev}/ntarm/*.o'):
        shutil.copy2(obj, f'{args.out}/ntarm/{os.path.basename(obj)}')

    c_files = []
    for u in args.units:
        src = f'{ntsrc}/nt_unit_{u}.c'
        dst = f'{args.out}/nt_unit_{u}.c'
        applied = wrap_unit(src, dst)
        print(f'u{u} applied={len(applied)}: {applied}', flush=True)
        c_files.append((u, dst, f'{args.out}/ntarm/nt_unit_{u}.o'))

    def compile_one(item):
        u, cpath, opath = item
        cmd = [
            clang, '-O2', '-fPIC', '-fvisibility=hidden',
            '-march=armv8.2-a+rcpc', '-mno-outline-atomics',
            f'-I{ntsrc}', '-I/p/.work/tmp/se64-wave3b',
            '-c', cpath, '-o', opath,
        ]
        subprocess.run(cmd, check=True)
        # Audit LRCPC2 on newly compiled .o
        out = subprocess.check_output([objdump, '-d', opath], text=True)
        bad = re.findall(r'\b(ldapur|stlur)\w*', out)
        assert len(bad) == 0, f'LRCPC2 found in u{u}: {bad[:5]}'
        return u

    print(f'=== Compiling {len(c_files)} units in parallel ===', flush=True)
    with ThreadPoolExecutor(max_workers=min(4, len(c_files))) as ex:
        list(ex.map(compile_one, c_files))

    # Build final 101-object list: base_arm overlaid with args.out/ntarm
    objs = {}
    for p in sorted(glob.glob(f'{base_arm}/*.o')):
        objs[os.path.basename(p)] = p
    for p in sorted(glob.glob(f'{args.out}/ntarm/*.o')):
        objs[os.path.basename(p)] = p
    obj_list = [objs[k] for k in sorted(objs.keys())]
    print(f'=== Linking {args.out} ({len(obj_list)} objects) ===', flush=True)

    so_path = f'{args.out}/libse64native.so'
    link_cmd = [
        clang, '-shared', '-Wl,-z,max-page-size=16384', '-Wl,-z,common-page-size=16384',
        '-Wl,--hash-style=gnu', '-Wl,-soname,libse64native.so',
        *obj_list, '/p/.work/tmp/ntlea/lib-lea2/private/softfloat-arm64.a', '-lm',
        '-o', so_path,
    ]
    subprocess.run(link_cmd, check=True)
    subprocess.run([strip, '--strip-debug', so_path], check=True)

    # Audits
    def dynsym_def(p):
        out = subprocess.check_output([nm, '-D', '--defined-only', p], text=True)
        return sorted(l.split()[-1] for l in out.splitlines() if l.strip())
    def dynsym_undef(p):
        out = subprocess.check_output([nm, '-D', '-u', p], text=True)
        return sorted(l.split()[-1] for l in out.splitlines() if l.strip())

    d_new = dynsym_def(so_path)
    d_ref = dynsym_def(args.ref_dynsym)
    assert d_new == d_ref, f'DYNSYM mismatch: +{set(d_new)-set(d_ref)} -{set(d_ref)-set(d_new)}'
    print('DYNSYM_IDENTICAL', flush=True)

    u_new = dynsym_undef(so_path)
    u_prev = dynsym_undef(f'{args.prev}/libse64native.so')
    assert u_new == u_prev, f'UNDEF mismatch vs prev: +{set(u_new)-set(u_prev)} -{set(u_prev)-set(u_new)}'
    print('UNDEF_IDENTICAL_VS_PREV', flush=True)

    ph = subprocess.check_output([readelf, '-lW', so_path], text=True)
    for l in ph.splitlines():
        if 'LOAD' in l:
            print(l, flush=True)
            assert l.strip().endswith('0x4000'), f'Bad LOAD align: {l}'

    # Check _orig symbols for newly wrapped targets
    all_syms = subprocess.check_output([nm, '--defined-only', so_path], text=True)
    for u, _, _ in c_files:
        for va in ['140512490', '140d1f4f0', '140d46c20', '140504130']:
            pass
    for va in ['140512490', '140d1f4f0', '140d46c20', '140504130']:
        if f'nt_{va}_orig' in all_syms:
            print(f'ORIG_SYM_OK: nt_{va}_orig', flush=True)
    print('MN_BUILD_AUDIT_PASS', flush=True)

if __name__ == '__main__':
    main()

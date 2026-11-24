"""Prepare a private exact-source memory-inlining or HOST TLS overlay.

The complete original registry remains in its authenticated required dependency.
Only sampled, manifest-owned, non-x87 entries are compiled again. Availability
and binding counts are not execution coverage. No global release is selected.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys


def sha(path):
    with Path(path).open('rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()


def prepare(canonical, baseline, samples, output, limit=1024, tlsdesc=False,
            inline_memory=True):
    canonical, baseline, output = map(Path,(canonical,baseline,output))
    if not 1 <= limit <= 4096:raise ValueError('sample limit must be 1..4096')
    if not inline_memory and not tlsdesc:
        raise ValueError('a TLS-only profile requires tlsdesc')
    if output.exists():raise ValueError('refuse to replace an existing profile')
    report=json.loads((canonical/'host-o1/compile-report.json').read_text())
    manifest=json.loads((canonical/'bundle/manifest.json').read_text())
    if not report['complete'] or sha(baseline)!=report['library_sha256']:
        raise ValueError('baseline library does not match the completed canonical build')
    if sha(canonical/'bundle/manifest.json')!=report['manifest_sha256']:
        raise ValueError('canonical manifest differs from the compiled baseline')
    source=canonical/'bundle/src'
    if sha(source/'runtime.h')!=manifest['runtime_sha256']:
        raise ValueError('runtime pin differs from the canonical sources')
    by={int(e['target'],16):e for e in manifest['entries']}
    selected=[];excluded=[];seen=set()
    for row in samples:
        target=int(row['target'],16)
        if target in seen:continue
        seen.add(target)
        if target not in by:
            excluded.append({'target':hex(target),'reason':'not a canonical entry'});continue
        body=source/('body_%016x.c'%target)
        if '#include "x87_64.h"' in body.read_text():
            excluded.append({'target':hex(target),'reason':'retain original x87 TLS group'});continue
        selected.append(target)
        if len(selected)==limit:break
    if not selected:raise ValueError('no sampled non-x87 canonical entries')
    selected.sort()
    (output/'bundle/src').mkdir(parents=True)
    for header in source.glob('*.h'):shutil.copy2(header,output/'bundle/src'/header.name)
    body_hashes={}
    for target in selected:
        name='body_%016x.c'%target;shutil.copy2(source/name,output/'bundle/src'/name)
        body_hashes[name]=sha(source/name)
        if sha(output/'bundle/src'/name)!=body_hashes[name]:raise ValueError('canonical copy changed')
    profile={'format':'exact-source-sampled-inline-memory-1',
             'baseline_library_sha256':sha(baseline),
             'baseline_manifest_sha256':sha(canonical/'bundle/manifest.json'),
             'runtime_sha256':manifest['runtime_sha256'],
             'selected':[hex(t) for t in selected], 'excluded':excluded,
             'body_sha256':body_hashes,'canonical_body_bytes_unchanged':True,
             'compiler_addition':'-DSE64_INLINE_MEMORY=1',
             'no_guest_work_skipped':True,'availability_is_not_coverage':True}
    if tlsdesc:
        profile['host_tlsdesc']=True
        profile['additional_host_flag']='-mtls-dialect=gnu2'
    if not inline_memory:
        # Preserve old profile identities and defaults. This separate opt-in
        # isolates TLS lowering from the earlier combined inlining experiment.
        profile['format']='exact-source-sampled-tlsdesc-1'
        profile['compiler_addition']='-mtls-dialect=gnu2'
        profile['inline_memory']=False
    identity=hashlib.sha256(json.dumps(profile,sort_keys=True).encode()).hexdigest()
    profile['overlay_id']=identity
    (output/'bundle/src/bundle_table.c').write_text('#include "body_abi64.h"\nconst char *se_body_bundle_identity64(void){return "'+identity+'";}\n')
    local=dict(manifest,entries=[by[t] for t in selected],count=len(selected))
    (output/'bundle/manifest.json').write_text(json.dumps(local,indent=2)+'\n')
    (output/'profile.json').write_text(json.dumps(profile,indent=2)+'\n')
    (output/'targets.txt').write_text(''.join(e['target'][2:]+' '+e['image_sha256']+' '+e['source_sha256']+'\n' for e in manifest['entries']))
    (output/'selected.txt').write_text(''.join('%x\n'%t for t in selected))
    (output/'baseline').mkdir();shutil.copy2(baseline,output/'baseline/libse64baseline.so')
    return profile


def compile_profile(output, source, cc, softfloat, jobs=4, tlsdesc=False,
                    inline_memory=True):
    output,source=Path(output),Path(source)
    profile=json.loads((output/'profile.json').read_text())
    if (bool(profile.get('host_tlsdesc',False)) != bool(tlsdesc) or
            profile.get('inline_memory',True) != inline_memory):
        raise ValueError('compiler switches differ from the prepared profile')
    command=[sys.executable,str(source/'bundle_compile64.py'),'--bundle',str(output/'bundle'),
             '--output',str(output/'host-o1'),'--cache',str(output/'object-cache'),
             '--cc',cc,'--opt','1','--cflag=-ftls-model=global-dynamic',
             '--cflag=-fno-inline-functions',
             *(['--cflag=-DSE64_INLINE_MEMORY=1'] if inline_memory else []),
             '--jobs',str(jobs),'--group-bodies','50','--group-bytes','524288',
             '--timeout','600','--deadline','1200','--include',str(source),
             '--softfloat',str(softfloat),'--ldflag=-Wl,--no-as-needed',
             '--ldflag=-L'+str(output/'baseline'),'--ldflag=-l:libse64baseline.so',
             '--ldflag=-Wl,-rpath,$ORIGIN']
    if tlsdesc:command.append('--cflag=-mtls-dialect=gnu2')
    subprocess.run(command,check=True)
    shutil.copy2(output/'baseline/libse64baseline.so',output/'host-o1/libse64baseline.so')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--canonical',type=Path,required=True);p.add_argument('--baseline',type=Path,required=True)
    p.add_argument('--samples',type=Path,required=True);p.add_argument('--output',type=Path,required=True)
    p.add_argument('--source',type=Path,default=Path(__file__).parent);p.add_argument('--cc',default='clang')
    p.add_argument('--softfloat',type=Path,required=True);p.add_argument('--jobs',type=int,default=4)
    p.add_argument('--limit',type=int,default=1024);p.add_argument('--prepare-only',action='store_true')
    p.add_argument('--tlsdesc',action='store_true',help='HOST-only; compiler must support gnu2, never silently fall back')
    p.add_argument('--tlsdesc-only',action='store_true',help='HOST-only isolated TLS profile; implies --tlsdesc and retains ordinary memory helpers')
    a=p.parse_args();tlsdesc=a.tlsdesc or a.tlsdesc_only;inline_memory=not a.tlsdesc_only
    profile=prepare(a.canonical,a.baseline,json.loads(a.samples.read_text()),a.output,a.limit,tlsdesc,inline_memory)
    print(json.dumps({'selected':len(profile['selected']),'excluded':len(profile['excluded']),
                      'overlay_id':profile['overlay_id']}),flush=True)
    if not a.prepare_only:compile_profile(a.output,a.source,a.cc,a.softfloat,a.jobs,tlsdesc,inline_memory)

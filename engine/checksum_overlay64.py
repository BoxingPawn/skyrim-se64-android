"""Build a private, complete-registry checksum overlay over a pinned base DSO.

Only two authenticated body TUs are derived. The baseline is a required ELF
DT_NEEDED dependency with a distinct basename; every other root/interior label
retains its exact record, entry and ABI. No runtime/bundle cache is rewritten.
Original body material and library payloads must stay outside this checkout.
"""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
from native_checksum64 import ROOTS, MAIN_SHA, PINNED_SOURCE_SHA256, derive

BASE_NAME='libse64bodybaseline.so'

def sha(path):
    with Path(path).open('rb')as f:return hashlib.file_digest(f,'sha256').hexdigest()


def registry_source(profile, entries):
    rows=[]
    for e in entries:
        root=int(e['target'],16);name=f'body_{root:016x}'
        rows.append(f'{{UINT64_C({root:#x}),"{e["image_sha256"]}","{e["source_sha256"]}",se_body_abi_{name},se_body_entry_{name}}}')
    declarations='\n'.join(f'extern const SeBodyAbi64*se_body_abi_body_{r:016x}(void);\nextern int se_body_entry_body_{r:016x}(SeCpu*);'for r in ROOTS)
    text=r'''#define _GNU_SOURCE
#include "body_bundle64.h"
#include <limits.h>
#include <errno.h>
DECLARATIONS
static const SeBodyBundleRecord64 replacements[]={REPLACEMENTS};
static pthread_once_t base_once=PTHREAD_ONCE_INIT;
static void*base_handle;
static SeBodyBundleFind64 base_find;
static SeBodyBundleFindLabel64 base_label;
static SeBodyBundleRuntime64 base_runtime;
static SeBodyBundleNearest64 base_nearest;
static SeBodyBundleCount64 base_count,base_labels;
static int base_valid;
static void initialize_base(void){
 int saved_errno=errno;Dl_info info;char path[PATH_MAX];
 if(!dladdr((void*)&initialize_base,&info)||!info.dli_fname)goto done;
 const char*last=strrchr(info.dli_fname,'/');size_t directory=last?(size_t)(last-info.dli_fname)+1:0;
 if(directory+sizeof("BASE_NAME")>sizeof path)goto done;
 memcpy(path,info.dli_fname,directory);memcpy(path+directory,"BASE_NAME",sizeof("BASE_NAME"));
 base_handle=dlopen(path,RTLD_NOW|RTLD_LOCAL);if(!base_handle)goto done;
 #define RESOLVE(slot,name) do{void*p=dlsym(base_handle,name);memcpy(&(slot),&p,sizeof(slot));if(!(slot))goto done;}while(0)
 RESOLVE(base_find,"se_body_bundle_find64");RESOLVE(base_label,"se_body_bundle_find_label64");
 RESOLVE(base_runtime,"se_body_bundle_runtime_sha256");RESOLVE(base_nearest,"se_body_bundle_nearest64");
 RESOLVE(base_count,"se_body_bundle_count64");RESOLVE(base_labels,"se_body_bundle_label_count64");
 #undef RESOLVE
 if(strcmp(base_runtime(),"RUNTIME_SHA")||base_count()!=BASE_COUNT)goto done;
 for(size_t i=0;i<sizeof replacements/sizeof replacements[0];++i){
  const SeBodyBundleRecord64*own=&replacements[i],*old=base_find(own->target);
  if(!old||old->target!=own->target||strcmp(old->image_sha256,own->image_sha256)||strcmp(old->source_sha256,own->source_sha256)||
     !se_body_bundle_manifest_ok64(old->abi(),own->target,own->image_sha256,"RUNTIME_SHA",own->source_sha256)||
     !se_body_bundle_manifest_ok64(own->abi(),own->target,own->image_sha256,"RUNTIME_SHA",own->source_sha256))goto done;
 }
 base_valid=1;
 fprintf(stderr,"native_checksum_overlay64 profile=PROFILE_ID records=%zu overrides=2 default_enabled=DEFAULT_ON baseline_sha256=BASE_SHA\n",base_count());
 done:
 if(!base_valid)fprintf(stderr,"native_checksum_overlay_stop64 profile=PROFILE_ID baseline_admission_failed=1\n");
 errno=saved_errno;
}
static const SeBodyBundleRecord64*replace_record(const SeBodyBundleRecord64*r){
 if(r)for(size_t i=0;i<sizeof replacements/sizeof replacements[0];++i)if(r->target==replacements[i].target)return &replacements[i];
 return r;
}
const SeBodyBundleRecord64*se_body_bundle_find64(uint64_t target){pthread_once(&base_once,initialize_base);return base_valid?replace_record(base_find(target)):NULL;}
const SeBodyBundleRecord64*se_body_bundle_find_label64(uint64_t target){pthread_once(&base_once,initialize_base);return base_valid?replace_record(base_label(target)):NULL;}
const char*se_body_bundle_runtime_sha256(void){return "RUNTIME_SHA";}
const char*se_body_bundle_identity64(void){return "PROFILE_ID";}
size_t se_body_bundle_count64(void){pthread_once(&base_once,initialize_base);return base_valid?base_count():0;}
size_t se_body_bundle_label_count64(void){pthread_once(&base_once,initialize_base);return base_valid?base_labels():0;}
uint64_t se_body_bundle_nearest64(uint64_t target){pthread_once(&base_once,initialize_base);return base_valid?base_nearest(target):0;}
'''
    for k,v in {'DECLARATIONS':declarations,'REPLACEMENTS':','.join(rows),'BASE_NAME':BASE_NAME,
                'RUNTIME_SHA':profile['runtime_sha256'],'BASE_COUNT':str(profile['base_count']),
                'PROFILE_ID':profile['identity'],'DEFAULT_ON':str(int(profile['default_enabled'])),
                'BASE_SHA':profile['baseline_sha256']}.items():text=text.replace(k,v)
    return text


def prepare(canonical, manifest_path, baseline, output, default_enabled=False, diagnostics=False):
    canonical,manifest_path,baseline,output=map(Path,(canonical,manifest_path,baseline,output))
    source=Path(__file__).resolve().parent
    if output.resolve().is_relative_to(source):raise ValueError('private output must remain outside source checkout')
    if output.exists():raise ValueError('refuse to replace an existing overlay')
    manifest=json.loads(manifest_path.read_text());entries=manifest['entries']
    if len(entries)!=manifest['count']or len({r['target']for r in entries})!=len(entries):raise ValueError('base manifest count/duplicates')
    if sha(canonical/'runtime.h')!=manifest['runtime_sha256']:raise ValueError('captured runtime differs from manifest')
    selected=[r for r in entries if int(r['target'],16)in ROOTS]
    if len(selected)!=len(ROOTS)or any(r['image_sha256']!=MAIN_SHA for r in selected):raise ValueError('pinned original entries required')
    # Admit the raw captured source, before adding native includes/branches.
    derived={}
    for e in selected:
        root=int(e['target'],16);p=canonical/f'body_{root:016x}.c'
        if sha(p)not in PINNED_SOURCE_SHA256[root]:raise ValueError('captured checksum source identity mismatch')
        derived[p.name]=derive(p.read_text(),root)
    profile={'format':'se64-native-checksum-overlay-1','baseline_sha256':sha(baseline),
             'baseline_manifest_sha256':sha(manifest_path),'baseline_basename':BASE_NAME,
             'base_count':manifest['count'],'runtime_sha256':manifest['runtime_sha256'],
             'selected':selected,'default_enabled':bool(default_enabled),'diagnostics':bool(diagnostics),
             'fallback_registry_unchanged':True,'availability_is_not_coverage':True,
             'support_sha256':{p:sha(source/p)for p in('native_checksum64.h','nativelib_copy64.h','checksum_overlay64.py','body_bundle64.h')},
             'canonical_sha256':{p.name:sha(p)for p in canonical.glob('*.h')},
             'derived_sha256':{name:hashlib.sha256(text.encode()).hexdigest()for name,text in derived.items()}}
    profile['identity']=hashlib.sha256(json.dumps(profile,sort_keys=True).encode()).hexdigest()
    (output/'src').mkdir(parents=True);(output/'baseline').mkdir()
    for p in canonical.glob('*.h'):shutil.copy2(p,output/'src'/p.name)
    for name in('native_checksum64.h','nativelib_copy64.h','body_bundle64.h'):shutil.copy2(source/name,output/'src'/name)
    for name,text in derived.items():(output/'src'/name).write_text(text)
    (output/'src/overlay_table.c').write_text(registry_source(profile,selected))
    # A caller may transport the frozen baseline separately; this symlink never
    # relabels its content/SONAME and is SHA-checked again before compilation.
    (output/'baseline'/BASE_NAME).symlink_to(baseline.resolve())
    (output/BASE_NAME).symlink_to(Path('baseline')/BASE_NAME)
    (output/'profile.json').write_text(json.dumps(profile,indent=2)+'\n')
    return profile


def compile_overlay(output,cc,flags):
    import shlex
    output=Path(output);profile=json.loads((output/'profile.json').read_text());src=output/'src'
    if sha(output/'baseline'/BASE_NAME)!=profile['baseline_sha256']:raise ValueError('baseline library changed')
    command=shlex.split(cc)+['-std=gnu11','-O2','-ffp-contract=off','-fno-fast-math','-fno-strict-aliasing','-pthread','-fPIC','-fno-inline-functions','-ftls-model=global-dynamic',
        '-DSE64_TAIL_TRAMPOLINE=1','-DSE64_REGION_INDEX=1','-DSE64_REGION_LOOKUP64=1',
        '-DSE64_NATIVE_CHECKSUM_DEFAULT64='+str(int(profile['default_enabled'])),
        '-DSE64_NATIVE_CHECKSUM_DIAGNOSTICS='+str(int(profile['diagnostics'])),
        '-I'+str(src),*flags,'-shared',*[str(src/f'body_{root:016x}.c')for root in ROOTS],str(src/'overlay_table.c'),
        '-Wl,-Bsymbolic-functions','-Wl,--no-as-needed','-L'+str(output/'baseline'),'-l:'+BASE_NAME,
        '-Wl,-rpath,$ORIGIN','-Wl,-soname,libse64bodybundle.so','-ldl','-lm','-o',str(output/'libse64bodybundle.so')]
    subprocess.run(command,check=True)
    receipt={'command':command,'profile_identity':profile['identity'],'library_sha256':sha(output/'libse64bodybundle.so')}
    (output/'compile.json').write_text(json.dumps(receipt,indent=2)+'\n')
    return receipt


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--canonical',type=Path,required=True);p.add_argument('--manifest',type=Path,required=True)
    p.add_argument('--baseline',type=Path,required=True);p.add_argument('--output',type=Path,required=True)
    p.add_argument('--cc',default='gcc');p.add_argument('--cflag',action='append',default=[])
    p.add_argument('--default-enabled',action='store_true');p.add_argument('--diagnostics',action='store_true');p.add_argument('--prepare-only',action='store_true')
    a=p.parse_args();profile=prepare(a.canonical,a.manifest,a.baseline,a.output,a.default_enabled,a.diagnostics)
    if not a.prepare_only:compile_overlay(a.output,a.cc,a.cflag)
    print(json.dumps(dict(identity=profile['identity'],entries=profile['base_count'],default_enabled=profile['default_enabled'])))

if __name__=='__main__':main()

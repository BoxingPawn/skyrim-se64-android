"""Root integration candidate: serialize a truthful selected-profile INI record.

This extends the declared headless client size and serializes a truthful
configuration record. Original guest reads consume the staged file normally;
no CPU value or guest instruction flow is patched.
The selected dump is NOT the default prefix oracle. Default output stays exact.
Root owns child_pool_probe.py; apply prefs-profile-routing64.patch to integrate.
"""
OLD = ('if(lstat("./Documents/My Games/Skyrim Special Edition GOG/SkyrimPrefs.ini",&st)>=0||errno!=ENOENT)return 7;'
       'fixture_files[2]=1;')
NEW = r'''{
 const char *se64_prefs_profile=getenv("SE64_PREFS_PROFILE");
 if(se64_prefs_profile&&*se64_prefs_profile&&strcmp(se64_prefs_profile,"default")){
  if(strcmp(se64_prefs_profile,"low-1280x800")&&strcmp(se64_prefs_profile,"low-1600x1000"))return 7;
  if(lstat("./Documents/My Games/Skyrim Special Edition GOG/SkyrimPrefs.ini",&st)||!S_ISREG(st.st_mode)||st.st_size<1||st.st_size>65536)return 7;
  fixture_files[2]=(uint64_t)st.st_size;
  fprintf(stderr,"se64_prefs_profile_record name=%s bytes=%llu default_prefix_oracle=0\n",se64_prefs_profile,(unsigned long long)fixture_files[2]);
 }else{''' + OLD + '}}'


def _patch_record64(source):
    if source.count(OLD) != 1 or 'se64_prefs_profile_record name=' in source:
        raise ValueError('expected exactly one unmodified preferences absence guard')
    return source.replace(OLD, NEW, 1)

# Embedded in generated C: no new C staging dependency and no SeCpu ABI change.
# Root still chooses whether to install this adapter in its generation chain.
from pathlib import Path
WINDOW_HELPERS = Path(__file__).with_name('prefs_window_profile64.h').read_text()
WINDOW_REPLACEMENTS = (
    ('if(width!=1920||height!=1080)return c->error=SE_TARGET;',
     'if(!se_prefs_window_matches64(getenv("SE64_PREFS_PROFILE"),width,height))return c->error=SE_TARGET;'),
    ('*width=1920;*height=1080;return 1;',
     'return se_prefs_window_size64(getenv("SE64_PREFS_PROFILE"),width,height);'),
    ('if(request.width!=1920||request.height!=1080)return c->error=SE_TARGET;',
     'if(!se_prefs_window_matches64(getenv("SE64_PREFS_PROFILE"),request.width,request.height))return c->error=SE_TARGET;'),
    ('int width=1920,height=1080;\n if(!child_headless_profile()&&!se_native_sdl_client_size',
     'int width=1920,height=1080;\n if(child_headless_profile()&&!se_prefs_window_size64(getenv("SE64_PREFS_PROFILE"),&width,&height))return c->error=SE_TARGET;\n if(!child_headless_profile()&&!se_native_sdl_client_size'),
)


def patch_prefs_profile64(source):
    source = _patch_record64(source)
    anchor = '#include "guest_threads.h"'
    if source.count(anchor) != 1 or 'SE64_PREFS_WINDOW_PROFILE64_H' in source:
        raise ValueError('expected one unmodified guest_threads include')
    source = source.replace(anchor, anchor + '\n' + WINDOW_HELPERS, 1)
    for old, new in WINDOW_REPLACEMENTS:
        if source.count(old) != 1:
            raise ValueError('expected exactly one window-profile anchor: ' + old[:80])
        source = source.replace(old, new, 1)
    return source

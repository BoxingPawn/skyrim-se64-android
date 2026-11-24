#!/bin/sh
# Fail the APK build if a Java native method has no exported JNI entry point
# in the packaged SDL2 or main libraries. Run after javac, before D8/packaging.
set -eu
classes=${1:?compiled class directory required}
libs=${2:?directory with libSDL2.so and libmain.so required}
nm=${SE64_LLVM_NM:-}
if [ -z "$nm" ]; then
    if command -v llvm-nm >/dev/null 2>&1; then nm=llvm-nm
    elif command -v nm >/dev/null 2>&1; then nm=nm
    else echo 'missing llvm-nm (set SE64_LLVM_NM)' >&2; exit 2
    fi
fi
python3 - "$classes" "$libs" "$nm" <<'PY'
import os, re, subprocess, sys
classes, libs, nm = sys.argv[1:]
java_classes = []
for root, _, files in os.walk(classes):
    for name in files:
        if name.endswith('.class') and name != 'module-info.class':
            path = os.path.join(root, name)
            cls = os.path.relpath(path, classes)[:-6].replace(os.sep, '.')
            java_classes.append((cls, path))
exports = set()
for lib in ('libSDL2.so', 'libmain.so'):
    path = os.path.join(libs, lib)
    if not os.path.isfile(path):
        raise SystemExit('missing native library: ' + path)
    text = subprocess.check_output([nm, '-D', path], text=True, errors='replace')
    for line in text.splitlines():
        symbol = line.split()[-1] if line.split() else ''
        if symbol.startswith('Java_'):
            exports.add(symbol)

def jni_escape(s):
    out=[]
    for c in s:
        if c == '/': out.append('_')
        elif c == '_': out.append('_1')
        elif c == ';': out.append('_2')
        elif c == '[': out.append('_3')
        elif c.isalnum() and ord(c) < 128: out.append(c)
        else: out.append('_0%04x' % ord(c))
    return ''.join(out)
def argument_descriptor(desc):
    args=desc[1:desc.index(')')]
    result=[]; i=0
    while i < len(args):
        start=i
        while args[i] == '[': i+=1
        if args[i] == 'L': i=args.index(';',i)+1
        else: i+=1
        result.append(args[start:i])
    return result
missing=[]
native_count=0
for cls, path in sorted(java_classes):
    out=subprocess.check_output(['javap','-p','-s','-classpath',classes,cls], text=True, errors='replace')
    owner='Java_'+jni_escape(cls.replace('.','/'))+'_'
    lines=out.splitlines()
    native=[]
    for i,line in enumerate(lines):
        if ' native ' not in (' '+line+' ') and not re.search(r'\bnative\s+[^;]+;', line):
            continue
        m=re.search(r'\b([A-Za-z_$][\w$]*)\s*\([^;]*\)\s*;', line)
        if not m:
            continue
        desc=''
        for tail in lines[i+1:i+4]:
            dm=re.search(r'^\s*descriptor:\s*(\S+)',tail)
            if dm: desc=dm.group(1); break
        if not desc:
            missing.append((owner+m.group(1),cls,'could not parse javap descriptor'))
        else: native.append((m.group(1),desc))
    native_count += len(native)
    counts={}
    for name,_ in native: counts[name]=counts.get(name,0)+1
    for name,desc in native:
        symbol=owner+jni_escape(name)
        if counts[name] > 1:
            symbol += '__' + ''.join(jni_escape(x) for x in argument_descriptor(desc))
        if symbol not in exports:
            missing.append((symbol,cls,desc))
if missing:
    for symbol, cls, detail in missing:
        print('missing JNI export:',symbol,'from',cls,detail,file=sys.stderr)
    raise SystemExit(1)
print('JNI exports verified:', native_count, 'native methods across', len(java_classes), 'classes')
PY

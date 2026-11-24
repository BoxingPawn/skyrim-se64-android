"""Compile upstream video shaders locally; no original game shader payloads."""
import pathlib,struct,sys,subprocess
compiler,source,output,name,stage=sys.argv[1:]
spirv=output+'.spv'
if pathlib.Path(compiler).name=='glslangValidator':args=[compiler,'-V','-S',stage,'--target-env','vulkan1.0',source,'-o',spirv]
else:args=[compiler,'--target-env=vulkan1.0','-fshader-stage='+stage,source,'-o',spirv]
subprocess.run(args,check=True)
data=pathlib.Path(spirv).read_bytes()
if len(data)%4 or not data.startswith(b'\x03\x02\x23\x07') or not name.isidentifier():raise ValueError('invalid shader/header name')
words=struct.unpack('<'+'I'*(len(data)//4),data)
pathlib.Path(output).write_text('#pragma once\n#include <stdint.h>\nconst uint32_t '+name+'[]={\n'+',\n'.join('0x%08x'%w for w in words)+'\n};\n')

"""Game-like rows for the original X3DAudio1_7 oracle (no bytes here; rows stay private).

Static analysis of the single SkyrimSE.exe X3DAudioCalculate call site (0x140cc1761; import
thunk 0x140cc2e4e; IAT 0x141750c28) and its fill path:
 - X3DAudioInitialize(0x140cbec1e): SpeakerChannelMask = 0x3F (5.1), SpeedOfSound =
   24041.564453125f (const 0x46bbd321), instance at manager+0x60.
 - flags = 0x3D (MATRIX|LPF_DIRECT|LPF_REVERB|REVERB|DOPPLER); no DELAY/EMITTER_ANGLE/
   ZEROCENTER/REDIRECT_TO_LFE.
 - DSP (sound+0x130): pMatrixCoefficients = heap 4*Src*Dst; SrcChannelCount = sound
   channel count (word at sounddata+0x22, 1 or 2); DstChannelCount = manager+0x74 (6).
 - Emitter (sound+0x168): pCone never stored (NULL); OrientFront/OrientTop (+0x08/+0x14)
   not written for mono sources; Position (+0x20, sound+0x188) = projected virtual
   position, 2D sounds pinned to the listener position; Velocity (+0x2C); ChannelRadius
   (+0x38); +0x3C/+0x44 floats from the sound template; ChannelCount (+0x40) = Src;
   pChannelAzimuths (+0x48) = static zero table 0x1431cbbb0; all curve pointers NULL
   (default curves); CurveDistanceScaler (+0x78)/DopplerScaler (+0x7C) from template.
   DLL layout confirmed by instrumented Unicorn read trace of the private original:
   mono+cone0 reads only +0x20..0x44; multi-channel also reads +0x08..0x1C/+0x44/+0x48.
Row format = x3d_oracle.py (check_x3daudio_lifted64.c)."""
import sys,struct,math,random
sys.path.insert(0,'tools/se64')
from unicorn import *
from unicorn.x86_const import *
from pe64 import Image
import redist64 as R
out_path,count=sys.argv[1],int(sys.argv[2])
# profile 'game' (default, byte-identical to the first 3000-row run): src 1|2 -> dst 6.
# profile 'wide': adds the remaining realistic channel classes from the task goal
# (src 6 multi-channel emitters; dst 2 / mask 0x3 stereo instances) under the same
# fixed game flags 0x3D; azimuth tables get zero / evenly-spread / random classes.
profile=sys.argv[3] if len(sys.argv)>3 else 'game'
spec=R.X3DAUDIO1_7;im=Image(spec['private_path']);image,_=R.mapped_image(spec,im)
libm=ctypes=None
import ctypes
libm=ctypes.CDLL('libm.so.6')
for n in('tanf','cosf','acosf','sinf'):getattr(libm,n).restype=ctypes.c_float;getattr(libm,n).argtypes=[ctypes.c_float]
libm.atan2f.restype=ctypes.c_float;libm.atan2f.argtypes=[ctypes.c_float,ctypes.c_float];libm.sin.restype=ctypes.c_double;libm.sin.argtypes=[ctypes.c_double]
MATH={v:k for k,v in spec['iat_bindings'].items()}
u=Uc(UC_ARCH_X86,UC_MODE_64);u.mem_map(spec['image_base'],spec['size_of_image']);u.mem_write(spec['image_base'],image)
STACK=0x10000000;DATA=0x20000000;RET=0x30000000;THUNK=0x7001000000
u.mem_map(STACK,0x10000);u.mem_map(DATA,0x2000);u.mem_map(RET,0x1000);u.mem_write(RET,b'\xf4');u.mem_map(THUNK,0x3000);u.mem_write(THUNK,b'\xc3'*0x3000)
def f32(b):return struct.unpack('<f',struct.pack('<I',b&0xffffffff))[0]
def b32(x):return struct.unpack('<I',struct.pack('<f',x))[0]
def set_lo(reg,v,n):
    old=u.reg_read(reg).to_bytes(16,'little');u.reg_write(reg,int.from_bytes(v.to_bytes(n,'little')+old[n:],'little'))
calls=[]
def hook(uc,addr,size,_):
    n=MATH.get(addr)
    if n is None:raise SystemExit('unbound thunk %x'%addr)
    names=['tanf','cosf','acosf','atan2f','sin','sinf'];x0=int.from_bytes(uc.reg_read(UC_X86_REG_XMM0).to_bytes(16,'little')[:8],'little');x1=int.from_bytes(uc.reg_read(UC_X86_REG_XMM1).to_bytes(16,'little')[:8],'little')
    if n=='sin':set_lo(UC_X86_REG_XMM0,struct.unpack('<Q',struct.pack('<d',libm.sin(struct.unpack('<d',struct.pack('<Q',x0))[0])))[0],8)
    elif n=='atan2f':set_lo(UC_X86_REG_XMM0,b32(libm.atan2f(f32(x0),f32(x1))),4)
    else:set_lo(UC_X86_REG_XMM0,b32(getattr(libm,n)(f32(x0))),4)
    calls.append(struct.pack('<IIQQQ',names.index(n),0,x0,x1,int.from_bytes(uc.reg_read(UC_X86_REG_XMM0).to_bytes(16,'little')[:8],'little')))
u.hook_add(UC_HOOK_CODE,hook,begin=THUNK,end=THUNK+0x2fff)
bad=[]
u.hook_add(UC_HOOK_MEM_WRITE_UNMAPPED,lambda uc,acc,addr,size,val,_:(bad.append((hex(addr),hex(uc.reg_read(UC_X86_REG_RIP)))),False)[1])
def call(addr,regs,stack_args=()):
    rsp=STACK+0x7ff8;u.mem_write(rsp,struct.pack('<Q',RET))
    for i,a in enumerate(stack_args):u.mem_write(rsp+0x28+8*i,struct.pack('<Q',a))
    u.reg_write(UC_X86_REG_RSP,rsp)
    for r,v in regs.items():u.reg_write(r,v)
    u.reg_write(UC_X86_REG_MXCSR,0x1f80);u.emu_start(addr,RET,count=2000000)
rng=random.Random(0x3da6a2e)
MASK,SPEED,FLAGS=0x3f,24041.564453125,0x3d
def unit(yaw,pitch=0.0):
    return (math.cos(yaw)*math.cos(pitch),math.sin(yaw)*math.cos(pitch),math.sin(pitch))
rows=[]
for n in range(count):
    data=bytearray(0x900);P=lambda off,fmt,*v:struct.pack_into(fmt,data,off,*v)
    src=rng.choice([1,1,1,2]);dst=6;mask=MASK
    if profile=='wide':
        src=rng.choice([1,1,2,2,6,6,6]);dst=6 if rng.random()<0.75 else 2;mask=0x3f if dst==6 else 0x3
    # listener: camera yaw around Z (game Z-up), top = +Z, world-scale position, mostly still
    lyaw=rng.uniform(-math.pi,math.pi);lpitch=rng.uniform(-0.6,0.6)
    lfront=unit(lyaw,lpitch);ltop=(0.0,0.0,1.0)
    lpos=[rng.uniform(-50000,50000) for _ in range(3)]
    lvel=[0.0,0.0,0.0] if rng.random()<0.8 else [rng.uniform(-2000,2000) for _ in range(3)]
    P(0x100,'<12f',*lfront,*ltop,*lpos,*lvel);P(0x130,'<Q',0)
    # emitter
    pinned=rng.random()<0.15
    if pinned:epos=list(lpos);evel=list(lvel)          # 2D/UI sounds: at the listener
    else:
        d=rng.choice([rng.uniform(0,300),rng.uniform(100,3000),rng.uniform(1000,30000)])
        eyaw=rng.uniform(-math.pi,math.pi)
        epos=[lpos[0]+d*math.cos(eyaw),lpos[1]+d*math.sin(eyaw),lpos[2]+rng.uniform(-200,200)]
        evel=[rng.uniform(-500,500) for _ in range(3)] if rng.random()<0.5 else [0.0,0.0,0.0]
    efront=unit(rng.uniform(-math.pi,math.pi),rng.uniform(-0.6,0.6))
    P(0x200,'<Q',0)                                    # pCone: game never stores one
    if src>1:
        P(0x208,'<12f',*efront,*(0.0,0.0,1.0),*epos,*evel)
    else:
        P(0x208,'<12f',*([0.0]*6),*epos,*evel)          # mono: front/top stay zeroed
    P(0x238,'<f',rng.choice([1.0,0.25,1.5]))           # ChannelRadius (template)
    P(0x23c,'<f',rng.choice([1.0,0.0,2.0]))             # +0x3C (template float)
    P(0x240,'<I',src)                                   # ChannelCount = SrcChannelCount
    P(0x244,'<f',1.0)                                   # +0x44 (template float)
    if src>1:
        az=[0.0]*src
        if src==2:
            if rng.random()>=0.85:az=[0.0,math.pi]     # game zero table / spread class
        elif rng.random()>=0.5:
            r=rng.random()
            az=[2.0*math.pi*k/src for k in range(src)] if r<0.5 else [rng.uniform(-math.pi,math.pi) for _ in range(src)]
        P(0x248,'<Q',DATA+0x300);P(0x300,'<%df'%src,*az)
    else:P(0x248,'<Q',0)
    P(0x250,'<6Q',0,0,0,0,0,0)                          # curves NULL -> default curves
    P(0x278,'<ff',rng.choice([1.0,1.0,1.0,2.0]),rng.choice([1.0,1.0,0.0]))  # CurveDistanceScaler, DopplerScaler
    P(0x400,'<QQII',DATA+0x500,DATA+0x700,src,dst)
    u.mem_write(DATA,bytes(data));calls.clear()
    try:
        call(0x401268,{UC_X86_REG_RCX:mask,UC_X86_REG_R8:DATA})
        u.reg_write(UC_X86_REG_XMM1,b32(SPEED));call(0x401268,{UC_X86_REG_RCX:mask,UC_X86_REG_R8:DATA})
        call(0x4032a0,{UC_X86_REG_RCX:DATA,UC_X86_REG_RDX:DATA+0x100,UC_X86_REG_R8:DATA+0x200,UC_X86_REG_R9:FLAGS},(DATA+0x400,))
    except UcError as e:print('fault',n,src,bad[-1:]);continue
    after=bytes(u.mem_read(DATA,0x900))
    assert len(calls)<=64,len(calls)
    rows.append(struct.pack('<IIfI',mask,FLAGS,SPEED,len(calls))+bytes(data)+after+b''.join(calls)+bytes(32*(64-len(calls))))
open(out_path,'wb').write(b''.join(rows));print('rows',len(rows))

"""Read the actual reached thread-name wrapper's original AMD64 SEH scope."""
import struct

def observed_scope(image,pc=0x140cebdcd):
 for lo,hi,unwind in image.unwind_ranges():
  if not lo<=pc<hi:continue
  h=image.read(unwind,4)
  if h[0]&7!=1 or h[0]>>3!=1:raise ValueError('single EHANDLER unwind profile required')
  tail=unwind+4+((h[2]+1)//2)*4;handler,count=struct.unpack('<II',image.read(tail,8))
  if count>16:raise ValueError('bounded C-specific scope table required')
  ins=image.decode(image.base+handler)
  slot=ins.address+ins.size+ins.disp
  names=[x['name']for d in image.imports()for x in d['symbols']if int(x['iat'],16)==slot]
  if ins.mnemonic!='jmp' or names!=['__C_specific_handler']:raise ValueError('original C-specific handler required')
  for i in range(count):
   begin,end,filter_rva,jump=struct.unpack('<IIII',image.read(tail+8+i*16,16));begin+=image.base;end+=image.base
   if not begin<=pc<end:continue
   target=image.base+filter_rva
   if filter_rva<=1 or not image.executable(target):raise ValueError('executable original exception filter required')
   call=image.decode(pc)
   return {'callsite':pc,'resume':pc+call.size,'begin':begin,'end':end,'filter':target,'scope_jump_target':image.base+jump,'wrapper':lo,'language_handler':image.base+handler}
 raise ValueError('reached original exception scope absent')

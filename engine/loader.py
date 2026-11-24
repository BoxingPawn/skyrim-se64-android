"""PE64 relocation/import preparation. Does not execute imports or TLS callbacks.

The runtime must explicitly implement every called thunk; assigning its address
is not claiming Windows API coverage. Generated images stay private.
"""
import struct
from pe64 import Image


class LoadedImage:
    def __init__(self,image:Image,base=None):
        self.source=image
        self.base=image.base if base is None else base
        if self.base<0 or self.base%65536 or self.base+len(image.data)>1<<64:
            raise ValueError('PE64 base must be 64-KiB aligned and fit uint64')
        self.data=bytearray(image.data)
        delta=self.base-image.base
        self.relocated_slots=[]
        for block in getattr(image.pe,'DIRECTORY_ENTRY_BASERELOC',[]):
            for entry in block.entries:
                if entry.type==0:continue
                if entry.type!=10:raise ValueError(f'unsupported AMD64 relocation type {entry.type}')
                if entry.rva<0 or entry.rva+8>len(self.data):raise ValueError('relocation outside image')
                value=struct.unpack_from('<Q',self.data,entry.rva)[0]
                struct.pack_into('<Q',self.data,entry.rva,(value+delta)&((1<<64)-1))
                self.relocated_slots.append(entry.rva)
        offset=image.pe.OPTIONAL_HEADER.get_field_absolute_offset('ImageBase')
        struct.pack_into('<Q',self.data,offset,self.base)
        self.bindings=[]

    def bind_imports(self,thunk_base=0x7001000000):
        if self.bindings:raise ValueError('imports already bound')
        symbols=[(dll,entry)for dll in getattr(self.source.pe,'DIRECTORY_ENTRY_IMPORT',[])for entry in dll.imports]
        if thunk_base%16 or thunk_base<0 or thunk_base+len(symbols)*16>1<<64:
            raise ValueError('invalid thunk range')
        if thunk_base<self.base+len(self.data) and self.base<thunk_base+len(symbols)*16:
            raise ValueError('thunks overlap loaded image')
        for index,(dll,entry)in enumerate(symbols):
            rva=entry.address-self.source.base
            if rva<0 or rva+8>len(self.data):raise ValueError('import slot outside image')
            thunk=thunk_base+index*16
            struct.pack_into('<Q',self.data,rva,thunk)
            self.bindings.append({'dll':dll.dll.decode('ascii'),
                                  'name':entry.name.decode('ascii')if entry.name else f'#{entry.ordinal}',
                                  'iat':hex(self.base+rva),'thunk':hex(thunk),'implemented':False})
        return self.bindings

    def tls_template(self):
        tls=getattr(self.source.pe,'DIRECTORY_ENTRY_TLS',None)
        if tls is None:return None
        lo=tls.struct.StartAddressOfRawData-self.source.base
        hi=tls.struct.EndAddressOfRawData-self.source.base
        if not 0<=lo<=hi<=len(self.data):raise ValueError('TLS template outside image')
        # Copy AFTER relocation, as required for initialized pointer fields.
        return bytes(self.data[lo:hi])+bytes(tls.struct.SizeOfZeroFill)

    def prepare_tls(self,index=0):
        """Assign a module index once; per-thread copies/callbacks are separate."""
        tls=getattr(self.source.pe,'DIRECTORY_ENTRY_TLS',None)
        if tls is None:return None
        if not 0<=index<=0xffffffff:raise ValueError('TLS index outside DWORD')
        slot=tls.struct.AddressOfIndex-self.source.base
        if not 0<=slot<=len(self.data)-4:raise ValueError('TLS index slot outside image')
        raw=tls.struct.StartAddressOfRawData-self.source.base
        size=tls.struct.EndAddressOfRawData-tls.struct.StartAddressOfRawData
        template=self.tls_template() # validates relocated raw/zero-fill bounds
        struct.pack_into('<I',self.data,slot,index)
        return {'index':index,'index_slot':self.base+slot,'raw_address':self.base+raw,
                'raw_size':size,'zero_fill':tls.struct.SizeOfZeroFill,
                'total_size':len(template),'callbacks_address':self.base+tls.struct.AddressOfCallBacks-self.source.base}

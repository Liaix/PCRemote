import struct, pathlib
p=pathlib.Path('scripts/shellcode/server_shellcode_x86.obj')
b=p.read_bytes()
machine,nsec,timedate,symptr,nsyms,opthdr,chars=struct.unpack_from('<HHIIIHH', b, 0)
print(hex(machine), nsec, symptr, nsyms)
off=20+opthdr
for i in range(nsec):
    name=b[off:off+8].rstrip(b'\0')
    vsize,vaddr,size,raw,reloc,lineno,nreloc,nlineno,flags=struct.unpack_from('<IIIIIIHHI',b,off+8)
    print(i,name,size,raw,nreloc,reloc,hex(flags))
    if name.startswith(b'.text'):
        text=b[raw:raw+size]
        print('text size',len(text),'marker',text.find(struct.pack('<I',0x53435250)))
        pathlib.Path('scripts/shellcode/server_shellcode_x86.bin').write_bytes(text)
    off+=40

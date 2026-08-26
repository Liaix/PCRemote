import pathlib
b=pathlib.Path('scripts/shellcode/server_shellcode_x86.bin').read_bytes()
print(len(b))
for i in range(0,len(b),12):
    print('\t' + ', '.join('0x%02X'%x for x in b[i:i+12]) + ',')

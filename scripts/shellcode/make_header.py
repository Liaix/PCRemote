import pathlib
b=pathlib.Path('scripts/shellcode/server_shellcode_x86.bin').read_bytes()
lines=['#pragma once','','namespace pcremote','{',f'\tstatic const unsigned char kServerShellcodeX86Stub[{len(b)}] =','\t{']
for i in range(0,len(b),12):
    lines.append('\t\t' + ', '.join('0x%02X'%x for x in b[i:i+12]) + ',')
lines += ['\t};','\tstatic const unsigned int kServerShellcodePayloadSizeMarker = 0x53435250u; // "PRCS"','}']
pathlib.Path('Server/Loder/ServerShellcodeStub.h').write_text('\n'.join(lines)+'\n', encoding='utf-8')
print('wrote', len(b))

# O libvitart.so liga contra o libvulkan.so do NDK; aqui o DT_NEEDED "libvulkan.so" vira "libvkshim.so" (mesmo
# tamanho, troca no .dynstr). Sem isso o linker do Android resolve libvulkan.so para a do sistema e o shim do APK
# (a troca de driver: Turnip, PanVK etc.) fica de fora.
#   python tools/pede_vkshim.py build/lib/libvitart.so
import struct
import sys

p = sys.argv[1]
b = bytearray(open(p, 'rb').read())
shoff, = struct.unpack_from('<Q', b, 0x28)
shentsize, shnum, shstrndx = struct.unpack_from('<HHH', b, 0x3A)
secs = [struct.unpack_from('<IIQQQQIIQQ', b, shoff + i * shentsize) for i in range(shnum)]
nomes = secs[shstrndx]


def nome(s):
    o = nomes[4] + s[0]
    return bytes(b[o:b.index(0, o)]).decode()


dynstr = next(s for s in secs if nome(s) == '.dynstr')
ini, fim = dynstr[4], dynstr[4] + dynstr[5]
velho, novo = b'\x00libvulkan.so\x00', b'\x00libvkshim.so\x00'
i = b.find(velho, ini - 1, fim)
if i < 0:
    if b.find(novo, ini - 1, fim) >= 0:
        print('libvitart.so já pede libvkshim.so')
        sys.exit(0)
    sys.exit('libvitart.so sem DT_NEEDED libvulkan.so')
b[i:i + len(novo)] = novo
open(p, 'wb').write(b)
print('libvitart.so pede libvkshim.so')

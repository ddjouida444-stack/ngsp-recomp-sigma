"""Tira os programas GXP embutidos no eboot do SFxT para <saída>/miss/<fnv1a64>.gxp, o mesmo nome que o
hle_gxm.cpp grava quando falta cache. Depois: usse_build_cache.py <saída> <saída>/miss.

    python tools/gxp_do_eboot.py <eboot.elf> <dir dos shaders>
"""
import os, struct, sys


def fnv1a64(data):
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def main():
    elf, out = sys.argv[1], sys.argv[2]
    d = open(elf, "rb").read()
    miss = os.path.join(out, "miss")
    os.makedirs(miss, exist_ok=True)
    n = novos = 0
    at = d.find(b"GXP\x00")
    while at >= 0:
        size = struct.unpack_from("<I", d, at + 8)[0]
        if 0x20 < size < 0x100000 and at + size <= len(d):
            blob = d[at:at + size]
            name = os.path.join(miss, "%016x.gxp" % fnv1a64(blob))
            n += 1
            if not os.path.exists(name) and not os.path.exists(os.path.join(out, "%016x.spv" % fnv1a64(blob))):
                open(name, "wb").write(blob)
                novos += 1
        at = d.find(b"GXP\x00", at + 4)
    print(f"{n} programas GXP no eboot, {novos} novos em {miss}")


if __name__ == "__main__":
    main()

"""Arquivos .eaf do SFxT (Vita): "#EAF", versão, tamanho total, número de entradas; a partir de 0x80, registros de
0x120 bytes = nome (256 bytes, separador "\\") + deslocamento (u64) + tamanho (u64) + 16 bytes.

    python tools/eaf.py lista <arq.eaf>
    python tools/eaf.py extrai <arq.eaf> <pasta> [filtro]
"""
import os, struct, sys


def entradas(path):
    with open(path, "rb") as f:
        h = f.read(0x80)
        assert h[:4] == b"#EAF", "não é EAF"
        n = struct.unpack_from("<I", h, 0x10)[0]
        tab = f.read(0x120 * n)
    out = []
    for i in range(n):
        e = tab[0x120 * i:0x120 * (i + 1)]
        nome = e[:0x100].split(b"\0", 1)[0].decode("latin-1")
        off, size = struct.unpack_from("<QQ", e, 0x100)
        extra = struct.unpack_from("<4I", e, 0x110)
        out.append((nome, off, size, extra))
    return out


def main():
    cmd, path = sys.argv[1], sys.argv[2]
    es = entradas(path)
    if cmd == "lista":
        for nome, off, size, extra in es:
            print("%10x %9d %s %s" % (off, size, nome, " ".join("%x" % x for x in extra)))
        print(len(es), "entradas")
    elif cmd == "extrai":
        dst, filtro = sys.argv[3], sys.argv[4] if len(sys.argv) > 4 else ""
        with open(path, "rb") as f:
            for nome, off, size, _ in es:
                if filtro not in nome:
                    continue
                p = os.path.join(dst, *nome.split("\\"))
                os.makedirs(os.path.dirname(p), exist_ok=True)
                f.seek(off)
                open(p, "wb").write(f.read(size))


if __name__ == "__main__":
    main()

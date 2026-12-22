"""Textos do SFxT: .m4s = "#EMZ" (hash u32, tamanho descomprimido u32, 0x10) + deflate cru de um "#M4S#<LÍNGUA>":
FEFF, u32 0x18, u16 1, u32 n, u32 0x20; em 0x20, n pares (id, texto) de 8 bytes, os dois relativos ao começo do
próprio par, e 8 bytes zero; ids em ASCII, textos em UTF-16LE terminados em 0.

    python tools/m4s.py exporta <pasta extraída de um .eaf> <saída.json>
"""
import glob, json, os, struct, sys, zlib


def emz_unpack(d):
    assert d[:4] == b"#EMZ", "não é EMZ"
    h, size, x = struct.unpack_from("<III", d, 4)
    u = zlib.decompress(d[0x10:], -15)
    assert len(u) == size
    return u, h


def m4s_parse(u):
    assert u[:4] == b"#M4S", "não é M4S"
    lang = u[5:8].decode()
    n = struct.unpack_from("<I", u, 0x10)[0]
    base = 0x20
    out = []
    for i in range(n):
        rec = base + 8 * i
        io, to = struct.unpack_from("<II", u, rec)
        a = rec + io
        ident = u[a:u.index(b"\0", a)].decode("latin-1")
        b = rec + to
        e = b
        while u[e:e + 2] != b"\0\0":
            e += 2
        out.append((ident, u[b:e].decode("utf-16-le")))
    return lang, out


def m4s_build(lang, ents, head):
    """Monta o M4S com o mesmo cabeçalho de 0x20 bytes do original (só o número de entradas muda)."""
    n = len(ents)
    tab = 0x20 + 8 * n + 8
    ids = bytearray()
    id_off = []
    for ident, _ in ents:
        id_off.append(tab + len(ids))
        ids += ident.encode("latin-1") + b"\0"
    txt_at = tab + len(ids)
    txt_at += txt_at & 1  # UTF-16 alinhado a 2
    txts = bytearray()
    txt_off = []
    for _, t in ents:
        txt_off.append(txt_at + len(txts))
        txts += t.encode("utf-16-le") + b"\0\0"
    h = bytearray(head[:0x20])
    struct.pack_into("<I", h, 0x10, n)
    out = bytearray(h)
    for i in range(n):
        rec = 0x20 + 8 * i
        out += struct.pack("<II", id_off[i] - rec, txt_off[i] - rec)
    out += b"\0" * 8 + ids
    out += b"\0" * (txt_at - len(out)) + txts
    return bytes(out)


def emz_pack(u):
    import binascii
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    z = c.compress(u) + c.flush()
    return b"#EMZ" + struct.pack("<III", binascii.crc32(u) & 0xFFFFFFFF, len(u), 0x10) + z


def main():
    cmd = sys.argv[1]
    if cmd == "exporta":
        pasta, saida = sys.argv[2], sys.argv[3]
        tudo = {}
        for p in sorted(glob.glob(os.path.join(pasta, "**", "*.m4s"), recursive=True)):
            u, _ = emz_unpack(open(p, "rb").read())
            lang, ents = m4s_parse(u)
            tudo[os.path.relpath(p, pasta).replace(os.sep, "/")] = ents
        json.dump(tudo, open(saida, "w", encoding="utf-8"), ensure_ascii=False, indent=0)
        n = sum(len(v) for v in tudo.values())
        c = sum(len(t) for v in tudo.values() for _, t in v)
        uniq = {t for v in tudo.values() for _, t in v}
        print(f"{len(tudo)} arquivos, {n} textos, {c} caracteres, {len(uniq)} textos únicos, "
              f"{sum(len(t) for t in uniq)} caracteres únicos")


if __name__ == "__main__":
    main()

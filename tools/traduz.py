"""Tradução pt-BR do SFxT: monta um ENG.eaf com os textos traduzidos.

    python tools/traduz.py monta <ENG.eaf original> <pasta dos dicionários> <saída ENG.eaf>
    python tools/traduz.py pendentes <ENG.eaf original> <pasta dos dicionários> <área> <saída.json> [máximo]

Dicionários: <pasta>/*.json, cada um {"texto em inglês": "texto em pt-BR"}. Um texto traduzido vale em todos os
arquivos em que aparece; o que não tem tradução fica em inglês. Marcação (<img ...>, <font ...>, %d, \\n) tem de
ser mantida igual na tradução: a conferência recusa a entrada que muda as tags.
"""
import glob, json, os, re, struct, sys

sys.path.insert(0, os.path.dirname(__file__))
import eaf  # noqa: E402
import m4s  # noqa: E402

TAG = re.compile(r"<[^>]*>|%[-0-9.]*[a-zA-Z]|\{[0-9]+\}|\\n|\n|[\[\]]")


def carrega_dic(pasta):
    """<pasta> ou várias separadas por ';' (as de depois mandam: traducao/ptbr;traducao/android_pt)."""
    dic = {}
    for p in [f for d in pasta.split(";") if d for f in sorted(glob.glob(os.path.join(d, "*.json")))]:
        for k, v in json.load(open(p, encoding="utf-8")).items():
            if isinstance(v, str) and v.strip():
                dic[k] = v
    return dic


def confere(en, pt):
    return sorted(TAG.findall(en)) == sorted(TAG.findall(pt))


def textos(path_eaf):
    """[(nome, dados, [(id, texto)] ou None)] na ordem do arquivo."""
    out = []
    with open(path_eaf, "rb") as f:
        for nome, off, size, _ in eaf.entradas(path_eaf):
            f.seek(off)
            d = f.read(size)
            ents = None
            if nome.endswith(".m4s"):
                u, _ = m4s.emz_unpack(d)
                ents = (u, m4s.m4s_parse(u))
            out.append((nome, d, ents))
    return out


def monta(orig, pasta, saida):
    dic = carrega_dic(pasta)
    with open(orig, "rb") as f:
        head = f.read(0x80)
    itens = textos(orig)
    usadas = recusadas = total = 0
    dados = []
    for nome, d, ents in itens:
        if ents is None:
            dados.append(d)
            continue
        u, (lang, lista) = ents
        nova = []
        for ident, t in lista:
            total += 1
            pt = dic.get("@" + ident, dic.get(t))  # "@<ID>" no dicionário troca só aquele texto
            if pt is not None and not confere(t, pt):
                recusadas += 1
                pt = None
            if pt is not None:
                usadas += 1
            nova.append((ident, pt if pt is not None else t))
        dados.append(m4s.emz_pack(m4s.m4s_build(lang, nova, u)))
    n = len(itens)
    tab = bytearray()
    at = 0x80 + 0x120 * n
    at = (at + 0xFF) & ~0xFF
    offs = []
    for d in dados:
        offs.append(at)
        at = (at + len(d) + 0xFF) & ~0xFF
    fim = offs[-1] + len(dados[-1])
    for (nome, _, _), o, d in zip(itens, offs, dados):
        e = bytearray(0x120)
        nb = nome.encode("latin-1")
        e[:len(nb)] = nb
        struct.pack_into("<QQ", e, 0x100, o, len(d))
        tab += e
    h = bytearray(head)
    struct.pack_into("<Q", h, 8, fim)
    os.makedirs(os.path.dirname(os.path.abspath(saida)), exist_ok=True)
    with open(saida, "wb") as f:
        f.write(h + tab)
        for o, d in zip(offs, dados):
            f.write(b"\0" * (o - f.tell()))
            f.write(d)
    print(f"{saida}: {usadas}/{total} textos traduzidos ({recusadas} recusados por tags diferentes), "
          f"{len(dic)} no dicionário")


def pendentes(orig, pasta, area, saida, maximo):
    dic = carrega_dic(pasta)
    vistos, out = set(), []
    for nome, _, ents in textos(orig):
        if ents is None or not nome.replace("\\", "/").startswith(area):
            continue
        for _, t in ents[1][1]:
            if t in dic or t in vistos or not re.search(r"[A-Za-z]{2}", t):
                continue
            vistos.add(t)
            out.append(t)
    out = out[:maximo]
    json.dump(out, open(saida, "w", encoding="utf-8"), ensure_ascii=False, indent=0)
    print(f"{len(out)} textos pendentes em {area} -> {saida} ({sum(len(t) for t in out)} caracteres)")


if __name__ == "__main__":
    c = sys.argv[1]
    if c == "monta":
        monta(sys.argv[2], sys.argv[3], sys.argv[4])
    elif c == "pendentes":
        pendentes(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5], int(sys.argv[6]) if len(sys.argv) > 6 else 10 ** 9)

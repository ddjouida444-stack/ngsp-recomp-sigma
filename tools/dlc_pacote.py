"""Monta pacotes .eaf de conteúdo adicional (addcont0:<ContentID>/dlc.dat) com arquivos tirados do CMN.eaf do jogo.

    python tools/dlc_pacote.py <CMN.eaf> <pasta addcont0> <ContentID>=<filtro>[,<filtro>...] [...]

Os modelos (.obj.emb/.obj.emo) ficam de fora: o jogo lê o pacote inteiro para a memória (um pacote de 20 MB
estourava) e continua achando o modelo no disco; os arquivos pequenos bastam para a roupa aparecer.

Cada filtro é um trecho do nome no .eaf (ex.: "chara\\RYU\\RYU_02"); todas as entradas que contêm algum filtro
vão para o pacote daquele ContentID.
"""
import os, struct, sys

sys.path.insert(0, os.path.dirname(__file__))
import eaf  # noqa: E402


def monta_eaf(head, itens, saida):
    n = len(itens)
    at = (0x80 + 0x120 * n + 0xFF) & ~0xFF
    offs = []
    for _, d in itens:
        offs.append(at)
        at = (at + len(d) + 0xFF) & ~0xFF
    fim = (offs[-1] + len(itens[-1][1])) if itens else 0x100
    tab = bytearray()
    for (nome, d), o in zip(itens, offs):
        e = bytearray(0x120)
        nb = nome.encode("latin-1")
        e[:len(nb)] = nb
        struct.pack_into("<QQ", e, 0x100, o, len(d))
        tab += e
    h = bytearray(head)
    struct.pack_into("<Q", h, 8, fim)
    struct.pack_into("<I", h, 0x10, n)
    os.makedirs(os.path.dirname(os.path.abspath(saida)), exist_ok=True)
    with open(saida, "wb") as f:
        f.write(h + tab)
        for o, (_, d) in zip(offs, itens):
            f.write(b"\0" * (o - f.tell()))
            f.write(d)
        f.write(b"\0" * (max(fim, 0x100) - f.tell()))


def main():
    cmn, pasta = sys.argv[1], sys.argv[2]
    with open(cmn, "rb") as f:
        head = f.read(0x80)
    ents = eaf.entradas(cmn)
    with open(cmn, "rb") as f:
        for arg in sys.argv[3:]:
            cid, filtros = arg.split("=", 1)
            filtros = filtros.split(",")
            itens = []
            for nome, off, size, _ in ents:
                if any(x in nome for x in filtros) and not nome.endswith((".obj.emb", ".obj.emo")):
                    f.seek(off)
                    itens.append((nome, f.read(size)))
            monta_eaf(head, itens, os.path.join(pasta, cid, "dlc.dat"))
            print(cid, len(itens), "arquivos")


if __name__ == "__main__":
    main()

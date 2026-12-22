"""Tradução por lotes: mostra um trecho dos textos pendentes e casa a lista traduzida pelo índice.

    python tools/lote.py mostra <pendentes.json> <início> <quantos>
    python tools/lote.py casa <pendentes.json> <início> <traduções.json> <dicionário de saída.json>

As traduções são uma lista JSON na mesma ordem do trecho; quebras de linha e tags têm de bater com o original.
"""
import json, os, sys

sys.path.insert(0, os.path.dirname(__file__))
import traduz  # noqa: E402


def main():
    cmd, pend = sys.argv[1], json.load(open(sys.argv[2], encoding="utf-8"))
    ini = int(sys.argv[3])
    if cmd == "mostra":
        n = int(sys.argv[4])
        for i, t in enumerate(pend[ini:ini + n]):
            sys.stdout.buffer.write(("%d|%s\n" % (i, t.replace("\n", "\\n"))).encode("utf-8"))
        return
    pt = json.load(open(sys.argv[4], encoding="utf-8"))
    d, ruins = {}, 0
    for i, t in enumerate(pt):
        o = pend[ini + i]
        if o.count("\n") != t.count("\n") or not traduz.confere(o, t):
            ruins += 1
            print("conferir", ini + i, repr(o[:60]))
            continue
        d[o] = t
    json.dump(d, open(sys.argv[5], "w", encoding="utf-8"), ensure_ascii=False, indent=0)
    print(len(d), "casados,", ruins, "recusados; próximo início", ini + len(pt))


if __name__ == "__main__":
    main()

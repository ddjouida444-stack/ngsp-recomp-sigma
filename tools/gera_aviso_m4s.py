"""Gera runtime/vitart/notice_m4s.h: os dois m4s do Menu Principal que levam o aviso anti-reupload (o item "Loja"
virou "NÃO CONFIE NO APK VISION" + descrição), cifrados com XOR. O código nativo reinjeta esses blobs no ENG.eaf
servido a cada abertura (dlc.cpp), então trocar o ENG.eaf no cartão não tira o aviso do menu.

    python tools/gera_aviso_m4s.py

Lê os ENG.eaf pt/en já montados (build/android/celular/.../data/eaf). Reexecutar se o texto do aviso mudar.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools"))
import traduz  # noqa: E402

# Mesma chave/máscara do gera_aviso.py (deobf idêntico no nativo).
KEY = bytes([0x9D, 0x3B, 0xA7, 0x51, 0xE2, 0x6C, 0x18, 0xF4, 0x83, 0x2A, 0xC7, 0x5E, 0xB9, 0x40, 0xD1, 0x76])
ALVOS = ("ui\\main_menu\\main_menu_top.m4s", "ui\\main_menu\\main_menu_explanation.m4s")


def enc(b):
    return bytes((c ^ KEY[i % len(KEY)] ^ ((i * 0x9D + 0x3B) & 0xFF)) for i, c in enumerate(b))


def arr(nome, data):
    return "static const unsigned char %s[%d] = { %s };\n" % (nome, len(data), ", ".join("0x%02x" % x for x in data))


def entrada(path, alvo):
    for nome, d, _ in traduz.textos(path):
        if nome == alvo:
            return d
    raise SystemExit("não achei %s em %s" % (alvo, path))


def main():
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    base = os.path.join(here, "build", "android", "celular", "Street Fighter X Tekken", "data", "eaf")
    engs = {"PT": os.path.join(base, "ENG-pt.eaf"), "EN": os.path.join(base, "ENG-en.eaf")}
    saida = os.path.join(here, "runtime", "vitart", "notice_m4s.h")
    with open(saida, "w", encoding="utf-8") as o:
        o.write("// GERADO por tools/gera_aviso_m4s.py — NÃO editar à mão. Os dois m4s do Menu Principal com o aviso\n")
        o.write("// anti-reupload, cifrados com XOR. dlc.cpp reinjeta no ENG.eaf servido (anti-troca do arquivo).\n")
        o.write("#pragma once\n\n")
        o.write(arr("NOTICE_M4S_KEY", KEY))
        # nomes das entradas-alvo (cifrados), na ordem top, explanation
        for i, alvo in enumerate(ALVOS):
            o.write(arr("NOTICE_M4S_NOME_%d" % i, enc(alvo.encode("latin-1"))))
        for lng, path in engs.items():
            for i, alvo in enumerate(ALVOS):
                o.write(arr("NOTICE_M4S_%s_%d" % (lng, i), enc(entrada(path, alvo))))
    print("ok:", saida)


if __name__ == "__main__":
    main()

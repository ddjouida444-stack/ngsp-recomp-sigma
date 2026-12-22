"""Gera runtime/vitart/notice_data.h: o aviso anti-reupload e o pino da assinatura, cifrados com XOR, para o código
nativo (não aparecem em claro no .so/APK). O texto em claro fica só aqui.

    python tools/gera_aviso.py <PINO_SHA256_HEX>   # pino do certificado (64 hex, de keytool -list -v; os ':' caem)

Só reexecutar se TROCAR a chave de release (o pino muda). A cada mudança de código normal, não precisa: a mesma
chave dá o mesmo pino.
"""
import os
import sys

# Textos (pt e en). O aviso normal e, quando a assinatura não bate, o de adulteração.
AVISO_PT = ("Não confie em APKVISION e Youtubers que colocam o jogo em sites com propagandas, "
            "baixe somente no GITHUB.")
AVISO_EN = ("Don't trust APKVISION or YouTubers who put the game on sites full of ads, "
            "download it only from GITHUB.")
ADULT_PT = ("ESTE APK FOI ADULTERADO — NÃO É SEGURO. A assinatura não confere. NÃO CONFIE NO APKVISION nem em "
            "quem distribui por lá: DESINSTALE AGORA e baixe o original, de graça, só no GITHUB (github.com/luisxl15).")
ADULT_EN = ("THIS APK HAS BEEN TAMPERED WITH — NOT SAFE. The signature doesn't match. DO NOT TRUST APKVISION or "
            "anyone sharing it there: UNINSTALL NOW and get the original, free, only from GITHUB (github.com/luisxl15).")

# Chave XOR fixa (16 bytes). Com a máscara por posição, dois textos iguais não geram bytes iguais.
KEY = bytes([0x9D, 0x3B, 0xA7, 0x51, 0xE2, 0x6C, 0x18, 0xF4, 0x83, 0x2A, 0xC7, 0x5E, 0xB9, 0x40, 0xD1, 0x76])


def enc(s):
    b = s.encode("utf-8")
    return bytes((c ^ KEY[i % len(KEY)] ^ ((i * 0x9D + 0x3B) & 0xFF)) for i, c in enumerate(b))


def arr(nome, data):
    corpo = ", ".join("0x%02x" % x for x in data)
    return "static const unsigned char %s[%d] = { %s };\n" % (nome, len(data), corpo)


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    pino = sys.argv[1].replace(":", "").strip().upper()
    if len(pino) != 64 or any(c not in "0123456789ABCDEF" for c in pino):
        print("pino inválido: esperado 64 hex (SHA-256 do certificado)")
        sys.exit(2)
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    saida = os.path.join(here, "runtime", "vitart", "notice_data.h")
    with open(saida, "w", encoding="utf-8") as o:
        o.write("// GERADO por tools/gera_aviso.py — NÃO editar à mão. Bytes XOR do aviso anti-reupload e do pino da\n")
        o.write("// assinatura (SHA-256 do certificado). O texto em claro fica só no gerador.\n#pragma once\n\n")
        o.write(arr("NOTICE_KEY", KEY))
        o.write(arr("NOTICE_AVISO_PT", enc(AVISO_PT)))
        o.write(arr("NOTICE_AVISO_EN", enc(AVISO_EN)))
        o.write(arr("NOTICE_ADULT_PT", enc(ADULT_PT)))
        o.write(arr("NOTICE_ADULT_EN", enc(ADULT_EN)))
        o.write(arr("NOTICE_PINO", enc(pino)))
    print("ok:", saida, "| pino", pino)


if __name__ == "__main__":
    main()

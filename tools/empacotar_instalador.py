#!/usr/bin/env python3
"""Pacotes cifrados do instalador do lançador (Instalador.java), no formato do instalador do GoW.

Nada do jogo vai em claro para as releases: cada pacote só abre com a chave que sai da licença (work.bin) e do PKG
americano de quem instala:
    K = SHA-256("vitart-sfxt-instalador|" + chave do conteúdo do work.bin (+0x50, 16 bytes) + SHA-256 do PKG)

<grupo>__manifesto.bin = "VTPK1\\n" + u32 LE tamanho + cabeçalho JSON em claro (com verifica_chave = HMAC-SHA256(K,
"verifica")) + manifesto JSON (deflate cru, AES-256-CTR com IV de "manifesto").
<grupo>__sfxt-NN.bin = o fluxo lógico cortado em partes (no máximo --parte bytes; um arquivo pode atravessar partes).
Cada arquivo: deflate cru se c = 1, AES-256-CTR com IV = SHA-256(K + "|iv|" + caminho)[0..16), no deslocamento o.

Fontes: destino=origem, origem = pasta ou .zip (as entradas entram com o caminho de dentro do zip).
    python tools/empacotar_instalador.py --pkg jogo.pkg --licenca work.bin --grupo dados --saida build/instalador \\
        shaders=<pasta>/shaders data/eaf=<pasta>/data/eaf
    python tools/empacotar_instalador.py ... --grupo opcional-texturas_hd data/texpack_vita3k=parte1.zip ...
    python tools/empacotar_instalador.py --pkg ... --licenca ... --conferir build/instalador --grupo dados
"""
import argparse
import hashlib
import hmac
import io
import json
import os
import struct
import sys
import time
import zipfile
import zlib

from Crypto.Cipher import AES

CONTENT_ID = 'UP0102-PCSE00005_00-SFXTGAMEUS000000'
PKG_TAMANHO = 2242146448
SAL = b'vitart-sfxt-instalador|'
PARTE_PADRAO = 1_900_000_000
SEM_COMPRESSAO = ('.png', '.jpg', '.jpeg', '.mp4', '.at9', '.zip')


def chave(pkg, licenca):
    r = open(licenca, 'rb').read()
    if len(r) != 512:
        sys.exit('o work.bin precisa ter 512 bytes')
    cid = r[0x10:0x40].split(b'\0')[0].decode()
    if cid != CONTENT_ID:
        sys.exit(f'work.bin de outro jogo: {cid}')
    if os.path.getsize(pkg) != PKG_TAMANHO:
        sys.exit('o PKG não é o americano (PCSE00005) ou está incompleto')
    with open(pkg, 'rb') as f:
        h = f.read(0x60)
        if h[:4] != b'\x7fPKG' or h[0x30:0x30 + 36].decode() != CONTENT_ID:
            sys.exit('PKG de outro jogo')
        f.seek(0)
        sha = hashlib.sha256()
        for b in iter(lambda: f.read(8 << 20), b''):
            sha.update(b)
    return hashlib.sha256(SAL + r[0x50:0x60] + sha.digest()).digest()


def iv_de(K, nome):
    return hashlib.sha256(K + ('|iv|' + nome).encode('utf-8')).digest()[:16]


def ctr(K, iv):
    return AES.new(K, AES.MODE_CTR, nonce=b'', initial_value=iv)


def verifica(K):
    return hmac.new(K, b'verifica', hashlib.sha256).hexdigest()


def fontes(pares):
    """(caminho no pacote, abrir() -> arquivo binário, tamanho, mtime ms) em ordem estável."""
    out = []
    for par in pares:
        dest, orig = par.split('=', 1)
        dest = dest.strip('/').replace('\\', '/')
        if os.path.isdir(orig):
            for raiz, dirs, arqs in os.walk(orig):
                dirs.sort()
                for a in sorted(arqs):
                    p = os.path.join(raiz, a)
                    rel = os.path.relpath(p, orig).replace(os.sep, '/')
                    out.append((f'{dest}/{rel}', (lambda p=p: open(p, 'rb')), os.path.getsize(p),
                                int(os.path.getmtime(p) * 1000)))
        elif orig.lower().endswith('.zip'):
            z = zipfile.ZipFile(orig)
            for i in z.infolist():
                if i.is_dir():
                    continue
                m = int(time.mktime(i.date_time + (0, 0, -1)) * 1000)
                out.append((f'{dest}/{i.filename}', (lambda z=z, i=i: z.open(i)), i.file_size, m))
        else:
            sys.exit(f'fonte não é pasta nem .zip: {orig}')
    vistos = set()
    for p, *_ in out:
        if p in vistos:
            sys.exit(f'caminho repetido: {p}')
        vistos.add(p)
    return out


class Partes:
    """o fluxo lógico gravado em <grupo>__sfxt-NN.bin, cortado a cada `limite` bytes"""

    def __init__(self, saida, grupo, limite):
        self.saida, self.grupo, self.limite = saida, grupo, limite
        self.tamanhos, self.f, self.pos = [], None, 0

    def _nova(self):
        if self.f:
            self.f.close()
        self.tamanhos.append(0)
        self.f = open(os.path.join(self.saida, f'{self.grupo}__sfxt-{len(self.tamanhos):02d}.bin'), 'wb')

    def gravar(self, b):
        while b:
            if self.f is None or self.tamanhos[-1] >= self.limite:
                self._nova()
            n = min(len(b), self.limite - self.tamanhos[-1])
            self.f.write(b[:n])
            self.tamanhos[-1] += n
            self.pos += n
            b = b[n:]

    def fechar(self):
        if self.f:
            self.f.close()


def empacotar(a, K):
    os.makedirs(a.saida, exist_ok=True)
    for n in os.listdir(a.saida):
        if n.startswith(a.grupo + '__'):
            sys.exit(f'{a.saida} já tem o pacote {a.grupo}: use uma pasta vazia')
    lista = fontes(a.fontes)
    partes = Partes(a.saida, a.grupo, a.parte)
    arqs, original, t0 = [], 0, time.time()
    for k, (rel, abrir, tam, mtime) in enumerate(lista):
        comprime = not rel.lower().endswith(SEM_COMPRESSAO)
        c = ctr(K, iv_de(K, rel))
        sha = hashlib.sha256()
        o = partes.pos
        d = zlib.compressobj(9, zlib.DEFLATED, -15) if comprime else None
        lido = 0
        with abrir() as f:
            for b in iter(lambda: f.read(4 << 20), b''):
                sha.update(b)
                lido += len(b)
                partes.gravar(c.encrypt(d.compress(b) if d else b))
        if d:
            partes.gravar(c.encrypt(d.flush()))
        if lido != tam:
            sys.exit(f'tamanho mudou durante a leitura: {rel}')
        arqs.append({'p': rel, 'o': o, 'z': partes.pos - o, 'c': 1 if comprime else 0, 'n': tam, 'h': sha.hexdigest(),
                     'm': mtime})
        original += tam
        if (k + 1) % 200 == 0:
            print(f'[vivo] {k + 1}/{len(lista)} arquivos, {partes.pos / 1e9:.2f} GB, {time.time() - t0:.0f} s', flush=True)
    partes.fechar()
    man = {'partes': partes.tamanhos, 'arquivos': arqs, 'original': original, 'vazias': []}
    cab = {'formato': 1, 'jogo': 'PCSE00005', 'grupo': a.grupo, 'versao': a.versao, 'arquivos': len(arqs),
           'original': original, 'cifrado': partes.pos, 'verifica_chave': verifica(K)}
    cj = json.dumps(cab, ensure_ascii=False).encode('utf-8')
    d = zlib.compressobj(9, zlib.DEFLATED, -15)
    mz = d.compress(json.dumps(man, ensure_ascii=False, separators=(',', ':')).encode('utf-8')) + d.flush()
    with open(os.path.join(a.saida, f'{a.grupo}__manifesto.bin'), 'wb') as f:
        f.write(b'VTPK1\n' + struct.pack('<I', len(cj)) + cj + ctr(K, iv_de(K, 'manifesto')).encrypt(mz))
    print(f'[fim] {a.grupo}: {len(arqs)} arquivos, {original} bytes -> {partes.pos} em {len(partes.tamanhos)} partes, '
          f'{time.time() - t0:.0f} s', flush=True)


def conferir(a, K):
    """decifra tudo como o celular faria e confere o SHA-256 de cada arquivo"""
    b = open(os.path.join(a.conferir, f'{a.grupo}__manifesto.bin'), 'rb').read()
    assert b[:6] == b'VTPK1\n'
    n = struct.unpack('<I', b[6:10])[0]
    cab = json.loads(b[10:10 + n])
    if cab['verifica_chave'] != verifica(K):
        sys.exit('a chave não confere')
    man = json.loads(zlib.decompress(ctr(K, iv_de(K, 'manifesto')).decrypt(b[10 + n:]), -15))
    nomes = [os.path.join(a.conferir, f'{a.grupo}__sfxt-{i + 1:02d}.bin') for i in range(len(man['partes']))]
    for p, t in zip(nomes, man['partes']):
        if os.path.getsize(p) != t:
            sys.exit(f'parte com tamanho errado: {p}')
    fluxo = [open(p, 'rb') for p in nomes]
    inicio = [0]
    for t in man['partes']:
        inicio.append(inicio[-1] + t)

    def ler(pos, n):
        out = bytearray()
        while n > 0:
            i = max(k for k in range(len(fluxo)) if inicio[k] <= pos)
            fluxo[i].seek(pos - inicio[i])
            b = fluxo[i].read(min(n, inicio[i + 1] - pos))
            if not b:
                break
            out += b
            pos += len(b)
            n -= len(b)
        return bytes(out)

    ruins = 0
    for x in man['arquivos']:
        c = ctr(K, iv_de(K, x['p']))
        sha = hashlib.sha256()
        d = zlib.decompressobj(-15) if x['c'] else None
        pos, total = x['o'], 0
        while pos < x['o'] + x['z']:
            b = c.decrypt(ler(pos, min(4 << 20, x['o'] + x['z'] - pos)))
            pos += len(b)
            if d:
                b = d.decompress(b)
            sha.update(b)
            total += len(b)
        if d:
            b = d.flush()
            sha.update(b)
            total += len(b)
        if sha.hexdigest() != x['h'] or total != x['n']:
            ruins += 1
            print('RUIM', x['p'])
    print(f'conferido: {len(man["arquivos"])} arquivos, {ruins} ruins, {cab["original"]} bytes')
    sys.exit(1 if ruins else 0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--pkg', required=True)
    ap.add_argument('--licenca', required=True)
    ap.add_argument('--grupo', required=True)
    ap.add_argument('--saida')
    ap.add_argument('--versao', default='')
    ap.add_argument('--parte', type=int, default=PARTE_PADRAO)
    ap.add_argument('--conferir')
    ap.add_argument('fontes', nargs='*')
    a = ap.parse_args()
    K = chave(a.pkg, a.licenca)
    if a.conferir:
        conferir(a, K)
    else:
        if not a.saida or not a.fontes:
            sys.exit('faltam --saida e as fontes')
        empacotar(a, K)


if __name__ == '__main__':
    main()

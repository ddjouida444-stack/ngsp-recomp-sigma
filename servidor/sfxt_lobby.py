#!/usr/bin/env python3
"""Servidor de partidas do SFxT (Android/PC): salas, busca e repasse, num socket UDP só.

O jogo continua falando com a "PSN" dele (SceNpMatching2, emulado em runtime/vitart/hle_np.cpp); este servidor faz o
papel do servidor de salas: quem cria um lobby ou procura uma ranqueada publica a sala com os atributos do próprio jogo,
quem procura recebe as salas que passam nos filtros do jogo, e na entrada os dois são apresentados para a luta ir
direto entre eles (furo no NAT). Quando a rede não deixa (NAT simétrico, CGNAT do 4G), os pacotes passam por aqui.

Uso:  python3 sfxt_lobby.py [--porta 3660] [--log]
Sem dependências além do Python 3.8+.

Pacotes (todos começam com b"SFXT" + tipo; inteiros em big-endian; IP em ordem de rede, como no socket):
  0x30 OLA       cliente -> servidor  versão(1) npid(16)                      (registro e batimento, a cada ~10 s)
  0x31 OLA_OK    servidor -> cliente  ip(4) porta(2)                          (o endereço público do cliente)
  0x32 SALA      cliente -> servidor  sala(8) token(2) max(2) cur(2) ni(1) {id(2) val(4)}* nb(1) {id(2) n(2) dados}*
  0x33 SALA_FIM  cliente -> servidor  sala(8)
  0x34 BUSCA     cliente -> servidor  pedido(2) nf(1) {op(1) id(2) val(4)}*
  0x35 ACHOU     servidor -> cliente  pedido(2) parte(1) partes(1) n(1) {ip(4) porta(2) token(2) npid(16) sala(8)
                                      max(2) cur(2) ni(1) {id(2) val(4)}* nb(1) {id(2) n(2) dados}*}*
  0x36 ENTRAR    cliente -> servidor  sala(8) ip(4) porta(2)                  (o convidado vai entrar na sala do dono)
  0x37 VEM       servidor -> dono     ip(4) porta(2) npid(16)                 (o endereço do convidado, para furar o NAT)
  0x38 REPASSA   cliente -> servidor  ip(4) porta(2) dados                    (mandar dados ao outro pelo servidor)
  0x39 REPASSADO servidor -> cliente  ip(4) porta(2) dados                    (dados de outro cliente)
Filtros (os do Matching2): 1 igual, 2 diferente, 3 menor, 4 menor ou igual, 5 maior, 6 maior ou igual.
"""
import argparse
import asyncio
import socket
import struct
import time

VERSAO = 1
SALA_VALIDADE = 20.0      # s sem SALA: a sala some
CLIENTE_VALIDADE = 90.0   # s sem nenhum pacote: o cliente some (e as salas dele)
MAX_RESULTADOS = 16
MAX_BIN = 128
MAX_PACOTE = 1200         # bytes de dados por datagrama de resposta (abaixo do MTU da internet móvel)
REPASSE_POR_SEGUNDO = 400 # por cliente
TIPO_OLA, TIPO_OLA_OK, TIPO_SALA, TIPO_SALA_FIM, TIPO_BUSCA, TIPO_ACHOU, TIPO_ENTRAR, TIPO_VEM, TIPO_REPASSA, \
    TIPO_REPASSADO = range(0x30, 0x3A)
CAB = b"SFXT"


def ip_bytes(ip):
    return socket.inet_aton(ip)


def ip_str(b):
    return socket.inet_ntoa(b)


class Cliente:
    __slots__ = ("npid", "visto", "janela", "contagem")

    def __init__(self):
        self.npid = b"\0" * 16
        self.visto = time.monotonic()
        self.janela = 0.0
        self.contagem = 0


class Sala:
    __slots__ = ("dono", "sala", "token", "max", "cur", "ints", "bins", "visto")

    def __init__(self, dono, sala):
        self.dono, self.sala = dono, sala
        self.token = self.max = self.cur = 0
        self.ints, self.bins = [], []
        self.visto = time.monotonic()

    def bytes(self, clientes):
        ip, porta = self.dono
        c = clientes.get(self.dono)
        b = bytearray(ip_bytes(ip) + struct.pack(">HH", porta, self.token) + (c.npid if c else b"\0" * 16))
        b += struct.pack(">QHHB", self.sala, self.max, self.cur, len(self.ints))
        for i, v in self.ints:
            b += struct.pack(">HI", i, v)
        b.append(len(self.bins))
        for i, d in self.bins:
            b += struct.pack(">HH", i, len(d)) + d
        return bytes(b)


def passa(filtros, ints):
    vals = dict(ints)
    for op, i, v in filtros:
        x = vals.get(i)
        if x is None:
            return False
        if not {1: x == v, 2: x != v, 3: x < v, 4: x <= v, 5: x > v, 6: x >= v}.get(op, True):
            return False
    return True


class Servidor(asyncio.DatagramProtocol):
    def __init__(self, log):
        self.log = log
        self.clientes = {}   # (ip, porta) -> Cliente
        self.salas = {}      # (dono, sala) -> Sala
        self.t = None

    def connection_made(self, transporte):
        self.t = transporte

    def manda(self, para, tipo, dados=b""):
        self.t.sendto(CAB + bytes([tipo]) + dados, para)

    def registra(self, de):
        c = self.clientes.get(de)
        if c is None:
            c = self.clientes[de] = Cliente()
        c.visto = time.monotonic()
        return c

    def datagram_received(self, d, de):
        if len(d) < 5 or d[:4] != CAB:
            return
        tipo, b = d[4], d[5:]
        try:
            if tipo == TIPO_OLA and len(b) >= 17:
                c = self.registra(de)
                c.npid = b[1:17]
                self.manda(de, TIPO_OLA_OK, ip_bytes(de[0]) + struct.pack(">H", de[1]))
            elif tipo == TIPO_SALA and len(b) >= 15:
                self.registra(de)
                self.sala(de, b)
            elif tipo == TIPO_SALA_FIM and len(b) >= 8:
                self.salas.pop((de, struct.unpack(">Q", b[:8])[0]), None)
            elif tipo == TIPO_BUSCA and len(b) >= 3:
                self.registra(de)
                self.busca(de, b)
            elif tipo == TIPO_ENTRAR and len(b) >= 14:
                self.registra(de)
                dono = (ip_str(b[8:12]), struct.unpack(">H", b[12:14])[0])
                if dono in self.clientes:
                    c = self.clientes[de]
                    self.manda(dono, TIPO_VEM, ip_bytes(de[0]) + struct.pack(">H", de[1]) + c.npid)
                    if self.log:
                        print(f"entrar: {de} -> sala de {dono}", flush=True)
            elif tipo == TIPO_REPASSA and len(b) >= 6:
                self.repassa(de, b)
        except (struct.error, OSError, ValueError) as e:
            if self.log:
                print(f"pacote ruim de {de}: {e}", flush=True)

    def sala(self, de, b):
        sala, token, mx, cur, ni = struct.unpack(">QHHHB", b[:15])
        o = 15
        ints = []
        for _ in range(min(ni, 32)):
            ints.append(struct.unpack(">HI", b[o:o + 6]))
            o += 6
        bins = []
        if o < len(b):
            nb = b[o]
            o += 1
            for _ in range(min(nb, 8)):
                i, n = struct.unpack(">HH", b[o:o + 4])
                o += 4
                bins.append((i, bytes(b[o:o + min(n, MAX_BIN)])))
                o += n
        s = self.salas.get((de, sala))
        if s is None:
            s = self.salas[(de, sala)] = Sala(de, sala)
            if self.log:
                print(f"sala nova {sala:016x} de {de}: {mx} vagas, ints {ints}", flush=True)
        s.token, s.max, s.cur, s.ints, s.bins, s.visto = token, mx, cur, ints, bins, time.monotonic()

    def busca(self, de, b):
        pedido, nf = struct.unpack(">HB", b[:3])
        filtros = [struct.unpack(">BHI", b[3 + 7 * i:10 + 7 * i]) for i in range(min(nf, 16)) if 10 + 7 * i <= len(b)]
        achadas = [s for s in sorted(self.salas.values(), key=lambda s: -s.visto)
                   if s.dono != de and s.cur < s.max and passa(filtros, s.ints)][:MAX_RESULTADOS]
        blocos = [s.bytes(self.clientes) for s in achadas]
        partes, atual = [], []
        for bl in blocos:  # várias partes se não couber num datagrama
            if atual and sum(map(len, atual)) + len(bl) > MAX_PACOTE:
                partes.append(atual)
                atual = []
            atual.append(bl)
        partes.append(atual)
        for k, p in enumerate(partes):
            self.manda(de, TIPO_ACHOU, struct.pack(">HBBB", pedido, k, len(partes), len(p)) + b"".join(p))
        if self.log:
            print(f"busca de {de} filtros {filtros}: {len(achadas)} sala(s)", flush=True)

    def repassa(self, de, b):
        c = self.clientes.get(de)
        if c is None:
            return
        agora = time.monotonic()
        if agora - c.janela >= 1.0:
            c.janela, c.contagem = agora, 0
        c.contagem += 1
        if c.contagem > REPASSE_POR_SEGUNDO:
            return
        c.visto = agora
        para = (ip_str(b[:4]), struct.unpack(">H", b[4:6])[0])
        if para not in self.clientes:
            return
        self.manda(para, TIPO_REPASSADO, ip_bytes(de[0]) + struct.pack(">H", de[1]) + b[6:6 + 1400])

    async def faxina(self):
        while True:
            await asyncio.sleep(5)
            agora = time.monotonic()
            for k in [k for k, c in self.clientes.items() if agora - c.visto > CLIENTE_VALIDADE]:
                del self.clientes[k]
            for k in [k for k, s in self.salas.items() if agora - s.visto > SALA_VALIDADE or s.dono not in self.clientes]:
                del self.salas[k]


async def principal(porta, log):
    laco = asyncio.get_running_loop()
    srv = Servidor(log)
    await laco.create_datagram_endpoint(lambda: srv, local_addr=("0.0.0.0", porta))
    print(f"servidor de partidas do SFxT na porta UDP {porta}", flush=True)
    await srv.faxina()


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--porta", type=int, default=3660)
    ap.add_argument("--log", action="store_true")
    a = ap.parse_args()
    asyncio.run(principal(a.porta, a.log))

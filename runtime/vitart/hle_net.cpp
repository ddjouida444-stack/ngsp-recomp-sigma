// Sockets do Vita (SceNet) e o transporte P2P do online, sem servidor.
//
// O SFxT usa os sockets P2P do Vita: SCE_NET_SOCK_DGRAM_P2P (6) e SCE_NET_SOCK_STREAM_P2P (10), com bind na porta
// 3658 (a porta P2P da PSN) e uma "porta virtual" (sin_vport, 20000) que multiplexa várias conexões na mesma porta
// UDP. Aqui todo socket P2P é virtual: um único socket UDP de verdade no host (porta net_port= do ini, padrão 3658)
// leva tudo, e uma thread de recepção entrega cada datagrama ao socket virtual certo pela porta virtual de destino.
// O STREAM_P2P vira um fluxo confiável sobre UDP (SYN/SYNACK, sequência, ACK cumulativo, retransmissão).
//
// No fio, todo pacote começa com "SFXT" + tipo (1 byte):
//   1 DGRAM   vsrc(2) vdst(2) dados
//   2 SYN     vsrc(2) vdst(2) conexão(4)
//   3 SYNACK  vsrc(2) vdst(2) conexão(4)
//   4 DATA    conexão(4) seq(4) dados
//   5 ACK     conexão(4) próximo_seq_esperado(4)
//   6 FIN     conexão(4)
//   0x10..    controle do Matching2 (salas), tratado em hle_np.cpp via net_ctrl_handler
//   0x30..    servidor de partidas (servidor/sfxt_lobby.py): salas, busca, apresentação e repasse
// Repasse: para um par que veio do servidor (net_marca_remoto), cada pacote sai direto E pelo servidor até chegar o
// primeiro pacote direto dele (o furo no NAT funcionou); daí em diante só direto. O que chega repassado (0x39) é
// desembrulhado e entregue como se viesse do par.
// Endereço no jogo = IP do par + porta 3658 + vport; o par de verdade é IP:porta UDP (aprendido ao receber, ou pela
// sinalização do Matching2). Erros: 0x80410100 | errno (BSD), e o errno fica em sceNetErrnoLoc.
#include "vitart.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
using hsock = SOCKET;
static const hsock HSOCK_BAD = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using hsock = int;
static const hsock HSOCK_BAD = -1;
#endif

namespace vt {

constexpr uint32_t SCE_OK = 0;

// chamado pelo Matching2 (hle_np.cpp) para os pacotes de controle 0x10.. (salas, sinalização)
void (*net_ctrl_handler)(uint32_t ip, uint16_t port, const uint8_t *d, size_t n) = nullptr;

namespace {

bool log_net() {
    static const bool on = [] {
        const char *e = getenv("VITART_LOG_NET");
        return e && *e && *e != '0';
    }();
    return on;
}
#define NETLOG(...) do { if (log_net()) logf("vitart: net: " __VA_ARGS__); } while (0)

// errno do BSD (o Vita usa os mesmos números)
enum { E_BADF = 9, E_AGAIN = 35, E_INPROGRESS = 36, E_ALREADY = 37, E_NOTSOCK = 38, E_INVAL = 22, E_ADDRINUSE = 48,
       E_ISCONN = 56, E_NOTCONN = 57, E_TIMEDOUT = 60, E_CONNREFUSED = 61, E_PROTONOSUPPORT = 43 };
enum { T_STREAM = 1, T_DGRAM = 2, T_RAW = 3, T_DGRAM_P2P = 6, T_STREAM_P2P = 10 };
enum { EP_IN = 1, EP_OUT = 2, EP_ERR = 8, EP_HUP = 0x10 };
enum { P_DGRAM = 1, P_SYN = 2, P_SYNACK = 3, P_DATA = 4, P_ACK = 5, P_FIN = 6, P_ECHO = 7, P_ECHOR = 8 };
constexpr uint16_t P2P_PORT = 3658;
constexpr int VMSG_DONTWAIT = 0x80;

// errno POR THREAD (cada thread do guest roda numa thread do host), como no sistema: o jogo lê *sceNetErrnoLoc()
// logo depois de uma chamada que falhou (0x816a87ac: Recvfrom < 0 -> errno 35/36 = "sem dados", outro = conexão
// morta); global, a thread do ping (t40) podia sobrescrever o de outra no meio.
uint32_t errno_addr() {
    thread_local uint32_t a = 0;
    if (!a) a = galloc(Pool::user, 16, 16, "sceNet errno");
    return a;
}
void set_errno(int e) {
    if (const uint32_t a = errno_addr()) wr32(a, (uint32_t)e);
}
uint32_t err(int e) {
    set_errno(e);
    return 0x80410100u | (uint32_t)e;
}

using Clock = std::chrono::steady_clock;

struct Dgram {
    uint32_t ip; // ordem de rede
    uint16_t vsrc;
    std::vector<uint8_t> d;
};

struct Conn; // conexão de fluxo (STREAM_P2P)

struct VSock {
    int type = 0;
    bool nbio = false;
    uint16_t vport = 0; // ordem do host
    bool bound = false, listening = false, closed = false;
    std::deque<Dgram> rx;      // DGRAM_P2P
    std::deque<int> backlog;   // ids de conexões aceitáveis (socket que escuta)
    Conn *conn = nullptr;      // socket de fluxo conectado
    uint32_t rcvtimeo_us = 0;
};

struct Conn {
    uint32_t id = 0;
    uint32_t ip = 0;     // ordem de rede
    uint16_t port = 0;   // UDP do par, ordem do host
    uint16_t vlocal = 0, vremote = 0;
    bool established = false, peer_fin = false, refused = false;
    int sock = 0;        // socket virtual dono
    // envio confiável
    uint32_t next_seq = 0;
    std::map<uint32_t, std::vector<uint8_t>> unacked;
    Clock::time_point last_tx{};
    // recepção em ordem
    uint32_t want = 0;
    std::map<uint32_t, std::vector<uint8_t>> ooo;
    std::deque<uint8_t> in;
    Clock::time_point last_rx = Clock::now();
};

std::mutex g_m;
std::condition_variable g_cv;
std::map<int, VSock> g_socks;
std::map<uint32_t, Conn *> g_conns; // id -> conexão
int g_next_sock = 1;

struct EpEntry { uint32_t events; uint64_t data; };
std::map<int, std::map<int, EpEntry>> g_epolls;
int g_next_ep = 1;

hsock g_udp = HSOCK_BAD;
uint16_t g_udp_port = 0;
std::map<uint32_t, uint16_t> g_peer_port; // IP do par (rede) -> porta UDP (host)
std::atomic<bool> g_rx_run{false};

uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
void put16(std::vector<uint8_t> &v, uint16_t x) { v.push_back((uint8_t)(x >> 8)), v.push_back((uint8_t)x); }
void put32(std::vector<uint8_t> &v, uint32_t x) { for (int s = 24; s >= 0; s -= 8) v.push_back((uint8_t)(x >> s)); }

std::vector<uint8_t> hdr(uint8_t t) { return {'S', 'F', 'X', 'T', t}; }

// servidor de partidas (com g_m): endereço e os pares que vieram dele
uint32_t g_srv_ip = 0;   // ordem de rede; 0 = sem servidor
uint16_t g_srv_port = 0;
std::set<uint64_t> g_remotos, g_diretos;
constexpr uint8_t S_REPASSA = 0x38, S_REPASSADO = 0x39;
uint64_t chave_par(uint32_t ip, uint16_t port) { return (uint64_t)ip << 16 | port; }
// Até o caminho direto ser confirmado o par manda cada pacote pelos dois caminhos: a cópia que chega pelo outro caminho
// em menos de 1,5 s é descartada (o jogo veria a mensagem duas vezes). Repetição pelo MESMO caminho passa (é do jogo).
struct Visto { std::chrono::steady_clock::time_point t; bool repassado; };
std::map<uint64_t, Visto> g_vistos_rx;
bool copia_do_outro_caminho(uint32_t ip, uint16_t port, const uint8_t *d, size_t n, bool repassado) {
    if (!g_srv_ip || !g_remotos.count(chave_par(ip, port))) return false;
    uint64_t h = 1469598103934665603ull ^ chave_par(ip, port);
    for (size_t i = 0; i < n; i++) h = (h ^ d[i]) * 1099511628211ull;
    const auto agora = std::chrono::steady_clock::now();
    if (g_vistos_rx.size() > 4096)
        for (auto it = g_vistos_rx.begin(); it != g_vistos_rx.end();)
            it = agora - it->second.t > std::chrono::milliseconds(1500) ? g_vistos_rx.erase(it) : std::next(it);
    auto it = g_vistos_rx.find(h);
    if (it != g_vistos_rx.end() && agora - it->second.t < std::chrono::milliseconds(1500) && it->second.repassado != repassado) {
        g_vistos_rx.erase(it);
        return true;
    }
    g_vistos_rx[h] = {agora, repassado};
    return false;
}

void udp_send_to(uint32_t ip, uint16_t port, const uint8_t *d, size_t n) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = ip;
    a.sin_port = htons(port);
    sendto(g_udp, reinterpret_cast<const char *>(d), (int)n, 0, reinterpret_cast<sockaddr *>(&a), sizeof a);
}
void udp_send_raw(uint32_t ip, uint16_t port, const std::vector<uint8_t> &p) {
    if (g_udp == HSOCK_BAD) return;
    udp_send_to(ip, port, p.data(), p.size());
    const uint64_t k = chave_par(ip, port);
    if (g_srv_ip && g_remotos.count(k) && !g_diretos.count(k)) { // ainda sem caminho direto: também pelo servidor
        std::vector<uint8_t> r = hdr(S_REPASSA);
        r.insert(r.end(), reinterpret_cast<const uint8_t *>(&ip), reinterpret_cast<const uint8_t *>(&ip) + 4);
        put16(r, port);
        r.insert(r.end(), p.begin(), p.end());
        udp_send_to(g_srv_ip, g_srv_port, r.data(), r.size());
    }
}
uint16_t porta_do_par(uint32_t ip) {
    auto it = g_peer_port.find(ip);
    return it != g_peer_port.end() ? it->second : P2P_PORT;
}

void conn_send_segment(Conn *c, uint32_t seq, const std::vector<uint8_t> &d) {
    std::vector<uint8_t> p = hdr(P_DATA);
    put32(p, c->id), put32(p, seq);
    p.insert(p.end(), d.begin(), d.end());
    udp_send_raw(c->ip, c->port, p);
}
void conn_send_ack(Conn *c) {
    std::vector<uint8_t> p = hdr(P_ACK);
    put32(p, c->id), put32(p, c->want);
    udp_send_raw(c->ip, c->port, p);
}

// Resposta de eco ICMP para o socket bruto `sock` (com g_m travado). O SFxT mede o ping até o gateway e até os pares
// (0x816a7c6a / 0x816a7e1a): lê o IHL do byte 0, exige tipo 0 e id 0xa33e, tira o tempo dos dados e confere a origem
// no cabeçalho IP (+12) contra o alvo.
void icmp_responde(int sock, uint32_t ip_alvo, const uint8_t *icmp, size_t n) {
    auto it = g_socks.find(sock);
    if (it == g_socks.end() || it->second.type != T_RAW || it->second.closed || n < 8 || icmp[0] != 8) return;
    std::vector<uint8_t> r(20 + n, 0);
    r[0] = 0x45, r[2] = (uint8_t)((20 + n) >> 8), r[3] = (uint8_t)(20 + n), r[8] = 64, r[9] = 1;
    std::memcpy(&r[12], &ip_alvo, 4);
    std::memcpy(&r[20], icmp, n);
    r[20] = 0, r[22] = r[23] = 0;
    uint32_t sum = 0;
    for (size_t i = 0; i + 1 < n; i += 2) sum += (uint32_t)r[20 + i] << 8 | r[21 + i];
    if (n & 1) sum += (uint32_t)r[20 + n - 1] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    r[22] = (uint8_t)(~sum >> 8), r[23] = (uint8_t)~sum;
    if (it->second.rx.size() < 64) it->second.rx.push_back({ip_alvo, 0, std::move(r)});
    g_cv.notify_all();
}

// Pacote recebido (com g_m travado).
void on_packet(uint32_t ip, uint16_t port, const uint8_t *d, size_t n) {
    if (n < 5 || std::memcmp(d, "SFXT", 4) != 0) return;
    const uint8_t t = d[4];
    const uint8_t *b = d + 5;
    const size_t m = n - 5;
    g_peer_port[ip] = port;
    if (t >= 0x10) {
        if (net_ctrl_handler) net_ctrl_handler(ip, port, d, n);
        return;
    }
    switch (t) {
    case P_ECHO: { // eco pedido pelo par: devolve igual
        std::vector<uint8_t> p = hdr(P_ECHOR);
        p.insert(p.end(), b, b + m);
        udp_send_raw(ip, port, p);
        break;
    }
    case P_ECHOR: // {u32 socket; ICMP}
        if (m >= 12) icmp_responde((int)be32(b), ip, b + 4, m - 4);
        break;
    case P_DGRAM: {
        if (m < 4) return;
        const uint16_t vsrc = be16(b), vdst = be16(b + 2);
        for (auto &[id, s] : g_socks)
            if (s.type == T_DGRAM_P2P && s.bound && !s.closed && s.vport == vdst) {
                if (s.rx.size() < 256) s.rx.push_back({ip, vsrc, std::vector<uint8_t>(b + 4, b + m)});
                break;
            }
        break;
    }
    case P_SYN: {
        if (m < 8) return;
        const uint16_t vsrc = be16(b), vdst = be16(b + 2);
        const uint32_t cid = be32(b + 4);
        if (g_conns.count(cid)) { // SYN repetido: repete o SYNACK
            Conn *c = g_conns[cid];
            std::vector<uint8_t> p = hdr(P_SYNACK);
            put16(p, c->vlocal), put16(p, c->vremote), put32(p, cid);
            udp_send_raw(ip, port, p);
            return;
        }
        for (auto &[id, s] : g_socks) {
            if (s.type != T_STREAM_P2P || !s.listening || s.closed || s.vport != vdst) continue;
            const int nid = g_next_sock++;
            VSock &ns = g_socks[nid];
            ns.type = T_STREAM_P2P, ns.vport = vdst, ns.bound = true, ns.nbio = s.nbio;
            Conn *c = new Conn;
            c->id = cid, c->ip = ip, c->port = port, c->vlocal = vdst, c->vremote = vsrc, c->established = true;
            c->sock = nid;
            ns.conn = c;
            g_conns[cid] = c;
            g_socks[id].backlog.push_back(nid);
            std::vector<uint8_t> p = hdr(P_SYNACK);
            put16(p, vdst), put16(p, vsrc), put32(p, cid);
            udp_send_raw(ip, port, p);
            NETLOG("conexão %08x aceita de %08x:%u (vport %u)", cid, ip, port, vdst);
            break;
        }
        break;
    }
    case P_SYNACK: {
        if (m < 8) return;
        auto it = g_conns.find(be32(b + 4));
        if (it != g_conns.end() && !it->second->established) {
            it->second->established = true;
            it->second->port = port;
            NETLOG("conexão %08x estabelecida", it->second->id);
        }
        break;
    }
    case P_DATA: {
        if (m < 8) return;
        auto it = g_conns.find(be32(b));
        if (it == g_conns.end()) return;
        Conn *c = it->second;
        const uint32_t seq = be32(b + 4);
        c->last_rx = Clock::now();
        if ((int32_t)(seq - c->want) >= 0) c->ooo.emplace(seq, std::vector<uint8_t>(b + 8, b + m));
        for (auto o = c->ooo.find(c->want); o != c->ooo.end(); o = c->ooo.find(c->want)) {
            c->in.insert(c->in.end(), o->second.begin(), o->second.end());
            c->ooo.erase(o);
            c->want++;
        }
        conn_send_ack(c);
        break;
    }
    case P_ACK: {
        if (m < 8) return;
        auto it = g_conns.find(be32(b));
        if (it == g_conns.end()) return;
        const uint32_t upto = be32(b + 4);
        Conn *c = it->second;
        c->last_rx = Clock::now();
        for (auto u = c->unacked.begin(); u != c->unacked.end();)
            u = (int32_t)(u->first - upto) < 0 ? c->unacked.erase(u) : std::next(u);
        break;
    }
    case P_FIN: {
        if (m < 4) return;
        auto it = g_conns.find(be32(b));
        if (it != g_conns.end()) it->second->peer_fin = true;
        break;
    }
    default: break;
    }
}

// retransmissão dos segmentos sem ACK e dos SYN pendentes (com g_m travado)
void tick() {
    const auto now = Clock::now();
    for (auto &[cid, c] : g_conns) {
        if (now - c->last_tx < std::chrono::milliseconds(120)) continue;
        if (!c->established) {
            std::vector<uint8_t> p = hdr(P_SYN);
            put16(p, c->vlocal), put16(p, c->vremote), put32(p, c->id);
            udp_send_raw(c->ip, c->port, p);
        } else {
            for (auto &[seq, d] : c->unacked) conn_send_segment(c, seq, d);
        }
        c->last_tx = now;
    }
}

// ---- STUN (RFC 5389) no mesmo socket UDP do jogo: o mapeamento do NAT é o mesmo que a luta vai usar
uint32_t g_pub_ip = 0;      // ordem de rede
uint16_t g_pub_port = 0;    // ordem do host
bool g_stun_ok = false;
uint8_t g_stun_tx[12] = {};
constexpr uint32_t STUN_COOKIE = 0x2112A442u;

// resposta de Binding (0x0101) com o nosso id de transação: XOR-MAPPED-ADDRESS (0x0020) ou MAPPED-ADDRESS (0x0001)
bool stun_resposta(const uint8_t *d, size_t n) {
    if (n < 20 || be16(d) != 0x0101 || be32(d + 4) != STUN_COOKIE || std::memcmp(d + 8, g_stun_tx, 12) != 0) return false;
    const size_t fim = std::min(n, (size_t)20 + be16(d + 2));
    for (size_t i = 20; i + 4 <= fim;) {
        const uint16_t t = be16(d + i), len = be16(d + i + 2);
        const uint8_t *v = d + i + 4;
        if (i + 4 + len > fim) break;
        if ((t == 0x0020 || t == 0x0001) && len >= 8 && v[1] == 0x01) {
            uint16_t port = be16(v + 2);
            uint32_t ip_host = be32(v + 4);
            if (t == 0x0020) port ^= (uint16_t)(STUN_COOKIE >> 16), ip_host ^= STUN_COOKIE;
            g_pub_ip = htonl(ip_host), g_pub_port = port, g_stun_ok = true;
            return true;
        }
        i += 4 + ((len + 3u) & ~3u);
    }
    return true; // era STUN, mesmo sem endereço
}

void rx_thread() {
    std::vector<uint8_t> buf(65536);
    while (g_rx_run) {
        fd_set fs;
        FD_ZERO(&fs);
        FD_SET(g_udp, &fs);
        timeval tv{0, 20000};
        const int r = select((int)g_udp + 1, &fs, nullptr, nullptr, &tv);
        std::lock_guard<std::mutex> lk(g_m);
        if (r > 0) {
            sockaddr_in from{};
            socklen_t fl = sizeof from;
            const int n = (int)recvfrom(g_udp, reinterpret_cast<char *>(buf.data()), (int)buf.size(), 0,
                                        reinterpret_cast<sockaddr *>(&from), &fl);
            const uint32_t fip = from.sin_addr.s_addr;
            const uint16_t fport = ntohs(from.sin_port);
            if (n > 0 && !stun_resposta(buf.data(), (size_t)n)) {
                const uint8_t *d = buf.data();
                if (g_srv_ip && fip == g_srv_ip && fport == g_srv_port && n >= 11 && std::memcmp(d, "SFXT", 4) == 0 &&
                    d[4] == S_REPASSADO) { // de um par, pelo servidor
                    uint32_t sip;
                    std::memcpy(&sip, d + 5, 4);
                    const uint16_t sport = be16(d + 9);
                    g_remotos.insert(chave_par(sip, sport));
                    if (!g_diretos.count(chave_par(sip, sport)) && !copia_do_outro_caminho(sip, sport, d + 11, (size_t)n - 11, true))
                        on_packet(sip, sport, d + 11, (size_t)n - 11);
                } else {
                    if (!g_diretos.count(chave_par(fip, fport)) && g_remotos.count(chave_par(fip, fport))) {
                        g_diretos.insert(chave_par(fip, fport));
                        logf("vitart: net: caminho direto com %08x:%u (o repasse pelo servidor para)", fip, fport);
                    }
                    if (!copia_do_outro_caminho(fip, fport, d, (size_t)n, false)) on_packet(fip, fport, d, (size_t)n);
                }
            }
        }
        tick();
        g_cv.notify_all();
    }
}

// abre o socket UDP do host (uma vez)
bool udp_up() {
    if (g_udp != HSOCK_BAD) return true;
#ifdef _WIN32
    static WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    g_udp = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_udp == HSOCK_BAD) return false;
    { // a busca de salas na rede local sai em broadcast (hle_np.cpp, C_LAN_BUSCA)
        int um = 1;
        setsockopt(g_udp, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char *>(&um), sizeof um);
    }
    int port = std::atoi(ini_str("net_port", "3658").c_str());
    if (port <= 0 || port > 65535) port = P2P_PORT;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (bind(g_udp, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) {
        a.sin_port = 0; // porta ocupada (dois jogos no mesmo PC): qualquer uma
        bind(g_udp, reinterpret_cast<sockaddr *>(&a), sizeof a);
    }
    sockaddr_in me{};
    socklen_t ml = sizeof me;
    getsockname(g_udp, reinterpret_cast<sockaddr *>(&me), &ml);
    g_udp_port = ntohs(me.sin_port);
    logf("vitart: net: socket UDP do online na porta %u", g_udp_port);
    g_rx_run = true;
    std::thread(rx_thread).detach();
    return true;
}

// SceNetSockaddrIn: len(1) family(1) port(2, rede) addr(4, rede) vport(2, rede) zero(6)
void escreve_addr(uint32_t p, uint32_t lenp, uint32_t ip, uint16_t vport) {
    if (!p) return;
    uint8_t a[16] = {16, 2};
    a[2] = (uint8_t)(P2P_PORT >> 8), a[3] = (uint8_t)P2P_PORT; // porta P2P do Vita, igual à da sinalização
    std::memcpy(a + 4, &ip, 4);
    a[8] = (uint8_t)(vport >> 8), a[9] = (uint8_t)vport;
    std::memcpy(ptr<void>(p), a, 16);
    if (lenp) wr32(lenp, 16);
}
void le_addr(uint32_t p, uint32_t &ip, uint16_t &vport) {
    ip = 0, vport = 0;
    if (!p) return;
    const uint8_t *a = ptr<uint8_t>(p);
    std::memcpy(&ip, a + 4, 4);
    vport = (uint16_t)(a[8] << 8 | a[9]);
}

// prontidão para o epoll (com g_m travado)
uint32_t prontidao(int id) {
    auto it = g_socks.find(id);
    if (it == g_socks.end()) return EP_ERR;
    const VSock &s = it->second;
    uint32_t ev = 0;
    if (s.type == T_DGRAM_P2P || s.type == T_RAW) ev |= EP_OUT | (s.rx.empty() ? 0 : EP_IN);
    else if (s.listening) ev |= s.backlog.empty() ? 0 : EP_IN;
    else if (s.conn) {
        if (s.conn->established) ev |= EP_OUT;
        if (!s.conn->in.empty() || s.conn->peer_fin) ev |= EP_IN;
        if (s.conn->peer_fin) ev |= EP_HUP;
    }
    return ev;
}

// espera com timeout em microssegundos (0 = não espera, UINT32_MAX = para sempre), com g_m travado em lk
template <class Pred> bool espera(std::unique_lock<std::mutex> &lk, uint32_t us, Pred ok) {
    if (ok()) return true;
    if (us == 0) return false;
    if (us == 0xFFFFFFFFu) {
        g_cv.wait(lk, ok);
        return true;
    }
    return g_cv.wait_for(lk, std::chrono::microseconds(us), ok);
}

} // namespace

// ---------------------------------------------------------------- inicialização e utilitários
VT_HLE(sceNetInit) { udp_up(); ret(ctx, SCE_OK); }
VT_HLE(sceNetTerm) { ret(ctx, SCE_OK); }
// só devolve o endereço: zerar aqui apagava o erro que o jogo veio ler (EAGAIN virava 0 e a conexão P2P caía na
// primeira leitura sem dados)
VT_HLE(sceNetErrnoLoc) { ret(ctx, errno_addr()); }
VT_HLE(sceNetHtons) { const uint16_t x = (uint16_t)arg(ctx, 0); ret(ctx, (uint16_t)(x << 8 | x >> 8)); }
VT_HLE(sceNetNtohs) { const uint16_t x = (uint16_t)arg(ctx, 0); ret(ctx, (uint16_t)(x << 8 | x >> 8)); }
// (af, const char *src, void *dst) -> 1 se válido
VT_HLE(sceNetInetPton) {
    in_addr a{};
    const int ok = arg(ctx, 1) && inet_pton(AF_INET, ptr<char>(arg(ctx, 1)), &a) == 1;
    if (ok && arg(ctx, 2)) std::memcpy(ptr<void>(arg(ctx, 2)), &a, 4);
    ret(ctx, ok ? 1 : 0);
}
// (af, const void *src, char *dst, size) -> dst
VT_HLE(sceNetInetNtop) {
    char b[INET_ADDRSTRLEN] = {};
    in_addr a{};
    if (arg(ctx, 1)) std::memcpy(&a, ptr<void>(arg(ctx, 1)), 4);
    inet_ntop(AF_INET, &a, b, sizeof b);
    const uint32_t dst = arg(ctx, 2), n = arg(ctx, 3);
    if (dst && n) {
        std::strncpy(ptr<char>(dst), b, n - 1);
        ptr<char>(dst)[n - 1] = 0;
    }
    ret(ctx, dst);
}

// ---------------------------------------------------------------- sockets
// (const char *name, int domain, int type, int protocol)
VT_HLE(sceNetSocket) {
    const int type = (int)arg(ctx, 2);
    udp_up();
    std::lock_guard<std::mutex> lk(g_m);
    const int id = g_next_sock++;
    g_socks[id].type = type;
    NETLOG("sceNetSocket(%s, tipo %d) -> %d", arg(ctx, 0) ? ptr<char>(arg(ctx, 0)) : "", type, id);
    ret(ctx, (uint32_t)id);
}
VT_HLE(sceNetSocketClose) {
    const int id = (int)arg(ctx, 0);
    std::lock_guard<std::mutex> lk(g_m);
    auto it = g_socks.find(id);
    if (it == g_socks.end()) return ret(ctx, err(E_BADF));
    if (Conn *c = it->second.conn) {
        std::vector<uint8_t> p = hdr(P_FIN);
        put32(p, c->id);
        udp_send_raw(c->ip, c->port, p);
        g_conns.erase(c->id);
        delete c;
    }
    for (int b : it->second.backlog) {
        auto bs = g_socks.find(b);
        if (bs != g_socks.end() && bs->second.conn) g_conns.erase(bs->second.conn->id), delete bs->second.conn;
        g_socks.erase(b);
    }
    g_socks.erase(it);
    for (auto &[eid, ep] : g_epolls) ep.erase(id);
    ret(ctx, SCE_OK);
}
// (s, level, optname, const void *optval, optlen)
VT_HLE(sceNetSetsockopt) {
    const int id = (int)arg(ctx, 0), level = (int)arg(ctx, 1), opt = (int)arg(ctx, 2);
    const uint32_t val = arg(ctx, 3);
    std::lock_guard<std::mutex> lk(g_m);
    auto it = g_socks.find(id);
    if (it == g_socks.end()) return ret(ctx, err(E_BADF));
    if (level == 0xffff && opt == 0x1100 && val) it->second.nbio = rd32(val) != 0;        // SCE_NET_SO_NBIO
    if (level == 0xffff && opt == 0x1006 && val) it->second.rcvtimeo_us = rd32(val);      // SO_RCVTIMEO
    ret(ctx, SCE_OK);
}
// (s, const SceNetSockaddr *addr, len)
VT_HLE(sceNetBind) {
    const int id = (int)arg(ctx, 0);
    uint32_t ip;
    uint16_t vport;
    le_addr(arg(ctx, 1), ip, vport);
    std::lock_guard<std::mutex> lk(g_m);
    auto it = g_socks.find(id);
    if (it == g_socks.end()) return ret(ctx, err(E_BADF));
    it->second.vport = vport, it->second.bound = true;
    NETLOG("sceNetBind(%d, vport %u)", id, vport);
    ret(ctx, SCE_OK);
}
VT_HLE(sceNetListen) {
    std::lock_guard<std::mutex> lk(g_m);
    auto it = g_socks.find((int)arg(ctx, 0));
    if (it == g_socks.end()) return ret(ctx, err(E_BADF));
    it->second.listening = true;
    ret(ctx, SCE_OK);
}
// (s, SceNetSockaddr *addr, unsigned *len) -> novo socket
VT_HLE(sceNetAccept) {
    const int id = (int)arg(ctx, 0);
    std::unique_lock<std::mutex> lk(g_m);
    auto it = g_socks.find(id);
    if (it == g_socks.end()) return ret(ctx, err(E_BADF));
    const bool nb = it->second.nbio;
    if (!espera(lk, nb ? 0 : 0xFFFFFFFFu, [&] { auto s = g_socks.find(id); return s == g_socks.end() || !s->second.backlog.empty(); }))
        return ret(ctx, err(E_AGAIN));
    it = g_socks.find(id);
    if (it == g_socks.end() || it->second.backlog.empty()) return ret(ctx, err(E_BADF));
    const int nid = it->second.backlog.front();
    it->second.backlog.pop_front();
    const Conn *c = g_socks[nid].conn;
    if (c) escreve_addr(arg(ctx, 1), arg(ctx, 2), c->ip, c->vremote);
    ret(ctx, (uint32_t)nid);
}
// (s, const SceNetSockaddr *addr, len): STREAM_P2P manda SYN; não bloqueante devolve EINPROGRESS
VT_HLE(sceNetConnect) {
    const int id = (int)arg(ctx, 0);
    uint32_t ip;
    uint16_t vport;
    le_addr(arg(ctx, 1), ip, vport);
    std::unique_lock<std::mutex> lk(g_m);
    auto it = g_socks.find(id);
    if (it == g_socks.end()) return ret(ctx, err(E_BADF));
    VSock &s = it->second;
    if (s.type != T_STREAM_P2P) return ret(ctx, SCE_OK); // DGRAM "conectado": nada a fazer
    if (s.conn) return ret(ctx, err(s.conn->established ? E_ISCONN : E_ALREADY));
    Conn *c = new Conn;
    c->id = (uint32_t)std::chrono::steady_clock::now().time_since_epoch().count() ^ (uint32_t)(id * 2654435761u);
    c->ip = ip, c->port = porta_do_par(ip), c->vlocal = s.vport ? s.vport : vport, c->vremote = vport, c->sock = id;
    s.conn = c;
    g_conns[c->id] = c;
    std::vector<uint8_t> p = hdr(P_SYN);
    put16(p, c->vlocal), put16(p, c->vremote), put32(p, c->id);
    udp_send_raw(c->ip, c->port, p);
    c->last_tx = Clock::now();
    NETLOG("sceNetConnect(%d -> %08x vport %u) conexão %08x", id, ip, vport, c->id);
    if (s.nbio) return ret(ctx, err(E_INPROGRESS));
    if (!espera(lk, 10000000, [&] { return c->established; })) return ret(ctx, err(E_TIMEDOUT));
    ret(ctx, SCE_OK);
}
// envio de fluxo (com g_m travado): divide em segmentos de 1200 bytes
uint32_t stream_send(Conn *c, const uint8_t *d, uint32_t n) {
    for (uint32_t off = 0; off < n; off += 1200) {
        const uint32_t k = std::min<uint32_t>(1200, n - off);
        std::vector<uint8_t> seg(d + off, d + off + k);
        const uint32_t seq = c->next_seq++;
        conn_send_segment(c, seq, seg);
        c->unacked.emplace(seq, std::move(seg));
    }
    c->last_tx = Clock::now();
    return n;
}
// (s, buf, len, flags)
VT_HLE(sceNetSend) {
    const int id = (int)arg(ctx, 0);
    const uint32_t buf = arg(ctx, 1), len = arg(ctx, 2);
    std::lock_guard<std::mutex> lk(g_m);
    auto it = g_socks.find(id);
    if (it == g_socks.end()) return ret(ctx, err(E_BADF));
    Conn *c = it->second.conn;
    if (!c || !c->established) return ret(ctx, err(c ? E_AGAIN : E_NOTCONN));
    ret(ctx, stream_send(c, ptr<uint8_t>(buf), len));
}
// (s, buf, len, flags, const SceNetSockaddr *to, tolen)
VT_HLE(sceNetSendto) {
    const int id = (int)arg(ctx, 0);
    const uint32_t buf = arg(ctx, 1), len = arg(ctx, 2), to = arg(ctx, 4);
    std::lock_guard<std::mutex> lk(g_m);
    auto it = g_socks.find(id);
    if (it == g_socks.end()) return ret(ctx, err(E_BADF));
    VSock &s = it->second;
    if (s.conn) return ret(ctx, s.conn->established ? stream_send(s.conn, ptr<uint8_t>(buf), len) : err(E_AGAIN));
    uint32_t ip;
    uint16_t vport;
    le_addr(to, ip, vport);
    if (log_net()) {
        static int n = 0;
        if (n++ < 40) {
            char hx[3 * 16 + 1] = {};
            for (uint32_t i = 0; i < len && i < 16; i++) std::snprintf(hx + 3 * i, 4, "%02x ", ptr<uint8_t>(buf)[i]);
            const uint8_t *a = to ? ptr<uint8_t>(to) : nullptr;
            NETLOG("sendto(%d, tipo %d) -> %08x porta %u vport %u, %u bytes: %s", id, s.type, ip,
                   a ? (unsigned)(a[2] << 8 | a[3]) : 0u, vport, len, hx);
        }
    }
    if (!ip) return ret(ctx, err(E_INVAL));
    if (s.type == T_RAW) { // ICMP: eco de verdade com o par (mede a latência real), resposta local para o resto
        const uint8_t *d = ptr<uint8_t>(buf);
        if (g_peer_port.count(ip)) {
            std::vector<uint8_t> p = hdr(P_ECHO);
            put32(p, (uint32_t)id);
            p.insert(p.end(), d, d + len);
            udp_send_raw(ip, g_peer_port[ip], p);
        } else {
            icmp_responde(id, ip, d, len);
        }
        return ret(ctx, len);
    }
    std::vector<uint8_t> p = hdr(P_DGRAM);
    put16(p, s.vport), put16(p, vport);
    const uint8_t *d = ptr<uint8_t>(buf);
    p.insert(p.end(), d, d + len);
    udp_send_raw(ip, porta_do_par(ip), p);
    ret(ctx, len);
}
// recepção comum a Recv e Recvfrom (com lk travado)
uint32_t do_recv(std::unique_lock<std::mutex> &lk, int id, uint32_t buf, uint32_t len, int flags, uint32_t from,
                 uint32_t fromlen) {
    auto it = g_socks.find(id);
    if (it == g_socks.end()) return err(E_BADF);
    const bool nb = it->second.nbio || (flags & VMSG_DONTWAIT);
    const uint32_t tmo = nb ? 0 : (it->second.rcvtimeo_us ? it->second.rcvtimeo_us : 0xFFFFFFFFu);
    auto pronto = [&] {
        auto s = g_socks.find(id);
        if (s == g_socks.end()) return true;
        if (s->second.conn) return !s->second.conn->in.empty() || s->second.conn->peer_fin;
        return !s->second.rx.empty();
    };
    if (!espera(lk, tmo, pronto)) return err(E_AGAIN);
    it = g_socks.find(id);
    if (it == g_socks.end()) return err(E_BADF);
    VSock &s = it->second;
    if (Conn *c = s.conn) {
        if (c->in.empty()) return 0; // par fechou
        const uint32_t k = std::min<uint32_t>(len, (uint32_t)c->in.size());
        uint8_t *dst = ptr<uint8_t>(buf);
        for (uint32_t i = 0; i < k; i++) dst[i] = c->in[i];
        c->in.erase(c->in.begin(), c->in.begin() + k);
        if (from) escreve_addr(from, fromlen, c->ip, c->vremote);
        return k;
    }
    Dgram g = std::move(s.rx.front());
    s.rx.pop_front();
    const uint32_t k = std::min<uint32_t>(len, (uint32_t)g.d.size());
    std::memcpy(ptr<void>(buf), g.d.data(), k);
    if (from) escreve_addr(from, fromlen, g.ip, g.vsrc);
    return k;
}
VT_HLE(sceNetRecv) {
    std::unique_lock<std::mutex> lk(g_m);
    ret(ctx, do_recv(lk, (int)arg(ctx, 0), arg(ctx, 1), arg(ctx, 2), (int)arg(ctx, 3), 0, 0));
}
// (s, buf, len, flags, SceNetSockaddr *from, unsigned *fromlen)
VT_HLE(sceNetRecvfrom) {
    std::unique_lock<std::mutex> lk(g_m);
    ret(ctx, do_recv(lk, (int)arg(ctx, 0), arg(ctx, 1), arg(ctx, 2), (int)arg(ctx, 3), arg(ctx, 4), arg(ctx, 5)));
}
VT_HLE(sceNetGetsockname) {
    std::lock_guard<std::mutex> lk(g_m);
    auto it = g_socks.find((int)arg(ctx, 0));
    if (it == g_socks.end()) return ret(ctx, err(E_BADF));
    escreve_addr(arg(ctx, 1), arg(ctx, 2), 0, it->second.vport);
    ret(ctx, SCE_OK);
}
VT_HLE(sceNetGetpeername) {
    std::lock_guard<std::mutex> lk(g_m);
    auto it = g_socks.find((int)arg(ctx, 0));
    if (it == g_socks.end()) return ret(ctx, err(E_BADF));
    if (!it->second.conn) return ret(ctx, err(E_NOTCONN));
    escreve_addr(arg(ctx, 1), arg(ctx, 2), it->second.conn->ip, it->second.conn->vremote);
    ret(ctx, SCE_OK);
}

// ---------------------------------------------------------------- epoll
VT_HLE(sceNetEpollCreate) {
    std::lock_guard<std::mutex> lk(g_m);
    const int id = g_next_ep++;
    g_epolls[id];
    ret(ctx, (uint32_t)id);
}
VT_HLE(sceNetEpollDestroy) {
    std::lock_guard<std::mutex> lk(g_m);
    g_epolls.erase((int)arg(ctx, 0));
    ret(ctx, SCE_OK);
}
// (eid, op 1 ADD / 2 MOD / 3 DEL, id, SceNetEpollEvent *ev {events, reserved, system[4], data u64 em +24})
VT_HLE(sceNetEpollControl) {
    const int eid = (int)arg(ctx, 0), op = (int)arg(ctx, 1), id = (int)arg(ctx, 2);
    const uint32_t ev = arg(ctx, 3);
    std::lock_guard<std::mutex> lk(g_m);
    auto it = g_epolls.find(eid);
    if (it == g_epolls.end()) return ret(ctx, err(E_BADF));
    if (op == 3) it->second.erase(id);
    else if (ev) {
        uint64_t data = 0;
        std::memcpy(&data, ptr<void>(ev + 24), 8);
        it->second[id] = {rd32(ev), data};
    }
    ret(ctx, SCE_OK);
}
// (eid, SceNetEpollEvent *events, maxevents, timeout_us) -> quantos
VT_HLE(sceNetEpollWait) {
    const int eid = (int)arg(ctx, 0), maxev = (int)arg(ctx, 2);
    const uint32_t out = arg(ctx, 1), tmo = arg(ctx, 3);
    std::unique_lock<std::mutex> lk(g_m);
    auto pega = [&] {
        int n = 0;
        auto it = g_epolls.find(eid);
        if (it == g_epolls.end()) return 0;
        for (auto &[id, e] : it->second) {
            const uint32_t r = prontidao(id) & (e.events | EP_ERR | EP_HUP);
            if (!r) continue;
            if (n < maxev && out) {
                const uint32_t p = out + 32u * (uint32_t)n;
                std::memset(ptr<void>(p), 0, 32);
                wr32(p, r);
                std::memcpy(ptr<void>(p + 24), &e.data, 8);
            }
            n++;
        }
        return std::min(n, maxev);
    };
    int n = pega();
    if (n == 0 && tmo != 0) {
        espera(lk, tmo == 0xFFFFFFFFu ? 0xFFFFFFFFu : tmo, [&] { return pega() > 0; });
        n = pega();
    }
    ret(ctx, (uint32_t)n);
}

// ---------------------------------------------------------------- para o Matching2 (hle_np.cpp)
uint16_t net_udp_port() { udp_up(); return g_udp_port; }
void net_send_ctrl(uint32_t ip, uint16_t port, const std::vector<uint8_t> &p) {
    std::lock_guard<std::mutex> lk(g_m);
    udp_send_raw(ip, port, p);
}
// Endereço público (IP:porta UDP vistos de fora) por STUN; espera até ~1,5 s por servidor. Fica em cache.
bool net_stun(uint32_t &ip, uint16_t &port) {
    if (!udp_up()) return false;
    static const char *servidores[][2] = {{"stun.l.google.com", "19302"}, {"stun.cloudflare.com", "3478"},
                                          {"stun1.l.google.com", "19302"}};
    for (auto &sv : servidores) {
        {
            std::lock_guard<std::mutex> lk(g_m);
            if (g_stun_ok) break;
        }
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(sv[0], sv[1], &hints, &res) != 0 || !res) continue;
        const sockaddr_in dst = *reinterpret_cast<sockaddr_in *>(res->ai_addr);
        freeaddrinfo(res);
        std::unique_lock<std::mutex> lk(g_m);
        for (int tent = 0; tent < 3 && !g_stun_ok; tent++) {
            std::vector<uint8_t> req = {0x00, 0x01, 0x00, 0x00};
            put32(req, STUN_COOKIE);
            for (int i = 0; i < 12; i++) g_stun_tx[i] = (uint8_t)(std::rand() & 0xFF), req.push_back(g_stun_tx[i]);
            sendto(g_udp, reinterpret_cast<const char *>(req.data()), (int)req.size(), 0,
                   reinterpret_cast<const sockaddr *>(&dst), sizeof dst);
            g_cv.wait_for(lk, std::chrono::milliseconds(500), [] { return g_stun_ok; });
        }
    }
    std::lock_guard<std::mutex> lk(g_m);
    if (!g_stun_ok) return false;
    ip = g_pub_ip, port = g_pub_port;
    return true;
}

// de dentro do net_ctrl_handler: a thread de rede já está com g_m
void net_send_ctrl_locked(uint32_t ip, uint16_t port, const std::vector<uint8_t> &p) { udp_send_raw(ip, port, p); }

void net_learn_peer(uint32_t ip, uint16_t port) {
    std::lock_guard<std::mutex> lk(g_m);
    g_peer_port[ip] = port;
}
// servidor de partidas (hle_np.cpp): para onde vai o repasse
void net_set_servidor(uint32_t ip, uint16_t port) {
    udp_up();
    std::lock_guard<std::mutex> lk(g_m);
    g_srv_ip = ip, g_srv_port = port;
}
// par que veio do servidor: até haver caminho direto, os pacotes para ele vão também pelo servidor
void net_marca_remoto(uint32_t ip, uint16_t port) {
    std::lock_guard<std::mutex> lk(g_m);
    g_remotos.insert(chave_par(ip, port));
    g_peer_port[ip] = port;
}
void net_marca_remoto_locked(uint32_t ip, uint16_t port) {
    g_remotos.insert(chave_par(ip, port));
    g_peer_port[ip] = port;
}

} // namespace vt

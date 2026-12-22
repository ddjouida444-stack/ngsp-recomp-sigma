// PSN e rede do Vita (HLE), etapa 1: identidade e estado "online" para os menus de PlayStation Network abrirem.
// O SFxT pergunta sceNpGetServiceState ao entrar em Rede > PlayStation Network; sem estado "online" (3) ele mostra
// "Não foi possível conectar à PlayStation Network". O NpId vem do online_id= do vitart_options.ini.
//
// Módulos que o jogo importa (levantados com VITART_LISTA_AUSENTES=1): SceNet (sockets BSD + epoll), SceNetCtl,
// SceNpManager, SceNpBasic, SceNpCommon, SceNpMatching2 (inclusive a sinalização P2P: não há SceNpSignaling),
// SceNpScore, SceNpTus, SceNpUtility (lookup), SceSsl, SceHttp. As etapas seguintes (salas, P2P) entram aqui também.
// Toda chamada vai ao log com "vitart: np:" (VITART_LOG_NP=0 silencia).
#include "vitart.h"
#include "gxm_overlay.h"
#include "trophy_banner.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <functional>
#include <initializer_list>
#include <map>
#include <mutex>
#include <cstdio>
#include <cctype>
#include <chrono>
#include <thread>
#include <tuple>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace vt {

constexpr uint32_t SCE_OK = 0;

namespace {

bool log_np() {
    static const bool on = [] {
        const char *e = getenv("VITART_LOG_NP");
        return !(e && *e == '0');
    }();
    return on;
}
#define NPLOG(...) do { if (log_np()) logf("vitart: np: " __VA_ARGS__); } while (0)

// Online ID (3..16 caracteres: letras, dígitos, '-' e '_'). online_id= no ini; padrão SFxT_Jogador.
std::string online_id() {
    static const std::string id = [] {
        const char *ev = getenv("VITART_ONLINE_ID"); // testes com duas instâncias
        std::string s = ev && *ev ? std::string(ev) : ini_str("online_id", "SFxT_Jogador"), out;
        for (char c : s)
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
                out += c;
        if (out.size() > 16) out.resize(16);
        if (out.size() < 3) out = "SFxT_Jogador";
        return out;
    }();
    return id;
}

// IP local da interface de saída (UDP "conectado" a um endereço público: nenhum pacote sai).
std::string ip_local() {
    static const std::string ip = [] {
#ifdef _WIN32
        static WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
        std::string r = "192.168.0.2";
        const auto s = socket(AF_INET, SOCK_DGRAM, 0);
        if (s < 0) return r;
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(53);
        inet_pton(AF_INET, "8.8.8.8", &a.sin_addr);
        if (connect(s, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0) {
            sockaddr_in me{};
            socklen_t n = sizeof me;
            if (getsockname(s, reinterpret_cast<sockaddr *>(&me), &n) == 0) {
                char b[INET_ADDRSTRLEN] = {};
                if (inet_ntop(AF_INET, &me.sin_addr, b, sizeof b)) r = b;
            }
        }
#ifdef _WIN32
        closesocket(s);
#else
        close(s);
#endif
        return r;
    }();
    return ip;
}

// Fila de callbacks do jogo (Matching2 etc.): nunca chamados dentro da própria API; o jogo os recebe quando chama
// sceNpCheckCallback (todo quadro, na thread dele).
struct Evento {
    uint32_t cb = 0;
    uint32_t a[8] = {};
    int n = 0;
    int idx_dados = -1;                            // argumento que recebe o ponteiro da resposta
    std::function<uint32_t(uint32_t area)> monta;  // escreve a resposta na área e devolve o ponteiro
};
// área do guest para as respostas: válida só durante o callback (o próximo despacho reaproveita)
constexpr uint32_t AREA_TAM = 256 * 1024;
uint32_t area_resposta() {
    static const uint32_t a = galloc(Pool::user, AREA_TAM, 64, "respostas do Matching2");
    return a;
}
std::mutex g_ev_m;
std::deque<Evento> g_eventos;
void enfileira(uint32_t cb, std::initializer_list<uint32_t> args) {
    if (!cb) return;
    Evento e;
    e.cb = cb;
    for (uint32_t x : args) if (e.n < 8) e.a[e.n++] = x;
    std::lock_guard<std::mutex> lk(g_ev_m);
    g_eventos.push_back(e);
}
void despacha(arc_ctx *ctx) {
    for (;;) {
        Evento e;
        {
            std::lock_guard<std::mutex> lk(g_ev_m);
            if (g_eventos.empty()) return;
            e = g_eventos.front();
            g_eventos.pop_front();
        }
        if (e.monta && e.idx_dados >= 0 && e.idx_dados < 8) {
            const uint32_t area = area_resposta();
            std::memset(ptr<void>(area), 0, AREA_TAM);
            e.a[e.idx_dados] = e.monta(area);
        }
        const uint32_t *a = e.a;
        switch (e.n) {
        case 5: call_guest(ctx, e.cb, {a[0], a[1], a[2], a[3], a[4]}); break;
        case 6: call_guest(ctx, e.cb, {a[0], a[1], a[2], a[3], a[4], a[5]}); break;
        case 7: call_guest(ctx, e.cb, {a[0], a[1], a[2], a[3], a[4], a[5], a[6]}); break;
        case 8: call_guest(ctx, e.cb, {a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]}); break;
        default: call_guest(ctx, e.cb, {a[0], a[1], a[2], a[3]}); break;
        }
    }
}

// SceNpId: SceNpOnlineId handle {char data[16]; char term; char dummy[3]} + opt[8] + reserved[8] = 36 bytes.
void escreve_npid(uint32_t p) {
    if (!p) return;
    std::memset(ptr<void>(p), 0, 36);
    const std::string id = online_id();
    std::memcpy(ptr<char>(p), id.data(), id.size());
}

} // namespace

// ---------------------------------------------------------------- SceNpManager
// (int *state) — SCE_NP_SERVICE_STATE: 0 desconhecido, 1 desconectado, 2 conectado, 3 online
VT_HLE(sceNpGetServiceState) {
    if (arg(ctx, 0)) wr32(arg(ctx, 0), 3);
    static std::atomic<bool> uma{false}; // o jogo pergunta a cada quadro: registra só a primeira
    if (!uma.exchange(true)) NPLOG("sceNpGetServiceState -> online (id %s)", online_id().c_str());
    ret(ctx, SCE_OK);
}
void np_bomba(); // protocolo das salas (abaixo): reenvios, prazos, respostas que chegaram
VT_HLE(sceNpCheckCallback) {
    np_bomba();
    void vigia_conexoes();
    if (log_np()) vigia_conexoes();
    despacha(ctx);
    ret(ctx, SCE_OK);
}
VT_HLE(sceNpManagerGetNpId) {
    escreve_npid(arg(ctx, 0));
    NPLOG("sceNpManagerGetNpId -> %s", online_id().c_str());
    ret(ctx, SCE_OK);
}
// (SceNpCountryCode *cc {char data[2]; char term; char pad}, int *language)
VT_HLE(sceNpManagerGetAccountRegion) {
    if (const uint32_t cc = arg(ctx, 0)) {
        std::memset(ptr<void>(cc), 0, 4);
        std::memcpy(ptr<char>(cc), "br", 2);
    }
    if (arg(ctx, 1)) wr32(arg(ctx, 1), 1); // inglês (EUA): idioma da conta
    NPLOG("sceNpManagerGetAccountRegion -> br");
    ret(ctx, SCE_OK);
}
// (int *isRestricted): 0 = sem restrição de chat (senão: "O chat foi desativado ... controle dos pais")
VT_HLE(sceNpManagerGetChatRestrictionFlag) {
    if (arg(ctx, 0)) wr32(arg(ctx, 0), 0);
    ret(ctx, SCE_OK);
}
// (int *isRestricted, int *age): sem controle dos pais (senão: "Os serviços online foram desativados ...")
VT_HLE(sceNpManagerGetContentRatingFlag) {
    if (arg(ctx, 0)) wr32(arg(ctx, 0), 0);
    if (arg(ctx, 1)) wr32(arg(ctx, 1), 18);
    ret(ctx, SCE_OK);
}

// ---------------------------------------------------------------- SceNpCommon
// (const SceNpId *a, const SceNpId *b) -> 0 se iguais (compara o online ID)
// objetos de conexão vistos em 0x816a9400 (diagnóstico: estado deles no LeaveRoom)
static uint32_t g_diag_conn[10];
static int g_diag_n = 0;
void loga_conexoes() {
    for (int i = 0; i < g_diag_n; i++) {
        const uint32_t o = g_diag_conn[i], c8 = rd32(o + 8), cc = rd32(o + 0xc);
        logf("vitart: np:   conexão %08x: estado %u flags1004 %08x flags1008 %08x addr %08x porta %u | canal8 sock %d "
             "[+8] %08x | canalC sock %d [+8] %08x",
             o, rd32(o + 0x1000), rd32(o + 0x1004), rd32(o + 0x1008), rd32(o + 0x1010), *ptr<uint16_t>(o + 0x1060),
             c8 ? (int)rd32(c8 + 4) : -9, c8 ? rd32(c8 + 8) : 0, cc ? (int)rd32(cc + 4) : -9, cc ? rd32(cc + 8) : 0);
    }
}
// linha do tempo: registra cada mudança de estado/flags/endereço/sockets dos objetos de conexão (a cada ciclo)
void vigia_conexoes() {
    static uint32_t antes[10][6];
    static uint64_t ciclo = 0;
    ciclo++;
    for (int i = 0; i < g_diag_n; i++) {
        const uint32_t o = g_diag_conn[i], c8 = rd32(o + 8), cc = rd32(o + 0xc);
        const uint32_t v[6] = {rd32(o + 0x1000), rd32(o + 0x1004), rd32(o + 0x1008), rd32(o + 0x1010),
                               c8 ? rd32(c8 + 4) : 0xEEEEEEEEu, cc ? rd32(cc + 4) : 0xEEEEEEEEu};
        if (std::memcmp(v, antes[i], sizeof v) == 0) continue;
        std::memcpy(antes[i], v, sizeof v);
        logf("vitart: np:   [ciclo %llu] conexão %u (%08x): estado %u flags1004 %08x flags1008 %08x addr %08x porta %u "
             "sock8 %d sockC %d", (unsigned long long)ciclo, i, o, v[0], v[1], v[2], v[3], *ptr<uint16_t>(o + 0x1060),
             (int)v[4], (int)v[5]);
    }
}
VT_HLE(sceNpCmpNpId) {
    const uint32_t a = arg(ctx, 0), b = arg(ctx, 1);
    if (log_np()) {
        static int n = 0;
        if (n++ < 40)
            NPLOG("sceNpCmpNpId('%.16s', '%.16s') lr=%08x", a ? ptr<char>(a) : "", b ? ptr<char>(b) : "", ctx->r[14]);
        // 0x816a9400 percorre os objetos de conexão (NpId em +0x1038): vtable e métodos +0x14 (pronto?), +0x34, +0x60
        static int m = 0;
        if (ctx->r[14] == 0x816a947du && b && g_diag_n < 10) {
            bool novo = true;
            for (int i = 0; i < g_diag_n; i++) novo &= g_diag_conn[i] != b - 0x1038;
            if (novo) g_diag_conn[g_diag_n++] = b - 0x1038;
        }
        if (ctx->r[14] == 0x816a947du && b && m++ < 2) {
            const uint32_t obj = b - 0x1038, vt = rd32(obj);
            NPLOG("  objeto de conexão %08x vtable %08x: +0x14 %08x +0x34 %08x +0x60 %08x", obj, vt, rd32(vt + 0x14),
                  rd32(vt + 0x34), rd32(vt + 0x60));
            for (uint32_t k : {8u, 0xcu}) { // canais (sockets) do objeto: +0x20, +0x2c (conectar?), +0x40 (conectado?)
                const uint32_t ch = rd32(obj + k), cv = ch ? rd32(ch) : 0;
                NPLOG("    canal +%x = %08x vtable %08x (socket %d): +0x20 %08x +0x2c %08x +0x40 %08x", k, ch, cv,
                      ch ? (int)rd32(ch + 4) : -1, cv ? rd32(cv + 0x20) : 0, cv ? rd32(cv + 0x2c) : 0, cv ? rd32(cv + 0x40) : 0);
            }
        }
    }
    ret(ctx, a && b && std::strncmp(ptr<char>(a), ptr<char>(b), 16) == 0 ? 0 : 0x80550605u); // ..._NOT_MATCH
}
VT_HLE(sceNpCmpOnlineId) {
    const uint32_t a = arg(ctx, 0), b = arg(ctx, 1);
    ret(ctx, a && b && std::strncmp(ptr<char>(a), ptr<char>(b), 16) == 0 ? 0 : 0x80550605u);
}
// (const SceNpId *) -> tipo de plataforma: 2 = PS Vita
VT_HLE(sceNpGetPlatformType) { ret(ctx, 2); }

// ---------------------------------------------------------------- SceNpBasic (amigos, presença): lista vazia
VT_HLE(sceNpBasicInit) { NPLOG("sceNpBasicInit"); ret(ctx, SCE_OK); }
VT_HLE(sceNpBasicTerm) { ret(ctx, SCE_OK); }
// SceNpBasicEventHandlers {u32 sdkVersion; 6 handlers (listas de amigos, status, bloqueio, presença, mensagem de dados
// do jogo em +0x14, contexto)}; (handlers*, userdata, opt). O SFxT manda a "batida na porta" do lobby por mensagem de
// dados (sceNpBasicSendInGameDataMessage) e o anfitrião responde pelo mesmo caminho.
namespace {
uint32_t g_basic_igdm_cb = 0, g_basic_arg = 0;
}
VT_HLE(sceNpBasicRegisterHandler) {
    if (const uint32_t h = arg(ctx, 0)) g_basic_igdm_cb = rd32(h + 0x14);
    g_basic_arg = arg(ctx, 1);
    NPLOG("sceNpBasicRegisterHandler (mensagem de dados -> %08x)", g_basic_igdm_cb);
    ret(ctx, SCE_OK);
}
VT_HLE(sceNpBasicUnregisterHandler) { ret(ctx, SCE_OK); }
VT_HLE(sceNpBasicCheckCallback) { ret(ctx, SCE_OK); }
VT_HLE(sceNpBasicGetFriendListEntryCount) {
    if (arg(ctx, 0)) wr32(arg(ctx, 0), 0);
    ret(ctx, SCE_OK);
}
VT_HLE(sceNpBasicGetBlockListEntryCount) {
    if (arg(ctx, 0)) wr32(arg(ctx, 0), 0);
    ret(ctx, SCE_OK);
}
// (start, SceNpId *entries, max, SceSize *retrieved?): nenhum
VT_HLE(sceNpBasicGetFriendListEntries) {
    if (arg(ctx, 3)) wr32(arg(ctx, 3), 0);
    ret(ctx, SCE_OK);
}
VT_HLE(sceNpBasicGetBlockListEntries) {
    if (arg(ctx, 3)) wr32(arg(ctx, 3), 0);
    ret(ctx, SCE_OK);
}
VT_HLE(sceNpBasicSetInGamePresence) { ret(ctx, SCE_OK); }
VT_HLE(sceNpBasicRecordPlaySessionLog) { ret(ctx, SCE_OK); }

// ---------------------------------------------------------------- SceNetCtl
VT_HLE(sceNetCtlInit) { NPLOG("sceNetCtlInit (IP local %s)", ip_local().c_str()); ret(ctx, SCE_OK); }
VT_HLE(sceNetCtlTerm) { ret(ctx, SCE_OK); }
// (int *state): 0 = Ad Hoc desconectado (o modo Ad Hoc local não é emulado)
VT_HLE(sceNetCtlAdhocGetState) {
    if (arg(ctx, 0)) wr32(arg(ctx, 0), 0);
    ret(ctx, SCE_OK);
}
VT_HLE(sceNetCtlAdhocDisconnect) { ret(ctx, SCE_OK); }
// (int code, SceNetCtlInfo *info): a união tem até 256 bytes. Códigos registrados no log para conferir.
VT_HLE(sceNetCtlInetGetInfo) {
    const int code = (int)arg(ctx, 0);
    const uint32_t info = arg(ctx, 1);
    if (info) {
        std::memset(ptr<void>(info), 0, 256);
        switch (code) {
        case 3: { // ETHER_ADDR: MAC local (fixo, administrado localmente)
            const uint8_t mac[6] = {0x02, 0x53, 0x46, 0x58, 0x54, 0x01};
            std::memcpy(ptr<void>(info), mac, 6);
            break;
        }
        case 4: wr32(info, 1500); break; // MTU
        case 5: wr32(info, 1); break;    // LINK: conectado
        case 15: {                       // IP_ADDRESS (texto)
            const std::string ip = ip_local();
            std::memcpy(ptr<char>(info), ip.data(), ip.size());
            break;
        }
        case 16: std::strcpy(ptr<char>(info), "255.255.255.0"); break; // NETMASK
        case 17: {                       // DEFAULT_ROUTE: x.y.z.1 da rede local (o SFxT mede o ping até ele)
            std::string gw = ip_local();
            const size_t k = gw.rfind('.');
            gw = k == std::string::npos ? "192.168.0.1" : gw.substr(0, k) + ".1";
            std::memcpy(ptr<char>(info), gw.data(), gw.size());
            break;
        }
        case 18: std::strcpy(ptr<char>(info), "8.8.8.8"); break; // PRIMARY_DNS
        case 19: std::strcpy(ptr<char>(info), "1.1.1.1"); break; // SECONDARY_DNS
        default: break;
        }
    }
    NPLOG("sceNetCtlInetGetInfo(code %d)", code);
    ret(ctx, SCE_OK);
}
// (SceNetCtlNatInfo *): {size, stunStatus, natType, mappedAddr}; NAT tipo 2 (o mais comum, permite P2P)
VT_HLE(sceNetCtlGetNatInfo) {
    if (const uint32_t p = arg(ctx, 0)) {
        wr32(p + 4, 1); // stun: ok
        wr32(p + 8, 2); // NAT tipo 2
        wr32(p + 12, 0);
    }
    NPLOG("sceNetCtlGetNatInfo -> NAT 2");
    ret(ctx, SCE_OK);
}

// ---------------------------------------------------------------- SceSsl / SceHttp: só inicialização
VT_HLE(sceSslInit) { ret(ctx, SCE_OK); }
VT_HLE(sceSslTerm) { ret(ctx, SCE_OK); }
VT_HLE(sceHttpInit) { ret(ctx, SCE_OK); }
VT_HLE(sceHttpTerm) { ret(ctx, SCE_OK); }


// ---------------------------------------------------------------- SceNpMatching2: contexto
// Eventos de contexto (iguais aos do PS3): Start 0x6F02, Stop 0x6F03; causa "ação do contexto" = 2.
namespace {
constexpr uint32_t M2_CTX_START = 0x6F02, M2_CTX_STOP = 0x6F03, M2_CAUSA_ACAO = 2;
std::mutex g_m2_m;
uint32_t g_m2_ctx_cb = 0, g_m2_ctx_arg = 0;
struct M2Ctx { uint32_t room_cb = 0, room_arg = 0, sig_cb = 0, sig_arg = 0; bool iniciado = false; };
std::map<uint32_t, M2Ctx> g_m2_ctx;
uint32_t g_m2_prox_ctx = 1;
} // namespace

VT_HLE(sceNpMatching2Init) { NPLOG("sceNpMatching2Init"); ret(ctx, SCE_OK); }
VT_HLE(sceNpMatching2Term) { ret(ctx, SCE_OK); }
// (const SceNpId *npId, const SceNpCommunicationId *commId, const SceNpCommunicationPassphrase *pass, u16 *ctxId)
VT_HLE(sceNpMatching2CreateContext) {
    uint32_t id;
    {
        std::lock_guard<std::mutex> lk(g_m2_m);
        id = g_m2_prox_ctx++;
        g_m2_ctx[id];
    }
    if (const uint32_t out = arg(ctx, 3)) *ptr<uint16_t>(out) = (uint16_t)id;
    NPLOG("sceNpMatching2CreateContext -> %u", id);
    ret(ctx, SCE_OK);
}
VT_HLE(sceNpMatching2DestroyContext) {
    std::lock_guard<std::mutex> lk(g_m2_m);
    g_m2_ctx.erase(arg(ctx, 0) & 0xFFFF);
    ret(ctx, SCE_OK);
}
// (SceNpMatching2ContextCallback cb, void *arg): um para todos os contextos
VT_HLE(sceNpMatching2RegisterContextCallback) {
    std::lock_guard<std::mutex> lk(g_m2_m);
    g_m2_ctx_cb = arg(ctx, 0), g_m2_ctx_arg = arg(ctx, 1);
    ret(ctx, SCE_OK);
}
// (ctxId, SceNpMatching2RoomEventCallback cb, void *arg)
VT_HLE(sceNpMatching2RegisterRoomEventCallback) {
    std::lock_guard<std::mutex> lk(g_m2_m);
    M2Ctx &c = g_m2_ctx[arg(ctx, 0) & 0xFFFF];
    c.room_cb = arg(ctx, 1), c.room_arg = arg(ctx, 2);
    ret(ctx, SCE_OK);
}
// (ctxId, SceNpMatching2SignalingCallback cb, void *arg)
VT_HLE(sceNpMatching2RegisterSignalingCallback) {
    std::lock_guard<std::mutex> lk(g_m2_m);
    M2Ctx &c = g_m2_ctx[arg(ctx, 0) & 0xFFFF];
    c.sig_cb = arg(ctx, 1), c.sig_arg = arg(ctx, 2);
    ret(ctx, SCE_OK);
}
// (ctxId, u64 timeout em r2:r3): o "servidor" responde na hora -> evento Start (pelo sceNpCheckCallback)
VT_HLE(sceNpMatching2ContextStart) {
    const uint32_t id = arg(ctx, 0) & 0xFFFF;
    uint32_t cb, cbarg;
    {
        std::lock_guard<std::mutex> lk(g_m2_m);
        g_m2_ctx[id].iniciado = true;
        cb = g_m2_ctx_cb, cbarg = g_m2_ctx_arg;
    }
    // ContextCallback(ctxId, event, eventCause, errorCode, arg)
    enfileira(cb, {id, M2_CTX_START, M2_CAUSA_ACAO, 0, cbarg});
    NPLOG("sceNpMatching2ContextStart(%u) -> evento Start", id);
    ret(ctx, SCE_OK);
}
VT_HLE(sceNpMatching2ContextStop) {
    const uint32_t id = arg(ctx, 0) & 0xFFFF;
    uint32_t cb, cbarg;
    {
        std::lock_guard<std::mutex> lk(g_m2_m);
        g_m2_ctx[id].iniciado = false;
        cb = g_m2_ctx_cb, cbarg = g_m2_ctx_arg;
    }
    enfileira(cb, {id, M2_CTX_STOP, M2_CAUSA_ACAO, 0, cbarg});
    NPLOG("sceNpMatching2ContextStop(%u)", id);
    ret(ctx, SCE_OK);
}

// (ctxId, {u16 serverId; u8 status; u8 pad} *out): um servidor virtual (1), status 1 = disponível. O SFxT confere o
// status (0x816df3a8: ldrb [sp,#2]; cmp #1) e encerra o contexto se não for 1.
VT_HLE(sceNpMatching2GetServerLocal) {
    if (const uint32_t out = arg(ctx, 1)) {
        *ptr<uint16_t>(out) = 1;
        *ptr<uint8_t>(out + 2) = 1;
        *ptr<uint8_t>(out + 3) = 0;
    }
    NPLOG("sceNpMatching2GetServerLocal(%u) -> servidor 1", arg(ctx, 0) & 0xFFFF);
    ret(ctx, SCE_OK);
}

// ---------------------------------------------------------------- SceNpMatching2: pedidos assíncronos
// Todo pedido: (ctxId, const req *, const SceNpMatching2RequestOptParam *opt, u32 *reqId). opt = {cbFunc, cbFuncArg,
// timeout, u16 appReqId}. O callback (conferido no SFxT, 0x816df692): (ctxId, reqId, event, errorCode) em r0-r3 e
// (const void *data, void *arg) na pilha.
namespace {
std::atomic<uint32_t> g_m2_req{1};
constexpr uint32_t M2_EV_WORLD_LIST = 0x0002;
// devolve o reqId e enfileira o callback; monta escreve a resposta
uint32_t m2_pedido(arc_ctx *ctx, uint32_t evento, std::function<uint32_t(uint32_t)> monta, int erro = 0) {
    const uint32_t ctxid = arg(ctx, 0) & 0xFFFF, opt = arg(ctx, 2), out = arg(ctx, 3);
    const uint32_t req = g_m2_req++;
    if (out) wr32(out, req);
    if (opt) {
        Evento e;
        e.cb = rd32(opt);
        const uint32_t cbarg = rd32(opt + 4);
        const uint32_t v[6] = {ctxid, req, evento, (uint32_t)erro, 0, cbarg};
        for (uint32_t x : v) e.a[e.n++] = x;
        e.idx_dados = 4;
        e.monta = std::move(monta);
        std::lock_guard<std::mutex> lk(g_ev_m);
        g_eventos.push_back(std::move(e));
    }
    return req;
}
} // namespace

// Um mundo (id 1). SceNpMatching2World = 64 bytes: worldId, numOfLobby, maxNumOfTotalLobbyMember,
// curNumOfTotalLobbyMember, curNumOfRoom, curNumOfTotalRoomMember, ... Resposta: {World *world; u32 worldNum}.
VT_HLE(sceNpMatching2GetWorldInfoList) {
    const uint32_t req = m2_pedido(ctx, M2_EV_WORLD_LIST, [](uint32_t area) {
        const uint32_t mundo = area + 64;
        wr32(mundo + 0, 1);     // worldId
        wr32(mundo + 16, 1);    // curNumOfRoom
        wr32(area + 0, mundo);  // world
        wr32(area + 4, 1);      // worldNum
        return area;
    });
    NPLOG("sceNpMatching2GetWorldInfoList(ctx %u) -> pedido %u (1 mundo)", arg(ctx, 0) & 0xFFFF, req);
    ret(ctx, SCE_OK);
}
VT_HLE(sceNpMatching2AbortRequest) { ret(ctx, SCE_OK); }

// ---------------------------------------------------------------- salas
// Layouts conferidos no SFxT (callbacks 0x816d92b6 CreateJoinRoom, 0x816d938a JoinRoom, 0x816dea10 eventos de sala):
//   RoomDataInternal: +0 u16 serverId, +4 worldId, +0x10 u64 roomId, +0x20 maxSlot, +0x30 members*, +0x34 membersNum,
//                     +0x38 me*, +0x3c owner*
//   RoomMemberDataInternal: +0 next*, +4 SceNpId (36 B), +0x30 u16 memberId
//   CreateJoinRoom/JoinRoom: resposta {RoomDataInternal *}; evento de sala: data = {RoomMemberDataInternal *}
namespace {
constexpr uint32_t M2_EV_CREATE_JOIN = 0x0101, M2_EV_JOIN = 0x0102, M2_EV_LEAVE = 0x0103;
struct Membro { std::string id; uint16_t member = 0; };
struct Sala {
    uint32_t ctx = 0;
    uint64_t room = 0;
    // atributos que o anfitrião passou no CreateJoinRoom/SetRoomDataExternal (repassados ao convidado como a PSN faria):
    // inteiros pesquisáveis {id, valor} e binários externos {id, bytes}
    std::vector<std::pair<uint16_t, uint32_t>> ints;
    std::vector<std::pair<uint16_t, std::vector<uint8_t>>> bins;
    uint32_t max_slot = 2;
    uint16_t eu = 0, dono = 0;
    std::vector<Membro> membros;
};
std::mutex g_sala_m;
Sala g_sala;
uint64_t g_prox_sala = 0;

uint32_t escreve_membro(uint32_t p, const Membro &m, uint32_t prox) {
    wr32(p + 0, prox);
    std::memset(ptr<void>(p + 4), 0, 36);
    std::memcpy(ptr<char>(p + 4), m.id.data(), std::min<size_t>(m.id.size(), 16));
    *ptr<uint16_t>(p + 0x30) = m.member;
    return p;
}
// escreve a sala na área; devolve o ponteiro da RoomDataInternal
uint32_t escreve_sala(uint32_t area, const Sala &s) {
    const uint32_t rdi = area + 64, mem0 = area + 256;
    constexpr uint32_t TAM_MEMBRO = 0x40;
    *ptr<uint16_t>(rdi + 0) = 1;
    wr32(rdi + 4, 1);
    std::memcpy(ptr<void>(rdi + 0x10), &s.room, 8);
    wr32(rdi + 0x20, s.max_slot);
    uint32_t eu = 0, dono = 0;
    for (size_t i = 0; i < s.membros.size(); i++) {
        const uint32_t p = mem0 + (uint32_t)i * TAM_MEMBRO;
        escreve_membro(p, s.membros[i], i + 1 < s.membros.size() ? p + TAM_MEMBRO : 0);
        if (s.membros[i].member == s.eu) eu = p;
        if (s.membros[i].member == s.dono) dono = p;
    }
    wr32(rdi + 0x30, s.membros.empty() ? 0 : mem0);
    wr32(rdi + 0x34, (uint32_t)s.membros.size());
    wr32(rdi + 0x38, eu);
    wr32(rdi + 0x3c, dono);
    wr32(area, rdi); // resposta: {RoomDataInternal *}
    return area;
}
} // namespace

// IntAttr = {u16 id; u16 pad; u32 num} (8 B); BinAttr = {u16 id; u16 pad; u8 *ptr; u32 size} (12 B)
void le_ints(uint32_t arr, uint32_t n, std::vector<std::pair<uint16_t, uint32_t>> &out) {
    out.clear();
    if (!arr) return;
    for (uint32_t i = 0; i < n && i < 16; i++) out.push_back({*ptr<uint16_t>(arr + 8 * i), rd32(arr + 8 * i + 4)});
}
void le_bins(uint32_t arr, uint32_t n, std::vector<std::pair<uint16_t, std::vector<uint8_t>>> &out) {
    out.clear();
    if (!arr) return;
    for (uint32_t i = 0; i < n && i < 8; i++) {
        const uint32_t e = arr + 12 * i, d = rd32(e + 4), sz = std::min<uint32_t>(rd32(e + 8), 256);
        std::vector<uint8_t> v;
        if (d && sz) v.assign(ptr<uint8_t>(d), ptr<uint8_t>(d) + sz);
        out.push_back({*ptr<uint16_t>(e), std::move(v)});
    }
}
// (ctxId, const SceNpMatching2CreateJoinRoomRequest *req, opt, u32 *reqId): req +0x10 maxSlot, +0x20/+0x24 inteiros
// pesquisáveis, +0x30/+0x34 binários externos (layout do PS3)
VT_HLE(sceNpMatching2CreateJoinRoom) {
    Sala s;
    {
        std::lock_guard<std::mutex> lk(g_sala_m);
        void inicia_salas();
        inicia_salas();
        s.room = g_prox_sala++;
        const uint32_t req = arg(ctx, 1);
        if (req) le_ints(rd32(req + 0x20), rd32(req + 0x24), s.ints), le_bins(rd32(req + 0x30), rd32(req + 0x34), s.bins);
        const uint32_t ms = req ? rd32(req + 0x10) : 0;
        s.max_slot = ms >= 2 && ms <= 8 ? ms : 2;
        s.eu = s.dono = 1;
        s.membros = {{online_id(), 1}};
        s.ctx = arg(ctx, 0) & 0xFFFF;
        g_sala = s;
    }
    void mostra_codigo();
    mostra_codigo();
    for (auto &x : s.ints) NPLOG("  atributo int %04x = %u", x.first, x.second);
    for (auto &x : s.bins) {
        char hx[3 * 32 + 1] = {};
        for (size_t i = 0; i < x.second.size() && i < 32; i++) std::snprintf(hx + 3 * i, 4, "%02x ", x.second[i]);
        NPLOG("  atributo bin %04x (%u bytes): %s", x.first, (unsigned)x.second.size(), hx);
    }
    const uint32_t r = m2_pedido(ctx, M2_EV_CREATE_JOIN, [s](uint32_t area) { return escreve_sala(area, s); });
    NPLOG("sceNpMatching2CreateJoinRoom -> sala %016llx (anfitrião, %u vagas, %u atributos int, %u bin), pedido %u",
          (unsigned long long)s.room, s.max_slot, (unsigned)s.ints.size(), (unsigned)s.bins.size(), r);
    ret(ctx, SCE_OK);
}
// (ctxId, const {u64 roomId; ...} *req, opt, u32 *reqId)
// Cadeia de chamadas do guest: varre a pilha atrás de endereços de retorno Thumb do eboot (texto 0x81000000..0x81d00450)
// e só aceita os que vêm logo depois de um BL/BLX de verdade (BL 32 bits: hw1 = 11110xxx..., hw2 = 11x1...;
// BLX reg 16 bits: 0100 0111 1xxx x000).
void loga_cadeia(arc_ctx *ctx, const char *onde) {
    auto eh_retorno = [](uint32_t v) {
        if (!(v & 1) || v < 0x81000005u || v >= 0x81d00450u) return false;
        const uint32_t a = v & ~1u;
        const uint16_t h1 = *ptr<uint16_t>(a - 4), h2 = *ptr<uint16_t>(a - 2);
        const bool bl32 = (h1 & 0xF800) == 0xF000 && (h2 & 0xD000) == 0xD000;
        const bool blx16 = (h2 & 0xFF87) == 0x4780;
        return bl32 || blx16;
    };
    std::string cad;
    char b[16];
    std::snprintf(b, sizeof b, "lr=%08x", ctx->r[14]);
    cad += b;
    const uint32_t sp = ctx->r[13];
    int k = 0;
    for (uint32_t o = 0; o < 0x1000 && k < 24; o += 4) {
        const uint32_t v = rd32(sp + o);
        if (eh_retorno(v)) std::snprintf(b, sizeof b, " %08x@%x", v, o), cad += b, k++;
    }
    logf("vitart: np: cadeia de %s: %s", onde, cad.c_str());
}
VT_HLE(sceNpMatching2LeaveRoom) {
    loga_cadeia(ctx, "LeaveRoom");
    void loga_conexoes();
    loga_conexoes();
    void sai_da_sala();
    sai_da_sala();
    m2_pedido(ctx, M2_EV_LEAVE, [](uint32_t area) { return area; });
    NPLOG("sceNpMatching2LeaveRoom");
    ret(ctx, SCE_OK);
}

// ---------------------------------------------------------------- NpTus / NpScore / NpLookup (servidores de título)
// Sem servidor: cada pedido termina na hora e "sem dados" (PollAsync devolve 0 = terminado, resultado 0).
namespace {
std::atomic<uint32_t> g_titulo_ctx{1}, g_pedido{1};
} // namespace
#define NP_TITLE_CTX(nome) VT_HLE(nome) { ret(ctx, g_titulo_ctx++); }
#define NP_REQ(nome) VT_HLE(nome) { ret(ctx, g_pedido++); }
#define NP_OK(nome) VT_HLE(nome) { ret(ctx, SCE_OK); }
// PollAsync(reqId, int *result): 0 = terminou
#define NP_POLL(nome) VT_HLE(nome) { if (arg(ctx, 1)) wr32(arg(ctx, 1), 0); ret(ctx, 0); }

NP_OK(sceNpTusInit) NP_OK(sceNpTusTerm) NP_TITLE_CTX(sceNpTusCreateTitleCtx) NP_OK(sceNpTusDeleteTitleCtx)
NP_REQ(sceNpTusCreateRequest) NP_OK(sceNpTusDeleteRequest) NP_OK(sceNpTusAbortRequest) NP_POLL(sceNpTusPollAsync)
NP_OK(sceNpTusGetDataAsync) NP_OK(sceNpTusSetDataAsync) NP_OK(sceNpTusGetMultiUserDataStatusAsync)
NP_OK(sceNpTssGetSmallStorageAsync)

NP_OK(sceNpScoreInit) NP_OK(sceNpScoreTerm) NP_TITLE_CTX(sceNpScoreCreateTitleCtx) NP_OK(sceNpScoreDeleteTitleCtx)
NP_REQ(sceNpScoreCreateRequest) NP_OK(sceNpScoreDeleteRequest) NP_OK(sceNpScoreAbortRequest)
NP_POLL(sceNpScorePollAsync) NP_OK(sceNpScoreGetRankingByNpIdAsync) NP_OK(sceNpScoreGetRankingByRangeAsync)
NP_OK(sceNpScoreRecordScoreAsync)

NP_OK(sceNpLookupInit) NP_OK(sceNpLookupTerm) NP_TITLE_CTX(sceNpLookupCreateTitleCtx) NP_OK(sceNpLookupDeleteTitleCtx)
NP_REQ(sceNpLookupCreateRequest) NP_OK(sceNpLookupDeleteRequest) NP_OK(sceNpLookupAbortRequest)
NP_POLL(sceNpLookupPollAsync)
// (reqId, const SceNpOnlineId *onlineId, SceNpId *npId, option): o NpId é o próprio online ID
VT_HLE(sceNpLookupNpIdAsync) {
    const uint32_t on = arg(ctx, 1), np = arg(ctx, 2);
    if (np) {
        std::memset(ptr<void>(np), 0, 36);
        if (on) std::memcpy(ptr<char>(np), ptr<char>(on), 16);
    }
    ret(ctx, SCE_OK);
}

// Party (grupo de voz do sistema): sem grupo
NP_OK(sceNpPartyInit)


// ================================================================ código de sala e protocolo P2P das salas
// O código (13 caracteres, Base32 de Crockford, "XXXX-XXXX-XXXXX") leva IPv4 público + porta UDP + token de 16 bits.
// Quem tem o código do amigo (sala= no ini ou VITART_SALA) acha a sala dele no SearchRoom e entra (JoinRoom); quem não
// tem fica anfitrião na própria sala e recebe o amigo. Os dois lados mandam pacotes para o outro (furo no NAT).
//   0x10 HELLO  token npid(16) token_dele(2)   "qual é a sua sala?" (quem recebe aprende quem perguntou)
//   0x11 INFO   token room(8) max(2) cur(2) dono(16)
//   0x12 NOROOM token                          anfitrião ainda sem sala
//   0x13 JOIN   token room(8) npid(16)
//   0x14 JOINED token room(8) max(2) eu(2) n(1) {member(2) npid(16)}*n
//   0x15 FULL   token
//   0x16 LEAVE  token member(2)
//   0x17 PING   token t(4)   0x18 PONG token t(4)
//   0x1A LAN_BUSCA token(do que procura) npid(16)  em broadcast na rede local, sem código nem servidor
//   0x1B LAN_SALA  token(do anfitrião) room(8) max(2) cur(2) dono(16) ints bins  resposta direta de quem tem sala
uint16_t net_udp_port();
void net_send_ctrl(uint32_t ip, uint16_t port, const std::vector<uint8_t> &p);
// só de dentro do net_ctrl_handler (a thread de rede já está com o lock da rede)
void net_send_ctrl_locked(uint32_t ip, uint16_t port, const std::vector<uint8_t> &p);
void net_learn_peer(uint32_t ip, uint16_t port);
bool net_stun(uint32_t &ip, uint16_t &port);
void net_set_servidor(uint32_t ip, uint16_t port);
void net_marca_remoto(uint32_t ip, uint16_t port);
void net_marca_remoto_locked(uint32_t ip, uint16_t port);
extern void (*net_ctrl_handler)(uint32_t ip, uint16_t port, const uint8_t *d, size_t n);

namespace {
enum { C_HELLO = 0x10, C_INFO, C_NOROOM, C_JOIN, C_JOINED, C_FULL, C_LEAVE, C_PING, C_PONG, C_IGDM, C_LAN_BUSCA, C_LAN_SALA };
// servidor de partidas (servidor/sfxt_lobby.py): o formato de cada pacote está lá
enum { S_OLA = 0x30, S_OLA_OK, S_SALA, S_SALA_FIM, S_BUSCA, S_ACHOU, S_ENTRAR, S_VEM };
constexpr uint32_t M2_EV_SEARCH = 0x0106, M2_EV_KICK = 0x0105, M2_EV_SET_RDI = 0x0109, M2_EV_SET_RDE = 0x0004,
                   M2_EV_GET_RDE = 0x0005;
constexpr uint32_t M2_ROOM_MEMBER_JOINED = 0x1101, M2_ROOM_MEMBER_LEFT = 0x1102;
constexpr uint32_t M2_SIG_ESTABLISHED = 0x5102, M2_SIG_DEAD = 0x5101;
const char *B32 = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

uint16_t meu_token();
} // namespace
void inicia_salas() { // com g_sala_m travado por quem chama
    if (!g_prox_sala) g_prox_sala = 0x1000000000000000ULL | (uint64_t)meu_token() << 16 | 1;
}
namespace {
uint16_t meu_token() {
    static const uint16_t t = [] { // VITART_TOKEN=<n>: token fixo (testes: o código fica conhecido antes de abrir)
        if (const char *e = getenv("VITART_TOKEN"); e && std::atoi(e) > 0) return (uint16_t)std::atoi(e);
        return (uint16_t)(1 + (std::chrono::steady_clock::now().time_since_epoch().count() % 65535));
    }();
    return t;
}
// 8 bytes (ip 4, porta 2, token 2) = 64 bits -> 13 dígitos de 5 bits (o primeiro leva só 4 bits)
std::string codifica(uint32_t ip_rede, uint16_t porta, uint16_t token) {
    uint8_t b[8];
    std::memcpy(b, &ip_rede, 4);
    b[4] = (uint8_t)(porta >> 8), b[5] = (uint8_t)porta, b[6] = (uint8_t)(token >> 8), b[7] = (uint8_t)token;
    uint64_t v = 0;
    for (uint8_t x : b) v = v << 8 | x;
    std::string s;
    s += B32[(v >> 60) & 0xF];
    for (int i = 11; i >= 0; i--) s += B32[(v >> (5 * i)) & 31];
    return s.substr(0, 4) + "-" + s.substr(4, 4) + "-" + s.substr(8);
}
bool decodifica(const std::string &txt, uint32_t &ip_rede, uint16_t &porta, uint16_t &token) {
    std::string s;
    for (char c : txt) {
        if (c == '-' || c == ' ') continue;
        c = (char)std::toupper((unsigned char)c);
        if (c == 'O') c = '0';
        if (c == 'I' || c == 'L') c = '1';
        s += c;
    }
    if (s.size() != 13) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < 13; i++) {
        const char *q = std::strchr(B32, s[i]);
        if (!q || !*q) return false;
        v = v << (i == 0 ? 0 : 5) | (uint64_t)(q - B32);
    }
    uint8_t b[8];
    for (int i = 7; i >= 0; i--) b[i] = (uint8_t)v, v >>= 8;
    std::memcpy(&ip_rede, b, 4);
    porta = (uint16_t)(b[4] << 8 | b[5]), token = (uint16_t)(b[6] << 8 | b[7]);
    return ip_rede != 0 && porta != 0;
}

// o amigo (código informado)
// do_servidor: o dono de uma sala achada no servidor; da_lan: o dono de uma sala achada na rede local (nenhum dos dois é
// "o amigo do código": a próxima busca não pergunta só a ele)
struct Par { bool ok = false, do_servidor = false, da_lan = false; uint32_t ip = 0; uint16_t port = 0, token = 0; };
Par g_par;
std::once_flag g_par_once;
void le_par() {
    std::call_once(g_par_once, [] {
        std::string c = getenv("VITART_SALA") ? getenv("VITART_SALA") : ini_str("sala", "");
        if (c.empty()) return;
        if (decodifica(c, g_par.ip, g_par.port, g_par.token)) {
            g_par.ok = true;
            net_learn_peer(g_par.ip, g_par.port);
            logf("vitart: np: código do amigo %s lido", c.c_str());
        } else {
            logf("vitart: np: código de sala inválido: %s", c.c_str());
        }
    });
}

void put16(std::vector<uint8_t> &v, uint16_t x) { v.push_back((uint8_t)(x >> 8)), v.push_back((uint8_t)x); }

// Servidor de partidas: servidor=host[:porta] no ini (ou VITART_SERVIDOR); sem a linha, o oficial (kServidorPadrao);
// servidor=0 desliga e o online fica só no código de sala.
constexpr const char *kServidorPadrao = "";
struct Servidor { std::atomic<bool> ok{false}; uint32_t ip = 0; uint16_t port = 0; std::string nome; };
Servidor g_srv;
void inicia_servidor() {
    static std::once_flag uma;
    std::call_once(uma, [] {
        std::string v = getenv("VITART_SERVIDOR") ? getenv("VITART_SERVIDOR") : ini_str("servidor", kServidorPadrao);
        if (v.empty() || v == "0") return;
        std::thread([v] { // DNS fora da thread do jogo
            std::string host = v, porta = "3660";
            if (const size_t c = v.rfind(':'); c != std::string::npos) host = v.substr(0, c), porta = v.substr(c + 1);
            addrinfo hints{}, *res = nullptr;
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_DGRAM;
            for (int tent = 0; tent < 5; tent++) {
                if (getaddrinfo(host.c_str(), porta.c_str(), &hints, &res) == 0 && res) {
                    const sockaddr_in a = *reinterpret_cast<sockaddr_in *>(res->ai_addr);
                    freeaddrinfo(res);
                    g_srv.ip = a.sin_addr.s_addr, g_srv.port = ntohs(a.sin_port), g_srv.nome = v;
                    net_set_servidor(g_srv.ip, g_srv.port);
                    g_srv.ok = true;
                    logf("vitart: np: servidor de partidas %s (%08x:%u)", v.c_str(), g_srv.ip, g_srv.port);
                    return;
                }
                std::this_thread::sleep_for(std::chrono::seconds(2));
            }
            logf("vitart: np: servidor de partidas %s não resolveu", v.c_str());
        }).detach();
    });
}
bool servidor_ok() { return g_srv.ok.load(); }
void put64(std::vector<uint8_t> &v, uint64_t x) { for (int sh = 56; sh >= 0; sh -= 8) v.push_back((uint8_t)(x >> sh)); }
void putid(std::vector<uint8_t> &v, const std::string &id) {
    for (size_t i = 0; i < 16; i++) v.push_back(i < id.size() ? (uint8_t)id[i] : 0);
}
uint16_t g16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
uint64_t g64(const uint8_t *p) { uint64_t x = 0; for (int i = 0; i < 8; i++) x = x << 8 | p[i]; return x; }
std::string gid(const uint8_t *p) {
    size_t n = 0;
    while (n < 16 && p[n]) n++;
    return std::string(reinterpret_cast<const char *>(p), n);
}
std::vector<uint8_t> pkt(uint8_t t, uint16_t token) {
    std::vector<uint8_t> v = {'S', 'F', 'X', 'T', t};
    put16(v, token);
    return v;
}

// sala achada pelo servidor: a sala e onde está o dono
struct Remota { Sala sala; uint32_t ip = 0; uint16_t port = 0, token = 0; };
std::map<uint64_t, Remota> g_remotas;
// onde está cada jogador (online ID -> endereço e token), aprendido ao receber dele (com g_sala_m): a resposta da
// "batida na porta" do SFxT (mensagem de dados) sai antes do JoinRoom, quando o dono ainda não sabe do convidado
struct Endereco { uint32_t ip = 0; uint16_t port = 0, token = 0; };
std::map<std::string, Endereco> g_onde;
// pedidos do convidado esperando resposta (entregues pela bomba, na thread do jogo)
struct Pendente {
    bool ativo = false, respondido = false;
    uint32_t ctx = 0, req = 0, cb = 0, cbarg = 0, enviados = 0;
    std::chrono::steady_clock::time_point prazo{}, ultimo{}, ultimo_lan{};
    bool tem_sala = false; // resposta
    Sala sala;
    // busca no servidor: as salas e as partes da resposta que já chegaram
    bool no_servidor = false;
    bool lan = false; // também procura na rede local (broadcast)
    std::vector<std::tuple<uint8_t, uint16_t, uint32_t>> filtros; // os filtros inteiros do jogo (op, atributo, valor)
    std::vector<Sala> lista;
    uint32_t partes = 0, partes_vistas = 0;
    std::vector<uint8_t> pedido_servidor; // o BUSCA (reenviado se a resposta não vem)
};
Pendente g_busca, g_entrada;
// salas achadas na rede local: onde está o dono (o JoinRoom vai direto a ele)
struct NaRede { uint32_t ip = 0; uint16_t port = 0, token = 0; };
std::map<uint64_t, NaRede> g_lan;
// os filtros do SearchRoom (como o servidor: 1 EQ, 2 NE, 3 LT, 4 LE, 5 GT, 6 GE; atributo ausente não passa)
bool passa(const std::vector<std::tuple<uint8_t, uint16_t, uint32_t>> &fs, const std::vector<std::pair<uint16_t, uint32_t>> &ints) {
    for (const auto &[op, id, v] : fs) {
        const std::pair<uint16_t, uint32_t> *x = nullptr;
        for (const auto &a : ints)
            if (a.first == id) x = &a;
        if (!x) return false;
        const uint32_t y = x->second;
        const bool ok = op == 1 ? y == v : op == 2 ? y != v : op == 3 ? y < v : op == 4 ? y <= v : op == 5 ? y > v : op == 6 ? y >= v : true;
        if (!ok) return false;
    }
    return true;
}
// destinos da busca na rede local: o broadcast geral e o da sub-rede /24, nas portas do online (3658 e as seguintes,
// que um segundo jogo no mesmo aparelho usa)
void manda_busca_lan() {
    std::vector<uint8_t> v = pkt(C_LAN_BUSCA, meu_token());
    putid(v, online_id());
    in_addr la{};
    inet_pton(AF_INET, ip_local().c_str(), &la);
    const uint32_t sub = (la.s_addr & htonl(0xFFFFFF00u)) | htonl(0xFFu), geral = htonl(0xFFFFFFFFu);
    for (uint16_t porta = 3658; porta < 3662; porta++) {
        net_send_ctrl(geral, porta, v);
        if (la.s_addr) net_send_ctrl(sub, porta, v);
    }
}
// Mensagens de dados que chegam com o JoinRoom pendente (com g_sala_m): na PSN o servidor responde a entrada ao
// convidado antes de avisar o dono, então a mensagem que o dono manda ao saber da entrada (a 02 do SFxT) nunca chega
// antes do resultado. Aqui o dono reage na hora e a mensagem podia ultrapassar o resultado; a máquina de entrada do
// jogo (0x816d5096) ainda estava no estado 4, descartava a 02 e ficava em 0x67 até o tempo limite de 720 quadros.
// Além da ordem, precisa de TEMPO: o tratador da 02 (0x816d917e) só faz 0x67 -> 0x68 se o subestado JÁ for 0x67, e
// 4 -> 0x67 só acontece no tick seguinte da máquina, depois do callback do JoinRoom. Na PSN a mensagem passa pelo
// servidor (>= 1 ida e volta); aqui ela é liberada RETIDAS_CICLOS chamadas de sceNpCheckCallback depois do resultado.
std::deque<Evento> g_retidas;
uint64_t g_ciclo = 0, g_retidas_libera = 0; // contador de np_bomba e ciclo a partir do qual as retidas saem
constexpr uint64_t RETIDAS_CICLOS = 6;
// conexão de sinalização com o par (membro)
struct Ligacao {
    bool ativa = false;
    uint32_t ip = 0;
    uint16_t port = 0, member = 0;
    uint64_t room = 0;
    uint32_t ctx = 0;
    std::chrono::steady_clock::time_point visto{};
    uint32_t rtt_us = 30000;
};
Ligacao g_lig;

void sinaliza(uint32_t ctxid, uint64_t room, uint16_t member, uint32_t evento) {
    uint32_t cb, cbarg;
    {
        std::lock_guard<std::mutex> lk(g_m2_m);
        auto it = g_m2_ctx.find(ctxid);
        if (it == g_m2_ctx.end() || !it->second.sig_cb) return;
        cb = it->second.sig_cb, cbarg = it->second.sig_arg;
    }
    // SignalingCallback(ctxId, pad, roomId u64 (r2:r3), memberId, event, errorCode, arg) — conferido em 0x816deb42
    enfileira(cb, {ctxid, 0, (uint32_t)room, (uint32_t)(room >> 32), member, evento, 0, cbarg});
    NPLOG("sinalização: membro %u evento %04x", member, evento);
}
void evento_sala(uint32_t ctxid, uint64_t room, uint32_t evento, const Membro &m) {
    uint32_t cb, cbarg;
    {
        std::lock_guard<std::mutex> lk(g_m2_m);
        auto it = g_m2_ctx.find(ctxid);
        if (it == g_m2_ctx.end() || !it->second.room_cb) return;
        cb = it->second.room_cb, cbarg = it->second.room_arg;
    }
    // RoomEventCallback(ctxId, pad, roomId u64 (r2:r3), event, data, arg) — conferido em 0x816dea10
    Evento e;
    e.cb = cb;
    const uint32_t v[7] = {ctxid, 0, (uint32_t)room, (uint32_t)(room >> 32), evento, 0, cbarg};
    for (uint32_t x : v) e.a[e.n++] = x;
    e.idx_dados = 5;
    e.monta = [m](uint32_t area) {
        const uint32_t mem = area + 64;
        escreve_membro(mem, m, 0);
        wr32(area, mem); // {RoomMemberDataInternal *}
        return area;
    };
    std::lock_guard<std::mutex> lk(g_ev_m);
    g_eventos.push_back(std::move(e));
}

// corpo do INFO / LAN_SALA: room(8) max(2) cur(2) dono(16) n {id(2) valor(4)}* n {id(2) tam(2) dados}* (com g_sala_m)
void corpo_sala(std::vector<uint8_t> &resp) {
    put64(resp, g_sala.room), put16(resp, (uint16_t)g_sala.max_slot), put16(resp, (uint16_t)g_sala.membros.size());
    putid(resp, online_id());
    resp.push_back((uint8_t)g_sala.ints.size());
    for (auto &a : g_sala.ints) put16(resp, a.first), put16(resp, (uint16_t)(a.second >> 16)), put16(resp, (uint16_t)a.second);
    resp.push_back((uint8_t)g_sala.bins.size());
    for (auto &a : g_sala.bins) {
        put16(resp, a.first), put16(resp, (uint16_t)a.second.size());
        resp.insert(resp.end(), a.second.begin(), a.second.end());
    }
}
bool le_corpo_sala(const uint8_t *b, size_t m, Sala &s) {
    if (m < 28) return false;
    s.room = g64(b), s.max_slot = g16(b + 8);
    const uint16_t cur = g16(b + 10);
    s.membros = {{gid(b + 12), 1}};
    for (uint16_t q = 1; q < cur && q < 8; q++) s.membros.push_back({"", (uint16_t)(q + 1)});
    s.dono = 1;
    size_t o = 28;
    if (o < m) {
        const uint8_t ni = b[o++];
        for (uint8_t i = 0; i < ni && o + 6 <= m; i++, o += 6)
            s.ints.push_back({g16(b + o), (uint32_t)g16(b + o + 2) << 16 | g16(b + o + 4)});
    }
    if (o < m) {
        const uint8_t nb = b[o++];
        for (uint8_t i = 0; i < nb && o + 4 <= m; i++) {
            const uint16_t id = g16(b + o), sz = g16(b + o + 2);
            o += 4;
            if (o + sz > m) break;
            s.bins.push_back({id, std::vector<uint8_t>(b + o, b + o + sz)});
            o += sz;
        }
    }
    return true;
}

// pacotes de controle (thread de rede de hle_net.cpp, com o lock da rede travado: só mexe nas nossas estruturas)
void do_servidor(const uint8_t *d, size_t n);
void ao_receber(uint32_t ip, uint16_t port, const uint8_t *d, size_t n) {
    if (n >= 5 && d[4] >= 0x30) { // só do servidor configurado
        if (g_srv.ok && ip == g_srv.ip && port == g_srv.port) do_servidor(d, n);
        return;
    }
    if (n < 7) return;
    const uint8_t t = d[4];
    const uint16_t token = g16(d + 5);
    const uint8_t *b = d + 7;
    const size_t m = n - 7;
    std::vector<uint8_t> resp;
    switch (t) {
    case C_IGDM: { // mensagem de dados do jogo: {npid(16) remetente; u8 tamanho; dados; token(2) do remetente}
        if (token != meu_token() || m < 17 || !g_basic_igdm_cb) return;
        const std::string de = gid(b);
        const uint32_t tam = std::min<uint32_t>(b[16], (uint32_t)(m - 17));
        {
            std::lock_guard<std::mutex> lo(g_sala_m);
            g_onde[de] = {ip, port, m >= 17 + tam + 2 ? g16(b + 17 + tam) : (uint16_t)0};
        }
        std::vector<uint8_t> dados(b + 17, b + 17 + std::min<uint32_t>(tam, 0x80));
        NPLOG("mensagem de dados de %s (%u bytes)%s", de.c_str(), (unsigned)dados.size(),
              g_entrada.ativo ? ", retida até o resultado do JoinRoom" : "");
        Evento e;
        e.cb = g_basic_igdm_cb;
        e.a[0] = area_resposta(), e.a[2] = g_basic_arg, e.n = 3; // (const SceNpId *from, msg *, userdata)
        e.idx_dados = 1;
        e.monta = [de, dados](uint32_t area) {
            std::memset(ptr<void>(area), 0, 36);
            std::memcpy(ptr<char>(area), de.data(), std::min<size_t>(16, de.size()));
            const uint32_t msg = area + 64; // SceNpBasicInGameDataMessage {u8 data[0x80]; u32 size}
            if (!dados.empty()) std::memcpy(ptr<void>(msg), dados.data(), dados.size());
            wr32(msg + 0x80, (uint32_t)dados.size());
            return msg;
        };
        {
            std::lock_guard<std::mutex> ls(g_sala_m);
            if (g_entrada.ativo) {
                g_retidas.push_back(std::move(e));
                return;
            }
        }
        std::lock_guard<std::mutex> lk(g_ev_m);
        g_eventos.push_back(std::move(e));
        return;
    }
    case C_HELLO:
    case C_JOIN: {
        if (token != meu_token()) return; // código de outra sessão
        std::lock_guard<std::mutex> lk(g_sala_m);
        if (t == C_HELLO && m >= 18 && !g_par.ok) { // aprende quem perguntou: o nosso SearchRoom vai ver a sala dele
            g_par.ok = true, g_par.ip = ip, g_par.port = port, g_par.token = g16(b + 16);
            logf("vitart: np: par aprendido pelo HELLO (%s)", gid(b).c_str());
        }
        if (!g_sala.room || g_sala.dono != g_sala.eu) {
            resp = pkt(C_NOROOM, token);
            break;
        }
        if (t == C_HELLO) {
            resp = pkt(C_INFO, token);
            corpo_sala(resp);
            break;
        }
        if (m < 24 || g64(b) != g_sala.room) {
            resp = pkt(C_NOROOM, token);
            break;
        }
        const std::string id = gid(b + 8);
        uint16_t novo = 0;
        for (const Membro &x : g_sala.membros)
            if (x.id == id && x.member != g_sala.eu) novo = x.member;
        if (!novo) {
            if (g_sala.membros.size() >= g_sala.max_slot) {
                resp = pkt(C_FULL, token);
                break;
            }
            novo = (uint16_t)(g_sala.membros.back().member + 1);
            g_sala.membros.push_back({id, novo});
            evento_sala(g_sala.ctx, g_sala.room, M2_ROOM_MEMBER_JOINED, g_sala.membros.back());
            g_lig.ativa = true, g_lig.ip = ip, g_lig.port = port, g_lig.member = novo, g_lig.room = g_sala.room;
            g_lig.ctx = g_sala.ctx, g_lig.visto = std::chrono::steady_clock::now();
            sinaliza(g_sala.ctx, g_sala.room, novo, M2_SIG_ESTABLISHED);
            logf("vitart: np: %s entrou na sala (membro %u)", id.c_str(), novo);
        }
        resp = pkt(C_JOINED, token);
        put64(resp, g_sala.room), put16(resp, (uint16_t)g_sala.max_slot), put16(resp, novo);
        resp.push_back((uint8_t)g_sala.membros.size());
        for (const Membro &x : g_sala.membros) put16(resp, x.member), putid(resp, x.id);
        break;
    }
    case C_LAN_BUSCA: { // alguém na rede procura sala: quem é anfitrião de uma sala com vaga responde direto
        if (token == meu_token() || m < 16) return; // o nosso próprio broadcast
        std::lock_guard<std::mutex> lk(g_sala_m);
        g_onde[gid(b)] = {ip, port, token}; // a resposta da "batida na porta" volta para ele
        if (!g_sala.room || g_sala.dono != g_sala.eu || g_sala.membros.size() >= g_sala.max_slot) return;
        resp = pkt(C_LAN_SALA, meu_token());
        corpo_sala(resp);
        break;
    }
    case C_LAN_SALA: { // resposta de um anfitrião da rede local à nossa busca
        if (token == meu_token()) return;
        std::lock_guard<std::mutex> lk(g_sala_m);
        if (!g_busca.ativo || g_busca.respondido || !g_busca.lan) return;
        Sala s;
        if (!le_corpo_sala(b, m, s) || !passa(g_busca.filtros, s.ints)) return;
        for (const Sala &x : g_busca.lista)
            if (x.room == s.room) return;
        g_busca.lista.push_back(s);
        g_lan[s.room] = {ip, port, token};
        if (!s.membros.empty() && !s.membros[0].id.empty()) g_onde[s.membros[0].id] = {ip, port, token};
        char txt[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &ip, txt, sizeof txt);
        logf("vitart: np: sala na rede local: %s em %s:%u", s.membros.empty() ? "?" : s.membros[0].id.c_str(), txt, port);
        return;
    }
    case C_INFO:
    case C_NOROOM:
    case C_FULL: {
        std::lock_guard<std::mutex> lk(g_sala_m);
        if (g_busca.ativo && !g_busca.respondido) {
            g_busca.respondido = true;
            g_busca.tem_sala = t == C_INFO && m >= 28;
            if (g_busca.tem_sala) {
                le_corpo_sala(b, m, g_busca.sala);
                g_busca.sala.membros.resize(1); // (o amigo do código: o resto chega no JOINED)
            }
        }
        if (g_entrada.ativo && !g_entrada.respondido && t != C_INFO) g_entrada.respondido = true, g_entrada.tem_sala = false;
        break;
    }
    case C_JOINED: {
        std::lock_guard<std::mutex> lk(g_sala_m);
        if (!g_entrada.ativo || g_entrada.respondido || m < 13) return;
        Sala &s = g_entrada.sala;
        s.room = g64(b), s.max_slot = g16(b + 8), s.eu = g16(b + 10), s.dono = 1;
        s.membros.clear();
        const uint8_t k = b[12];
        for (uint8_t i = 0; i < k && 13u + 18u * (i + 1u) <= m; i++)
            s.membros.push_back({gid(b + 13 + 18 * i + 2), g16(b + 13 + 18 * i)});
        g_entrada.respondido = true, g_entrada.tem_sala = true;
        g_lig.ativa = true, g_lig.ip = ip, g_lig.port = port, g_lig.member = 1, g_lig.room = s.room;
        g_lig.ctx = g_entrada.ctx, g_lig.visto = std::chrono::steady_clock::now();
        break;
    }
    case C_PING:
        resp = pkt(C_PONG, token);
        resp.insert(resp.end(), b, b + std::min<size_t>(m, 4));
        if (g_lig.ativa && g_lig.ip == ip) g_lig.visto = std::chrono::steady_clock::now();
        break;
    case C_PONG:
        if (g_lig.ativa && g_lig.ip == ip) g_lig.visto = std::chrono::steady_clock::now();
        break;
    case C_LEAVE: {
        std::lock_guard<std::mutex> lk(g_sala_m);
        if (g_lig.ativa && g_lig.ip == ip) {
            sinaliza(g_lig.ctx, g_lig.room, g_lig.member, M2_SIG_DEAD);
            if (g_sala.dono == g_sala.eu)
                for (auto it = g_sala.membros.begin(); it != g_sala.membros.end(); ++it)
                    if (it->member == g_lig.member) {
                        evento_sala(g_sala.ctx, g_sala.room, M2_ROOM_MEMBER_LEFT, *it);
                        g_sala.membros.erase(it);
                        break;
                    }
            g_lig.ativa = false;
        }
        break;
    }
    default: break;
    }
    if (!resp.empty()) net_send_ctrl_locked(ip, port, resp);
}

// pacotes do servidor (thread de rede, com o lock da rede)
void do_servidor(const uint8_t *d, size_t n) {
    const uint8_t t = d[4];
    const uint8_t *b = d + 5;
    const size_t m = n - 5;
    switch (t) {
    case S_OLA_OK: {
        static bool visto = false;
        if (!visto && m >= 6) {
            visto = true;
            logf("vitart: np: registrado no servidor de partidas (endereço público %u.%u.%u.%u:%u)", b[0], b[1], b[2], b[3], g16(b + 4));
        }
        break;
    }
    case S_ACHOU: { // pedido(2) parte(1) partes(1) n(1) {ip porta token npid sala max cur ints bins}*
        if (m < 5) return;
        std::lock_guard<std::mutex> lk(g_sala_m);
        Pendente &p = g_busca;
        if (!p.ativo || p.respondido || !p.no_servidor || g16(b) != (uint16_t)p.req) return;
        const uint8_t parte = b[2], partes = b[3], k = b[4];
        p.partes = partes ? partes : 1;
        p.partes_vistas |= 1u << (parte & 31);
        size_t o = 5;
        for (uint8_t i = 0; i < k && o + 42 <= m; i++) {
            Remota r;
            std::memcpy(&r.ip, b + o, 4);
            r.port = g16(b + o + 4), r.token = g16(b + o + 6);
            const std::string dono = gid(b + o + 8);
            Sala &s = r.sala;
            s.room = g64(b + o + 24), s.max_slot = g16(b + o + 32);
            const uint16_t cur = g16(b + o + 34);
            s.membros = {{dono, 1}};
            for (uint16_t q = 1; q < cur && q < 8; q++) s.membros.push_back({"", (uint16_t)(q + 1)});
            s.dono = 1;
            o += 36;
            const uint8_t ni = b[o++];
            for (uint8_t q = 0; q < ni && o + 6 <= m; q++, o += 6) s.ints.push_back({g16(b + o), (uint32_t)g16(b + o + 2) << 16 | g16(b + o + 4)});
            if (o >= m) break;
            const uint8_t nb = b[o++];
            for (uint8_t q = 0; q < nb && o + 4 <= m; q++) {
                const uint16_t id = g16(b + o), sz = g16(b + o + 2);
                o += 4;
                if (o + sz > m) break;
                s.bins.push_back({id, std::vector<uint8_t>(b + o, b + o + sz)});
                o += sz;
            }
            net_marca_remoto_locked(r.ip, r.port); // ping (ICMP do jogo) e entrada vão também pelo servidor até o furo
            g_remotas[s.room] = r;
            p.lista.push_back(s);
        }
        if (p.partes_vistas == (p.partes >= 32 ? ~0u : (1u << p.partes) - 1)) p.respondido = true;
        break;
    }
    case S_VEM: { // um convidado vai entrar na nossa sala: abre o NAT para ele
        if (m < 22) return;
        std::lock_guard<std::mutex> lk(g_sala_m);
        uint32_t ip;
        std::memcpy(&ip, b, 4);
        const uint16_t port = g16(b + 4);
        g_par.ok = true, g_par.do_servidor = true, g_par.ip = ip, g_par.port = port, g_par.token = 0;
        net_marca_remoto_locked(ip, port);
        logf("vitart: np: %s vai entrar na sala (pelo servidor)", gid(b + 6).c_str());
        net_send_ctrl_locked(ip, port, pkt(C_PING, meu_token())); // abre o furo já
        break;
    }
    default: break;
    }
}
std::vector<uint8_t> pacote_servidor(uint8_t t) { return {'S', 'F', 'X', 'T', t}; }
void manda_servidor(const std::vector<uint8_t> &p) {
    if (g_srv.ok) net_send_ctrl(g_srv.ip, g_srv.port, p);
}
// a sala do anfitrião para o servidor (com g_sala_m travado)
std::vector<uint8_t> pacote_sala() {
    std::vector<uint8_t> v = pacote_servidor(S_SALA);
    put64(v, g_sala.room), put16(v, meu_token()), put16(v, (uint16_t)g_sala.max_slot), put16(v, (uint16_t)g_sala.membros.size());
    v.push_back((uint8_t)std::min<size_t>(g_sala.ints.size(), 32));
    for (size_t i = 0; i < g_sala.ints.size() && i < 32; i++) {
        put16(v, g_sala.ints[i].first);
        put16(v, (uint16_t)(g_sala.ints[i].second >> 16)), put16(v, (uint16_t)g_sala.ints[i].second);
    }
    v.push_back((uint8_t)std::min<size_t>(g_sala.bins.size(), 8));
    for (size_t i = 0; i < g_sala.bins.size() && i < 8; i++) {
        const auto &bn = g_sala.bins[i].second;
        const uint16_t sz = (uint16_t)std::min<size_t>(bn.size(), 128);
        put16(v, g_sala.bins[i].first), put16(v, sz);
        v.insert(v.end(), bn.begin(), bn.begin() + sz);
    }
    return v;
}
} // namespace
// LeaveRoom: a sala some do servidor e o par do servidor é esquecido (o próximo vem de outra busca)
void sai_da_sala() {
    std::vector<uint8_t> fim;
    {
        std::lock_guard<std::mutex> lk(g_sala_m);
        if (g_sala.room && g_sala.dono == g_sala.eu) fim = pacote_servidor(S_SALA_FIM), put64(fim, g_sala.room);
        g_sala = Sala{};
        if (g_par.do_servidor) g_par = Par{};
    }
    if (!fim.empty()) manda_servidor(fim);
}
// (const SceNpId *to, const SceNpBasicInGameDataMessage *msg {u8 data[0x80]; u32 size @0x80}) -> ao par
VT_HLE(sceNpBasicSendInGameDataMessage) {
    const uint32_t to = arg(ctx, 0), msg = arg(ctx, 1);
    if (!msg) return ret(ctx, 0x80551003u); // argumento inválido
    const uint32_t tam = std::min<uint32_t>(rd32(msg + 0x80), 0x80);
    const std::string para = to ? gid(ptr<uint8_t>(to)) : std::string();
    Par alvo;
    {
        std::lock_guard<std::mutex> lk(g_sala_m);
        alvo = g_par;
        const auto o = para.empty() ? g_onde.end() : g_onde.find(para);
        if (g_lig.ativa) { // o token é o do par (o do aviso do servidor é 0; o do código é o do amigo)
            alvo.ok = true, alvo.ip = g_lig.ip, alvo.port = g_lig.port;
            if (o != g_onde.end() && o->second.token) alvo.token = o->second.token;
        } else if (o != g_onde.end()) // quem já falou com a gente
            alvo.ok = true, alvo.ip = o->second.ip, alvo.port = o->second.port, alvo.token = o->second.token;
        else
            for (const auto &[id, r] : g_remotas) // o dono de uma sala achada no servidor
                if (!r.sala.membros.empty() && r.sala.membros[0].id == para) {
                    alvo.ok = true, alvo.ip = r.ip, alvo.port = r.port, alvo.token = r.token;
                    break;
                }
    }
    if (log_np()) {
        char hx[3 * 32 + 1] = {};
        for (uint32_t i = 0; i < tam && i < 32; i++) std::snprintf(hx + 3 * i, 4, "%02x ", ptr<uint8_t>(msg)[i]);
        NPLOG("sceNpBasicSendInGameDataMessage(para %s, %u bytes%s): %s", para.c_str(), tam, alvo.ok ? "" : ", sem par", hx);
    }
    if (alvo.ok) {
        std::vector<uint8_t> p = pkt(C_IGDM, alvo.token);
        putid(p, online_id());
        p.push_back((uint8_t)tam);
        p.insert(p.end(), ptr<uint8_t>(msg), ptr<uint8_t>(msg) + tam);
        put16(p, meu_token());
        net_send_ctrl(alvo.ip, alvo.port, p);
    }
    ret(ctx, SCE_OK);
}
namespace {
// RoomDataExternal (conferido em 0x816dc824 / 0x816d9826), escrita em [base, base+0xC00):
//   +0 next, +4 u16 maxSlot, +6 u16 curMemberNum, +8 u16 serverId, +0xC worldId, +0x18 u64 roomId,
//   +0x28 u64 joinedSlotMask, +0x30 public, +0x32 private, +0x34 open public, +0x36 open private, +0x38 owner (SceNpId*),
//   +0x48 IntAttr* (>= 4, lidos sem conferir), +0x4c n, +0x58 BinAttr*, +0x5c n
uint32_t escreve_rde(uint32_t base, const Sala &s, uint32_t prox) {
    const uint32_t rde = base, dono = base + 0x100, ia = base + 0x200, ba = base + 0x300;
    uint32_t dados = base + 0x400;
    wr32(rde + 0, prox);
    *ptr<uint16_t>(rde + 4) = (uint16_t)s.max_slot;
    *ptr<uint16_t>(rde + 6) = (uint16_t)s.membros.size();
    *ptr<uint16_t>(rde + 8) = 1;
    wr32(rde + 0xC, 1);
    std::memcpy(ptr<void>(rde + 0x18), &s.room, 8);
    const uint32_t cur = (uint32_t)s.membros.size();
    const uint64_t juntos = cur >= 64 ? ~0ULL : ((1ULL << cur) - 1);
    std::memcpy(ptr<void>(rde + 0x28), &juntos, 8);
    *ptr<uint16_t>(rde + 0x30) = (uint16_t)s.max_slot;
    *ptr<uint16_t>(rde + 0x34) = (uint16_t)(s.max_slot > cur ? s.max_slot - cur : 0);
    std::memset(ptr<void>(dono), 0, 36);
    if (!s.membros.empty())
        std::memcpy(ptr<char>(dono), s.membros[0].id.data(), std::min<size_t>(16, s.membros[0].id.size()));
    wr32(rde + 0x38, dono);
    const size_t ni = std::max<size_t>(4, s.ints.size());
    for (size_t i = 0; i < ni && i < 32; i++) {
        *ptr<uint16_t>(ia + 8 * (uint32_t)i) = i < s.ints.size() ? s.ints[i].first : (uint16_t)(0x4C + i);
        wr32(ia + 8 * (uint32_t)i + 4, i < s.ints.size() ? s.ints[i].second : 0);
    }
    wr32(rde + 0x48, ia), wr32(rde + 0x4c, (uint32_t)std::min<size_t>(ni, 32));
    const size_t nb = std::max<size_t>(1, s.bins.size());
    for (size_t i = 0; i < nb && i < 8; i++) {
        const uint32_t e = ba + 12 * (uint32_t)i;
        if (i < s.bins.size() && !s.bins[i].second.empty() && dados + s.bins[i].second.size() < base + 0xC00) {
            *ptr<uint16_t>(e) = s.bins[i].first;
            std::memcpy(ptr<void>(dados), s.bins[i].second.data(), s.bins[i].second.size());
            wr32(e + 4, dados), wr32(e + 8, (uint32_t)s.bins[i].second.size());
            dados += ((uint32_t)s.bins[i].second.size() + 15) & ~15u;
        } else {
            *ptr<uint16_t>(e) = (uint16_t)(0x5C + i);
        }
    }
    wr32(rde + 0x58, ba), wr32(rde + 0x5c, (uint32_t)std::min<size_t>(nb, 8));
    return rde;
}
// resposta do SearchRoom: {range{start@0, total@4, size@8}; RoomDataExternal *@0xC}
uint32_t escreve_busca(uint32_t area, const Pendente &p) {
    wr32(area + 0, 1);
    if (!p.lista.empty()) { // do servidor: a lista encadeada (até 16, uma por bloco de 0xC00)
        const size_t n = std::min<size_t>(p.lista.size(), 16);
        uint32_t prox = 0, primeira = 0;
        for (size_t i = n; i-- > 0;) primeira = escreve_rde(area + 64 + 0xC00 * (uint32_t)i, p.lista[i], prox), prox = primeira;
        wr32(area + 4, (uint32_t)n), wr32(area + 8, (uint32_t)n);
        wr32(area + 0xC, primeira);
        return area;
    }
    if (!p.tem_sala) return area;
    wr32(area + 4, 1), wr32(area + 8, 1);
    wr32(area + 0xC, escreve_rde(area + 64, p.sala, 0));
    return area;
}
// salas vistas na busca (o jogo pede os dados de novo pelo id antes de entrar)
std::map<uint64_t, Sala> g_vistas;
} // namespace

// mostra o código da sala do anfitrião na tela (e no log); STUN numa thread para não travar o jogo
void mostra_codigo() {
    if (servidor_ok()) return; // com servidor a sala é publicada nele: nada de código
    static std::atomic<bool> mostrado{false};
    if (mostrado.exchange(true)) return;
    std::thread([] {
        uint32_t ip = 0;
        uint16_t port = 0;
        const bool pub = net_stun(ip, port);
        const std::string internet = pub ? codifica(ip, port, meu_token()) : std::string();
        in_addr la{};
        inet_pton(AF_INET, ip_local().c_str(), &la);
        const std::string lan = codifica(la.s_addr, net_udp_port(), meu_token());
        logf("vitart: np: código da sala (internet): %s | (rede local): %s", pub ? internet.c_str() : "sem STUN",
             lan.c_str());
        gvk::TrophyBanner t;
        t.name = std::string("Código da sala: ") + (pub ? internet : lan);
        t.detail = std::string("Na mesma rede o amigo acha a sala sozinho. De fora: sala= no ini. Rede local: ") + lan;
        t.sound = "-";
        gvk::ovl::trophy_push(t);
    }).detach();
}

// a bomba (na thread do jogo, a cada sceNpCheckCallback): reenvia HELLO/JOIN, cumpre prazos, entrega respostas,
// mantém o furo no NAT e o batimento com o par
void np_bomba() {
    static std::once_flag uma;
    std::call_once(uma, [] { net_ctrl_handler = ao_receber; });
    le_par();
    inicia_servidor();
    const auto agora = std::chrono::steady_clock::now();
    if (servidor_ok()) { // registro a cada 10 s; a sala do anfitrião a cada 4 s
        static std::chrono::steady_clock::time_point ola{}, sala{};
        if (agora - ola >= std::chrono::seconds(10)) {
            ola = agora;
            std::vector<uint8_t> v = pacote_servidor(S_OLA);
            v.push_back(1);
            putid(v, online_id());
            manda_servidor(v);
        }
        std::vector<uint8_t> ps, pb;
        {
            std::lock_guard<std::mutex> lk(g_sala_m);
            if (g_sala.room && g_sala.dono == g_sala.eu && agora - sala >= std::chrono::seconds(4)) sala = agora, ps = pacote_sala();
            if (g_busca.ativo && !g_busca.respondido && g_busca.no_servidor && agora - g_busca.ultimo >= std::chrono::milliseconds(700))
                g_busca.ultimo = agora, pb = g_busca.pedido_servidor;
        }
        if (!ps.empty()) manda_servidor(ps);
        if (!pb.empty()) manda_servidor(pb);
    }
    std::vector<std::pair<Pendente, uint32_t>> prontos; // (pedido, evento)
    struct Envio { uint32_t ip; uint16_t port; std::vector<uint8_t> p; };
    std::vector<Envio> envios; // mandados depois de soltar o lock da sala (ordem dos locks: rede -> sala)
    bool lan_agora = false;    // a busca na rede local sai de novo
    {
        std::lock_guard<std::mutex> lk(g_sala_m);
        for (Pendente *p : {&g_busca, &g_entrada}) {
            if (!p->ativo) continue;
            const bool busca = p == &g_busca;
            if (!p->respondido && agora >= p->prazo) p->respondido = true, p->tem_sala = false;
            if (p->respondido) {
                prontos.push_back({*p, busca ? M2_EV_SEARCH : M2_EV_JOIN});
                p->ativo = false;
                continue;
            }
            if (busca && p->lan && agora - p->ultimo_lan >= std::chrono::milliseconds(300)) p->ultimo_lan = agora, lan_agora = true;
            const bool amigo = g_par.ok && !g_par.do_servidor && !g_par.da_lan;
            if ((busca ? amigo && !p->no_servidor : g_par.ok) && agora - p->ultimo >= std::chrono::milliseconds(250)) {
                std::vector<uint8_t> v = pkt(busca ? C_HELLO : C_JOIN, g_par.token);
                if (!busca) put64(v, p->sala.room);
                putid(v, online_id());
                if (busca) put16(v, meu_token());
                envios.push_back({g_par.ip, g_par.port, v});
                p->ultimo = agora, p->enviados++;
            }
        }
        // furo no NAT (anfitrião com o código do amigo) e batimento com o par
        static std::chrono::steady_clock::time_point ultimo_ping{};
        if (agora - ultimo_ping >= std::chrono::milliseconds(300)) {
            ultimo_ping = agora;
            if (g_lig.ativa) envios.push_back({g_lig.ip, g_lig.port, pkt(C_PING, meu_token())});
            else if (g_par.ok && g_sala.room) envios.push_back({g_par.ip, g_par.port, pkt(C_PING, g_par.token)});
            if (g_lig.ativa && agora - g_lig.visto > std::chrono::seconds(5)) { // par sumiu
                sinaliza(g_lig.ctx, g_lig.room, g_lig.member, M2_SIG_DEAD);
                logf("vitart: np: par sem resposta há 5 s: conexão encerrada");
                g_lig.ativa = false;
            }
        }
    }
    for (const Envio &e : envios) net_send_ctrl(e.ip, e.port, e.p);
    if (lan_agora) manda_busca_lan();
    for (auto &pr : prontos) {
        const Pendente p = pr.first;
        const uint32_t ev = pr.second;
        Evento e;
        e.cb = p.cb;
        const uint32_t erro = (ev == M2_EV_JOIN && !p.tem_sala) ? 0x80022b0au : 0; // entrada falhou
        const uint32_t v[6] = {p.ctx, p.req, ev, erro, 0, p.cbarg};
        for (uint32_t x : v) e.a[e.n++] = x;
        e.idx_dados = 4;
        if (ev == M2_EV_SEARCH) e.monta = [p](uint32_t area) { return escreve_busca(area, p); };
        else e.monta = [p](uint32_t area) { return escreve_sala(area, p.sala); };
        {
            std::lock_guard<std::mutex> lk(g_ev_m);
            g_eventos.push_back(std::move(e));
        }
        if (ev == M2_EV_SEARCH && p.no_servidor) NPLOG("SearchRoom: %u sala(s) no servidor", (unsigned)p.lista.size());
        else if (ev == M2_EV_SEARCH && !p.lista.empty()) NPLOG("SearchRoom: %u sala(s) na rede local", (unsigned)p.lista.size());
        else NPLOG("%s: %s", ev == M2_EV_SEARCH ? "SearchRoom" : "JoinRoom", p.tem_sala ? "sala do amigo" : "nada");
        if (ev == M2_EV_SEARCH && p.tem_sala) {
            std::lock_guard<std::mutex> lk(g_sala_m);
            g_vistas[p.sala.room] = p.sala;
        }
        if (ev == M2_EV_SEARCH && !p.lista.empty()) {
            std::lock_guard<std::mutex> lk(g_sala_m);
            for (const Sala &x : p.lista) g_vistas[x.room] = x;
        }
        if (ev == M2_EV_JOIN && p.tem_sala) {
            {
                std::lock_guard<std::mutex> lk(g_sala_m);
                g_sala = p.sala;
                g_sala.ctx = p.ctx;
            }
            sinaliza(p.ctx, p.sala.room, 1, M2_SIG_ESTABLISHED); // o anfitrião (membro 1)
        }
    }
    // resultado do JoinRoom já na fila: as retidas saem RETIDAS_CICLOS ciclos depois (ordem e tempo da PSN)
    std::lock_guard<std::mutex> ls(g_sala_m);
    g_ciclo++;
    for (auto &pr : prontos)
        if (pr.second == M2_EV_JOIN) g_retidas_libera = g_ciclo + RETIDAS_CICLOS;
    if (!g_entrada.ativo && !g_retidas.empty() && g_ciclo >= g_retidas_libera) {
        std::lock_guard<std::mutex> lk(g_ev_m);
        for (Evento &e : g_retidas) g_eventos.push_back(std::move(e));
        NPLOG("%u mensagem(ns) de dados entregue(s) depois do resultado do JoinRoom", (unsigned)g_retidas.size());
        g_retidas.clear();
    }
}

// (ctxId, const SceNpMatching2SearchRoomRequest *req, opt, u32 *reqId): com código do amigo, pergunta a sala dele
VT_HLE(sceNpMatching2SearchRoom) {
    le_par();
    // pedido (layout PS3): +0x20 IntSearchFilter* {u8 op; pad; IntAttr {u16 id; pad; u32 num}} (12 B), +0x24 n,
    // +0x28 BinSearchFilter*, +0x2c n, +0x30 u16 attrId[], +0x34 n
    if (const uint32_t rq = arg(ctx, 1)) {
        static int vezes = 0;
        if (vezes < 2) {
            char hx[3 * 0x40 + 1] = {};
            for (int i = 0; i < 0x40; i++) std::snprintf(hx + 3 * i, 4, "%02x ", *ptr<uint8_t>(rq + i));
            NPLOG("  pedido SearchRoom (0x40 bytes): %s", hx);
        }
        if (vezes++ < 2) {
            const uint32_t fi = rd32(rq + 0x20), nf = std::min<uint32_t>(rd32(rq + 0x24), 16);
            for (uint32_t i = 0; fi && i < nf; i++)
                NPLOG("  filtro int: op %u id %04x valor %u", *ptr<uint8_t>(fi + 12 * i), *ptr<uint16_t>(fi + 12 * i + 4),
                      rd32(fi + 12 * i + 8));
            const uint32_t ai = rd32(rq + 0x30), na = std::min<uint32_t>(rd32(rq + 0x34), 32);
            for (uint32_t i = 0; ai && i < na; i++) NPLOG("  attrId pedido %u: %04x", i, *ptr<uint16_t>(ai + 2 * i));
        }
    }
    const uint32_t opt = arg(ctx, 2), req = g_m2_req++;
    if (arg(ctx, 3)) wr32(arg(ctx, 3), req);
    inicia_servidor();
    const bool amigo = g_par.ok && !g_par.do_servidor && !g_par.da_lan, servidor = !amigo && servidor_ok(), lan = !amigo;
    std::vector<std::tuple<uint8_t, uint16_t, uint32_t>> filtros;
    if (const uint32_t rq = arg(ctx, 1)) {
        const uint32_t fi = rd32(rq + 0x20), nf = std::min<uint32_t>(rd32(rq + 0x24), 16);
        for (uint32_t i = 0; fi && i < nf; i++)
            filtros.emplace_back(*ptr<uint8_t>(fi + 12 * i), *ptr<uint16_t>(fi + 12 * i + 4), rd32(fi + 12 * i + 8));
    }
    std::vector<uint8_t> pb;
    if (servidor) { // os filtros inteiros do próprio jogo vão ao servidor
        pb = pacote_servidor(S_BUSCA);
        put16(pb, (uint16_t)req);
        const uint32_t rq = arg(ctx, 1), fi = rq ? rd32(rq + 0x20) : 0, nf = rq ? std::min<uint32_t>(rd32(rq + 0x24), 16) : 0;
        pb.push_back((uint8_t)(fi ? nf : 0));
        for (uint32_t i = 0; fi && i < nf; i++) {
            pb.push_back(*ptr<uint8_t>(fi + 12 * i));
            put16(pb, *ptr<uint16_t>(fi + 12 * i + 4));
            const uint32_t v = rd32(fi + 12 * i + 8);
            put16(pb, (uint16_t)(v >> 16)), put16(pb, (uint16_t)v);
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_sala_m);
        g_busca = Pendente{};
        g_busca.ativo = true, g_busca.ctx = arg(ctx, 0) & 0xFFFF, g_busca.req = req;
        g_busca.cb = opt ? rd32(opt) : 0, g_busca.cbarg = opt ? rd32(opt + 4) : 0;
        g_busca.no_servidor = servidor, g_busca.pedido_servidor = pb;
        g_busca.lan = lan, g_busca.filtros = filtros, g_busca.ultimo_lan = std::chrono::steady_clock::now();
        // a rede local responde em milissegundos: 1,2 s junta as salas de todos os anfitriões dela
        g_busca.prazo = std::chrono::steady_clock::now() + std::chrono::milliseconds(amigo ? 3000 : servidor ? 2500 : 1200);
        if (servidor) g_busca.ultimo = std::chrono::steady_clock::now();
    }
    if (servidor) manda_servidor(pb);
    if (lan) manda_busca_lan();
    NPLOG("sceNpMatching2SearchRoom (%s)", amigo ? "perguntando ao amigo" : servidor ? "no servidor de partidas e na rede local" : "na rede local");
    ret(ctx, SCE_OK);
}
// (ctxId, const {u64 roomId; ...} *req, opt, u32 *reqId)
VT_HLE(sceNpMatching2JoinRoom) {
    le_par();
    const uint32_t r = arg(ctx, 1), opt = arg(ctx, 2), req = g_m2_req++;
    if (arg(ctx, 3)) wr32(arg(ctx, 3), req);
    uint64_t room = 0;
    if (r) std::memcpy(&room, ptr<void>(r), 8);
    std::vector<uint8_t> pe;
    {
        std::lock_guard<std::mutex> lk(g_sala_m);
        if (auto l = g_lan.find(room); l != g_lan.end()) { // sala da rede local: o JOIN vai direto ao dono
            g_par = Par{};
            g_par.ok = true, g_par.da_lan = true, g_par.ip = l->second.ip, g_par.port = l->second.port, g_par.token = l->second.token;
        } else if (auto it = g_remotas.find(room); it != g_remotas.end()) { // sala do servidor: o dono é o par
            const Remota &rm = it->second;
            g_par.ok = true, g_par.do_servidor = true, g_par.ip = rm.ip, g_par.port = rm.port, g_par.token = rm.token;
            pe = pacote_servidor(S_ENTRAR);
            put64(pe, room);
            pe.insert(pe.end(), reinterpret_cast<const uint8_t *>(&rm.ip), reinterpret_cast<const uint8_t *>(&rm.ip) + 4);
            put16(pe, rm.port);
        }
    }
    if (!pe.empty()) {
        net_marca_remoto(g_par.ip, g_par.port);
        manda_servidor(pe); // o servidor avisa o dono, que abre o NAT para nós
    }
    {
        std::lock_guard<std::mutex> lk(g_sala_m);
        g_entrada = Pendente{};
        g_entrada.ativo = true, g_entrada.ctx = arg(ctx, 0) & 0xFFFF, g_entrada.req = req;
        g_entrada.cb = opt ? rd32(opt) : 0, g_entrada.cbarg = opt ? rd32(opt + 4) : 0;
        g_entrada.sala.room = room;
        g_entrada.prazo = std::chrono::steady_clock::now() + std::chrono::milliseconds(g_par.ok ? (g_par.do_servidor ? 8000 : 6000) : 0);
    }
    NPLOG("sceNpMatching2JoinRoom(sala %016llx)", (unsigned long long)room);
    ret(ctx, SCE_OK);
}
VT_HLE(sceNpMatching2KickoutRoomMember) {
    m2_pedido(ctx, M2_EV_KICK, [](uint32_t area) { return area; });
    ret(ctx, SCE_OK);
}
VT_HLE(sceNpMatching2SetRoomDataInternal) {
    m2_pedido(ctx, M2_EV_SET_RDI, [](uint32_t area) { return area; });
    ret(ctx, SCE_OK);
}
VT_HLE(sceNpMatching2SetRoomDataExternal) {
    if (const uint32_t r = arg(ctx, 1)) {
        std::lock_guard<std::mutex> lk(g_sala_m);
        if (rd32(r + 0xc)) le_ints(rd32(r + 8), rd32(r + 0xc), g_sala.ints);
        if (rd32(r + 0x1c)) le_bins(rd32(r + 0x18), rd32(r + 0x1c), g_sala.bins);
    }
    m2_pedido(ctx, M2_EV_SET_RDE, [](uint32_t area) { return area; });
    ret(ctx, SCE_OK);
}
// (ctx, req {u64 *roomId; u32 roomIdNum; u16 *attrId; u32 attrIdNum}, opt, reqId) -> {RoomDataExternal *list; u32 num}
// (o SFxT pede os dados da sala escolhida antes de entrar; sem ela, "Não foi possível entrar no lobby")
VT_HLE(sceNpMatching2GetRoomDataExternalList) {
    std::vector<Sala> achadas;
    if (const uint32_t r = arg(ctx, 1)) {
        const uint32_t ids = rd32(r), n = std::min<uint32_t>(rd32(r + 4), 16);
        std::lock_guard<std::mutex> lk(g_sala_m);
        for (uint32_t i = 0; ids && i < n; i++) {
            uint64_t id;
            std::memcpy(&id, ptr<void>(ids + 8 * i), 8);
            auto it = g_vistas.find(id);
            if (it != g_vistas.end()) achadas.push_back(it->second);
            else if (g_sala.room == id) achadas.push_back(g_sala);
        }
    }
    NPLOG("sceNpMatching2GetRoomDataExternalList -> %u sala(s)", (unsigned)achadas.size());
    m2_pedido(ctx, M2_EV_GET_RDE, [achadas](uint32_t area) {
        uint32_t prox = 0, primeira = 0;
        for (size_t i = achadas.size(); i-- > 0;) { // monta de trás para frente para encadear next
            primeira = escreve_rde(area + 64 + 0xC00 * (uint32_t)i, achadas[i], prox);
            prox = primeira;
        }
        wr32(area + 0, primeira), wr32(area + 4, (uint32_t)achadas.size());
        return area;
    });
    ret(ctx, SCE_OK);
}
// (ctxId, pad, roomId u64 r2:r3, memberId, int *status, in_addr *addr, u16 *port): 2 = ativa
VT_HLE(sceNpMatching2SignalingGetConnectionStatus) {
    const uint16_t member = (uint16_t)arg(ctx, 4);
    const uint32_t st = arg(ctx, 5), ad = arg(ctx, 6), po = arg(ctx, 7);
    std::lock_guard<std::mutex> lk(g_sala_m);
    const bool ativa = g_lig.ativa && g_lig.member == member;
    if (st) wr32(st, ativa ? 2 : 0);
    if (ad) wr32(ad, ativa ? g_lig.ip : 0);
    // porta P2P do Vita (3658, ordem de rede), NÃO a UDP real: o anfitrião ao aceitar (0x816a6c46 -> 0x816a996e) faz
    // getpeername e procura o par no mapa pela chave {addr, sin_vport}; o mapa foi montado com {addr, esta porta}.
    // Diferentes = "par desconhecido" e o socket aceito é fechado na hora.
    if (po) *ptr<uint16_t>(po) = ativa ? (uint16_t)0x4a0e : 0; // htons(3658)
    ret(ctx, ativa ? SCE_OK : 0x80022b05u);
}
// (ctxId, pad, roomId u64 r2:r3, memberId, code, info*): 1 RTT (us), 2 banda, 3 NpId do par, 4/5 endereço {in_addr; u16 port},
// 6 perda de pacotes. Sem conexão com o membro: erro (o jogo trata como "sem ping").
VT_HLE(sceNpMatching2SignalingGetConnectionInfo) {
    const uint16_t member = (uint16_t)arg(ctx, 4);
    const int code = (int)arg(ctx, 5);
    const uint32_t info = arg(ctx, 6);
    std::lock_guard<std::mutex> lk(g_sala_m);
    if (!g_lig.ativa || g_lig.member != member || !info) return ret(ctx, 0x80022b05u);
    std::memset(ptr<void>(info), 0, 0x24);
    switch (code) {
    case 3: { // NpId do par (o SFxT copia 36 bytes no evento "estabelecida" e identifica o membro por ele)
        std::string id;
        for (const Sala *sl : {&g_sala, &g_entrada.sala})
            for (const Membro &x : sl->membros)
                if (id.empty() && x.member == member) id = x.id;
        std::memcpy(ptr<char>(info), id.data(), std::min<size_t>(16, id.size()));
        NPLOG("SignalingGetConnectionInfo: NpId do membro %u = %s", member, id.c_str());
        break;
    }
    case 1: wr32(info, g_lig.rtt_us); break;
    case 2: wr32(info, 1000000); break;
    case 4:
    case 5: wr32(info, g_lig.ip), *ptr<uint16_t>(info + 4) = (uint16_t)0x4a0e; break; // porta P2P (ver acima)
    default: break;
    }
    ret(ctx, SCE_OK);
}

} // namespace vt

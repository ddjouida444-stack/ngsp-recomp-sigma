// SceSystemGesture: os gestos de toque do Vita (toque simples, arrastar, segurar), montados aqui a partir dos dedos
// que o jogo lê com sceTouchPeek e entrega a sceSystemGestureUpdatePrimitiveTouchRecognizer. O SFxT só anda nos
// menus por estes eventos: sem eles o toque chega ao jogo e nada acontece.
//
// Layout conferido no eboot do SFxT (leitores em 0x8191eaaa e 0x8191ef3e):
//   SceSystemGestureTouchEvent: +0 id do evento, +4 estado (1 começo, 2 ativo, 3 fim), +8 tipo (1 toque,
//   2 arrastar, 4 segurar, 8 pinça, 16 giro), +0x10 hora (u64), +0x18 id do dedo (u16), e por tipo:
//     toque    +0x1a/+0x1c posição, +0x1e quantos toques (u8)
//     arrastar +0x1a/+0x1c início, +0x1e/+0x20 posição atual, +0x22/+0x24 deslocamento desde a última leitura
//     segurar  +0x1a/+0x1c onde apertou
//   O evento de dedo (GetPrimitiveTouchEventByPrimitiveID): o jogo só lê +0, o estado.
// Coordenadas nas unidades do painel (1920x1088 no frontal), como os dados do sceTouch.
#include "vitart.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

namespace vt {

constexpr uint32_t SCE_OK = 0;

namespace {

enum { COMECO = 1, ATIVO = 2, FIM = 3 };
enum { T_TOQUE = 1, T_ARRASTAR = 2, T_SEGURAR = 4 };

struct Dedo {
    uint16_t pid = 0;
    int estado = COMECO;
    int16_t x0 = 0, y0 = 0, x = 0, y = 0, xant = 0, yant = 0;
    uint64_t t0 = 0;
    bool mexeu = false; // passou do limite: deixa de ser toque e vira arrasto
};

struct Evento {
    uint32_t id, estado, tipo;
    uint16_t pid;
    int16_t a, b, c, d, e, f;
};

struct Reconhecedor {
    uint32_t tipo = 0;
    int16_t rx = 0, ry = 0, rw = 0, rh = 0;
    std::vector<Evento> eventos;          // os da última atualização
    std::map<uint16_t, uint32_t> ativos;  // dedo -> id do gesto em andamento (arrastar, segurar)
    std::vector<Evento> pendentes;        // fim do toque, entregue na atualização seguinte (modo começo+fim)
};

std::mutex g_m;
std::map<uint8_t, Dedo> g_dedos;          // pelo id do relatório do sceTouch
std::map<uint16_t, Dedo> g_terminados;    // dedos que saíram nesta atualização
std::map<uint32_t, Reconhecedor> g_rec;   // pelo endereço do reconhecedor no jogo
uint16_t g_prox_pid = 1;
uint32_t g_prox_evento = 1;
uint64_t g_agora = 0;

constexpr int LIMITE_MOVER = 48;            // unidades do painel (~24 px na tela do Vita)
constexpr uint64_t SEGURAR_US = 500000, TOQUE_MAX_US = 800000;

uint64_t agora_us() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool log_gestos() {
    static const bool on = [] { const char *e = getenv("VITART_GESTO_LOG"); return e && *e == '1'; }();
    return on;
}

// estado do toque simples: 3 (padrão, só o fim ao soltar), 1 (só o começo) ou 13 (começo ao soltar e fim depois)
int modo_toque() {
    static const int m = [] { const char *e = getenv("VITART_GESTO_TOQUE"); return e && *e ? std::atoi(e) : 3; }();
    return m;
}

bool dentro(const Reconhecedor &r, int x, int y) {
    if (r.rw <= 0 || r.rh <= 0) return true;
    return x >= r.rx && x < r.rx + r.rw && y >= r.ry && y < r.ry + r.rh;
}

void le_retangulo(Reconhecedor &r, uint32_t p) {
    if (!p) { r.rx = r.ry = r.rw = r.rh = 0; return; }
    const int16_t *s = ptr<int16_t>(p);
    r.rx = s[0], r.ry = s[1], r.rw = s[2], r.rh = s[3];
}

Evento novo(uint32_t id, uint32_t estado, uint32_t tipo, const Dedo &d) {
    Evento e{id, estado, tipo, d.pid, 0, 0, 0, 0, 0, 0};
    switch (tipo) {
        case T_TOQUE: e.a = d.x0, e.b = d.y0; break;
        case T_ARRASTAR: e.a = d.x0, e.b = d.y0, e.c = d.x, e.d = d.y, e.e = (int16_t)(d.x - d.xant), e.f = (int16_t)(d.y - d.yant); break;
        case T_SEGURAR: e.a = d.x0, e.b = d.y0; break;
    }
    return e;
}

void atualiza(uint32_t addr, Reconhecedor &r) {
    r.eventos.swap(r.pendentes);
    r.pendentes.clear();
    auto um_dedo = [&](const Dedo &d, bool saiu) {
        if (log_gestos() && (saiu || d.estado == COMECO))
            logf("vitart: gesto 0x%08x tipo %u: dedo %u %s em (%d,%d), retângulo (%d,%d %dx%d)%s", addr, r.tipo, d.pid,
                 saiu ? "saiu" : "entrou", d.x0, d.y0, r.rx, r.ry, r.rw, r.rh, dentro(r, d.x0, d.y0) ? "" : " FORA");
        if (!dentro(r, d.x0, d.y0)) return;
        auto at = r.ativos.find(d.pid);
        switch (r.tipo) {
            case T_TOQUE:
                if (saiu && !d.mexeu && g_agora - d.t0 <= TOQUE_MAX_US) {
                    const uint32_t id = g_prox_evento++;
                    const int m = modo_toque();
                    if (m == 13) {
                        r.eventos.push_back(novo(id, COMECO, T_TOQUE, d));
                        r.pendentes.push_back(novo(id, FIM, T_TOQUE, d));
                    } else r.eventos.push_back(novo(id, m == 1 ? COMECO : FIM, T_TOQUE, d));
                }
                break;
            case T_ARRASTAR:
                // começa no encostar, sem limite de movimento: o SFxT trata arrasto parado como toque nos menus
                if (at == r.ativos.end()) {
                    if (!saiu) {
                        const uint32_t id = g_prox_evento++;
                        r.ativos[d.pid] = id;
                        r.eventos.push_back(novo(id, COMECO, T_ARRASTAR, d));
                    }
                } else {
                    r.eventos.push_back(novo(at->second, saiu ? FIM : ATIVO, T_ARRASTAR, d));
                    if (saiu) r.ativos.erase(at);
                }
                break;
            case T_SEGURAR:
                if (at == r.ativos.end()) {
                    if (!saiu && !d.mexeu && g_agora - d.t0 >= SEGURAR_US) {
                        const uint32_t id = g_prox_evento++;
                        r.ativos[d.pid] = id;
                        r.eventos.push_back(novo(id, COMECO, T_SEGURAR, d));
                    }
                } else if (saiu || d.mexeu) {
                    r.eventos.push_back(novo(at->second, FIM, T_SEGURAR, d));
                    r.ativos.erase(at);
                } else r.eventos.push_back(novo(at->second, ATIVO, T_SEGURAR, d));
                break;
        }
    };
    for (auto &[id, d] : g_dedos) um_dedo(d, false);
    for (auto &[pid, d] : g_terminados) um_dedo(d, true);
    if (log_gestos())
        for (const Evento &e : r.eventos)
            logf("vitart: gesto 0x%08x: tipo %u estado %u id %u dedo %u (%d,%d) (%d,%d)", addr, e.tipo, e.estado, e.id, e.pid,
                 e.a, e.b, e.c, e.d);
}

void escreve_evento(uint32_t out, const Evento &e) {
    std::memset(ptr<void>(out), 0, 0x40);
    wr32(out + 0, e.id), wr32(out + 4, e.estado), wr32(out + 8, e.tipo);
    wr64(out + 0x10, g_agora);
    *ptr<uint16_t>(out + 0x18) = e.pid;
    int16_t *s = ptr<int16_t>(out + 0x1a);
    s[0] = e.a, s[1] = e.b;
    if (e.tipo == T_TOQUE) *ptr<uint8_t>(out + 0x1e) = 1;
    else s[2] = e.c, s[3] = e.d, s[4] = e.e, s[5] = e.f;
}

constexpr uint32_t ERRO_ARG = 0x80553001u; // valor genérico de erro: o jogo só compara com zero

} // namespace

VT_HLE(sceSystemGestureInitializePrimitiveTouchRecognizer) {
    const std::lock_guard<std::mutex> l(g_m);
    g_dedos.clear(), g_terminados.clear();
    ret(ctx, SCE_OK);
}
VT_HLE(sceSystemGestureFinalizePrimitiveTouchRecognizer) { ret(ctx, SCE_OK); }
VT_HLE(sceSystemGestureResetPrimitiveTouchRecognizer) {
    const std::lock_guard<std::mutex> l(g_m);
    g_dedos.clear(), g_terminados.clear();
    ret(ctx, SCE_OK);
}

// (const SceTouchData *frente, const SceTouchData *verso): só o painel frontal vira gesto
VT_HLE(sceSystemGestureUpdatePrimitiveTouchRecognizer) {
    const std::lock_guard<std::mutex> l(g_m);
    g_agora = agora_us();
    g_terminados.clear();
    const uint32_t frente = arg(ctx, 0);
    std::map<uint8_t, bool> vistos;
    if (log_gestos()) {
        static uint32_t chamadas = 0, ultimo_n = 99;
        const uint32_t n = frente ? rd32(frente + 12) : 0;
        if (chamadas++ % 600 == 0 || n != ultimo_n)
            logf("vitart: gesto: dedos %u (chamada %u, frente 0x%08x, verso 0x%08x)", n, chamadas, frente, arg(ctx, 1));
        ultimo_n = n;
    }
    if (frente) {
        const uint32_t n = std::min<uint32_t>(rd32(frente + 12), 8);
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t r = frente + 16 + 16 * i;
            const uint8_t id = *ptr<uint8_t>(r);
            const int16_t x = (int16_t)*ptr<uint16_t>(r + 2), y = (int16_t)*ptr<uint16_t>(r + 4);
            vistos[id] = true;
            auto it = g_dedos.find(id);
            if (it == g_dedos.end()) {
                Dedo d;
                d.pid = g_prox_pid++;
                if (!g_prox_pid) g_prox_pid = 1;
                d.estado = COMECO, d.x0 = d.x = d.xant = x, d.y0 = d.y = d.yant = y, d.t0 = g_agora;
                g_dedos[id] = d;
            } else {
                Dedo &d = it->second;
                d.estado = ATIVO, d.xant = d.x, d.yant = d.y, d.x = x, d.y = y;
                if (std::abs(x - d.x0) > LIMITE_MOVER || std::abs(y - d.y0) > LIMITE_MOVER) d.mexeu = true;
            }
        }
    }
    for (auto it = g_dedos.begin(); it != g_dedos.end();)
        if (!vistos.count(it->first)) {
            it->second.estado = FIM, it->second.xant = it->second.x, it->second.yant = it->second.y;
            g_terminados[it->second.pid] = it->second;
            it = g_dedos.erase(it);
        } else ++it;
    ret(ctx, SCE_OK);
}

// (SceSystemGestureTouchRecognizer *r, tipo, porta, const Rectangle *ret, const Parameter *param)
VT_HLE(sceSystemGestureCreateTouchRecognizer) {
    const std::lock_guard<std::mutex> l(g_m);
    const uint32_t addr = arg(ctx, 0);
    if (!addr) return ret(ctx, ERRO_ARG);
    Reconhecedor r;
    r.tipo = arg(ctx, 1);
    le_retangulo(r, arg(ctx, 3));
    g_rec[addr] = std::move(r);
    if (log_gestos())
        logf("vitart: gesto: reconhecedor 0x%08x tipo %u porta %u retângulo (%d,%d %dx%d) parâmetro 0x%08x", addr, arg(ctx, 1),
             arg(ctx, 2), g_rec[addr].rx, g_rec[addr].ry, g_rec[addr].rw, g_rec[addr].rh, arg(ctx, 4));
    ret(ctx, SCE_OK);
}
VT_HLE(sceSystemGestureUpdateTouchRecognizerRectangle) {
    const std::lock_guard<std::mutex> l(g_m);
    auto it = g_rec.find(arg(ctx, 0));
    if (it == g_rec.end()) return ret(ctx, ERRO_ARG);
    le_retangulo(it->second, arg(ctx, 1));
    if (log_gestos())
        logf("vitart: gesto: reconhecedor 0x%08x retângulo (%d,%d %dx%d)", it->first, it->second.rx, it->second.ry, it->second.rw, it->second.rh);
    ret(ctx, SCE_OK);
}
VT_HLE(sceSystemGestureResetTouchRecognizer) {
    const std::lock_guard<std::mutex> l(g_m);
    auto it = g_rec.find(arg(ctx, 0));
    if (it != g_rec.end()) it->second.eventos.clear(), it->second.pendentes.clear(), it->second.ativos.clear();
    ret(ctx, SCE_OK);
}
VT_HLE(sceSystemGestureUpdateTouchRecognizer) {
    const std::lock_guard<std::mutex> l(g_m);
    auto it = g_rec.find(arg(ctx, 0));
    if (it == g_rec.end()) return ret(ctx, ERRO_ARG);
    atualiza(it->first, it->second);
    ret(ctx, SCE_OK);
}
VT_HLE(sceSystemGestureGetTouchEventsCount) {
    const std::lock_guard<std::mutex> l(g_m);
    auto it = g_rec.find(arg(ctx, 0));
    ret(ctx, it == g_rec.end() ? 0 : (uint32_t)it->second.eventos.size());
}
// (r, índice, SceSystemGestureTouchEvent *out)
VT_HLE(sceSystemGestureGetTouchEventByIndex) {
    const std::lock_guard<std::mutex> l(g_m);
    auto it = g_rec.find(arg(ctx, 0));
    const uint32_t i = arg(ctx, 1), out = arg(ctx, 2);
    if (it == g_rec.end() || !out || i >= it->second.eventos.size()) return ret(ctx, ERRO_ARG);
    escreve_evento(out, it->second.eventos[i]);
    ret(ctx, SCE_OK);
}
// (r, SceSystemGestureTouchEvent *buf, capacidade, SceUInt32 *quantos)
VT_HLE(sceSystemGestureGetTouchEvents) {
    const std::lock_guard<std::mutex> l(g_m);
    auto it = g_rec.find(arg(ctx, 0));
    const uint32_t buf = arg(ctx, 1), cap = arg(ctx, 2), qn = arg(ctx, 3);
    uint32_t n = 0;
    if (it != g_rec.end() && buf)
        for (; n < cap && n < it->second.eventos.size(); n++) escreve_evento(buf + 0x40 * n, it->second.eventos[n]);
    if (qn) wr32(qn, n);
    ret(ctx, SCE_OK);
}
// (id do dedo, SceSystemGesturePrimitiveTouchEvent *out): +0 estado, +4 id, +6/+8 onde apertou, +0xa/+0xc agora
VT_HLE(sceSystemGestureGetPrimitiveTouchEventByPrimitiveID) {
    const std::lock_guard<std::mutex> l(g_m);
    const uint16_t pid = (uint16_t)arg(ctx, 0);
    const uint32_t out = arg(ctx, 1);
    const Dedo *d = nullptr;
    for (auto &[id, x] : g_dedos) if (x.pid == pid) d = &x;
    if (!d) { auto t = g_terminados.find(pid); if (t != g_terminados.end()) d = &t->second; }
    if (!d || !out) return ret(ctx, ERRO_ARG);
    std::memset(ptr<void>(out), 0, 0x20);
    wr32(out, (uint32_t)d->estado);
    *ptr<uint16_t>(out + 4) = d->pid;
    int16_t *s = ptr<int16_t>(out + 6);
    s[0] = d->x0, s[1] = d->y0, s[2] = d->x, s[3] = d->y;
    ret(ctx, SCE_OK);
}

} // namespace vt

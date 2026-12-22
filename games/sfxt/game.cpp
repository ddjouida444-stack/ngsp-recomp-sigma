// o Street Fighter X Tekken respondendo ao runtime (game.h). Por enquanto só o básico: nada de packs,
// mods, opções nem QTE, que eram coisa do GoW.
#include "game.h"
#ifdef _WIN32
#include <windows.h>
#else
#include "plat.h"
#endif

#include <algorithm>
#include <map>
#include <mutex>
#include <vector>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>
#include <cstdio>
#include <cstring>
#include <string>

#include "gxm_vk.h"
#include "vitart.h"
#include "gxm_overlay.h"
#include "trophy_banner.h"
#include "menu_opcoes.h"

namespace gvk::vkb {
int upscale_mode();
float upscale_sharpness();
void set_upscale(int modo, float nitidez);
}

namespace vt {

int game_id() { return 1; }
const char *game_tag() { return "sfxt"; }
const char *game_audio_prefix() { return ""; }
const wchar_t *game_window_title() { return L"Street Fighter X Tekken"; }

// botões do Vita: select 0x1, start 0x8, cima 0x10, direita 0x20, baixo 0x40, esquerda 0x80, L 0x100, R 0x200,
// triângulo 0x1000, círculo 0x2000, cruz 0x4000, quadrado 0x8000. Socos em cima (U I O), chutes embaixo (J K L).
uint32_t game_keyboard_buttons(KeyDown down) {
    const struct { int vk; uint32_t bit; } map[] = {
        {'U', 0x8000}, {'I', 0x1000}, {'O', 0x200},  {'J', 0x4000}, {'K', 0x2000}, {'L', 0x100},
        {VK_UP, 0x10}, {VK_RIGHT, 0x20}, {VK_DOWN, 0x40}, {VK_LEFT, 0x80},
        {VK_RETURN, 0x8}, {VK_ESCAPE, 0x8}, {VK_BACK, 0x1}, {VK_TAB, 0x1},
    };
    uint32_t b = 0;
    for (auto &m : map)
        if (down(m.vk)) b |= m.bit;
    return b;
}

const char *game_default_controls() {
    return "[teclado]\n"
           "quadrado = U\n"
           "triangulo = I\n"
           "r = O\n"
           "cruz = J\n"
           "circulo = K\n"
           "l = L\n"
           "cima = UP\n"
           "direita = RIGHT\n"
           "baixo = DOWN\n"
           "esquerda = LEFT\n"
           "start = RETURN, ESCAPE\n"
           "select = BACK, TAB\n";
}

bool game_wad_has_body(uint16_t, const std::string &) { return false; }
// Opções gráficas: vitart_options.ini (resolucao=1..4 vezes a do Vita, ampliacao=fsr|desativada|pixel, nitidez=0..100)
// e, no PC, F5/F6 baixam/sobem a resolução interna, F7 troca a ampliação e F8 a nitidez (aviso no canto da tela).
std::string ini_str(const char *key, const char *def);
void sfxt_prepara_dlc(); // dlc.cpp
#ifdef __ANDROID__
void sfxt_blinda_aviso(); // dlc.cpp: reinjeta o aviso anti-reupload no Menu Principal
#endif
static void aviso(const std::string &texto) {
    gvk::TrophyBanner t;
    t.name = texto;
    t.detail = "Opções gráficas";
    t.sound = "-"; // sem som
    gvk::ovl::trophy_push(t);
}
static std::string descreve() {
    static const char *modos[] = {"sem ampliação", "pixel", "FSR"};
    const uint32_t s = gvk::render_scale();
    char b[128];
    std::snprintf(b, sizeof b, "Resolução %ux (%ux%u) · %s · nitidez %d%%", s, 960 * s, 544 * s, modos[gvk::vkb::upscale_mode()],
                  (int)(gvk::vkb::upscale_sharpness() * 100 + 0.5f));
    return b;
}
// pedido do menu do celular (jni.cpp): aplicado no próximo quadro, na thread que desenha
static std::atomic<int> g_pedido_escala{0}, g_pedido_ampliacao{-1};
void pedir_graficos(int escala, int ampliacao) { g_pedido_ampliacao = ampliacao, g_pedido_escala = escala; }
// Opções > "Gráficos" (o item "Versão" do jogo, renomeado na tradução): o caso da janela de versão começa com um
// swprintf (0x812a1bce); a volta dele (lr 0x812a1bd3) diz que o jogador escolheu o item.
static void vigia_versao(arc_ctx *ctx, uint32_t) {
    if ((ctx->r[14] | 1u) == 0x812a1bd3u) vt::menu::abrir_do_jogo();
}
static const bool g_vigia_versao = (vt::watch_import(vigia_versao), true);
// Limitador de quadros do jogo (sub_816fa026): gira em sceKernelDelayThread(0) até passar o alvo em +0x44e0
// (float, 1/60 s); alvo 0 = sem espera. O objeto é o r4 no sceKernelDelayThread do próprio limitador (volta 0x816fa105).
// No host o sceKernelDelayThread(0) volta na hora: o limitador fazia ~3,6 milhões de chamadas por segundo e deixava um
// núcleo a 100% o tempo todo (medido no PC; no celular é o que esquenta). Aqui cada volta dele dorme 250 us, e o alvo
// fica 2 ms abaixo de 1/60 s (game_options_tick): quem dá o ritmo exato é a espera do vblank (wait_frame, hle_sys.cpp),
// que dorme até o prazo. VITART_SFXT_GIRA=1 deixa o laço como o jogo fez (comparação).
static std::atomic<uint32_t> g_obj_quadro{0};
static const bool g_limitador_original = getenv("VITART_SFXT_GIRA") != nullptr;
void loga_cadeia(arc_ctx *ctx, const char *onde); // hle_np.cpp
static void vigia_quadro(arc_ctx *ctx, uint32_t) {
    if ((ctx->r[14] | 1u) != 0x816fa105u) return;
    g_obj_quadro = ctx->r[4];
    // VITART_SFXT_CADEIA_QUADRO=1 (diagnóstico): de onde o limitador é chamado (o laço principal), a cada 600 quadros
    static const bool cadeia = getenv("VITART_SFXT_CADEIA_QUADRO") != nullptr;
    static uint32_t ultimo = 0;
    if (cadeia && vt::present_count() / 600 != ultimo) {
        ultimo = vt::present_count() / 600;
        char onde[48];
        std::snprintf(onde, sizeof onde, "limitador (quadro %u, contexto %d)", vt::present_count(), vt::contexto_controles());
        loga_cadeia(ctx, onde);
        // o laço principal (sub_81702ad8, push {r4, lr}): o lr dele na pilha volta em 0x81702b2b; o r4 (this) fica logo antes
        for (uint32_t o = 0; o < 0x400; o += 4)
            if (rd32(ctx->r[13] + o) == 0x81702b2bu) {
                const uint32_t app = rd32(ctx->r[13] + o - 4), vt = rd32(app);
                // sub_81702d8e (push {r4, r5, r6, lr}): o lr dele (0x81702b2b) está em o; o r4 dele, 12 bytes antes
                const uint32_t q = rd32(ctx->r[13] + o - 12), qv = q ? rd32(q) : 0;
                if (qv) logf("vitart: laço: quadro %08x vtable %08x: 0x24=%08x 0x20=%08x", q, qv, rd32(qv + 0x24), rd32(qv + 0x20));
                const uint32_t x = q ? rd32(q + 0xc) : 0, xv = x ? rd32(x) : 0;
                if (xv) logf("vitart: laço: X %08x vtable %08x: 0x08=%08x 0x10=%08x 0x14=%08x", x, xv, rd32(xv + 8), rd32(xv + 0x10), rd32(xv + 0x14));
                const uint32_t ger = rd32(app + 4), gv = ger ? rd32(ger) : 0;
                if (gv) logf("vitart: laço: gerenciador %08x vtable %08x: 0x14=%08x 0x18=%08x 0x1c=%08x", ger, gv, rd32(gv + 0x14),
                             rd32(gv + 0x18), rd32(gv + 0x1c));
                logf("vitart: laço: app %08x vtable %08x: 0x14=%08x 0x18=%08x 0x1c=%08x 0x28=%08x 0xa8=%08x", app, vt, rd32(vt + 0x14),
                     rd32(vt + 0x18), rd32(vt + 0x1c), rd32(vt + 0x28), rd32(vt + 0xa8));
                break;
            }
    }
    if (!g_limitador_original && ctx->r[0] == 0) std::this_thread::sleep_for(std::chrono::microseconds(250));
}
static const bool g_vigia_quadro = (vt::watch_import(vigia_quadro), true);

// Limite de 30 FPS nativo (menu "Limite de FPS"): a luta do SFxT conta o tempo por passo de lógica, então desenhar a 30
// deixava o jogo na metade da velocidade. O quadro do jogo (sub_81702d8e, objeto 0x81d7bca8) faz, nesta ordem: entrega o
// quadro anterior e espera o limitador; vt[0x5c]/vt[0x60] -> sub_817043f0(info); lê a entrada (sub_816fc872; se houve
// evento, vt[0x38](3, evento)); ATUALIZA a lógica (X->vt[0x14] = sub_8100190a, X = [0x81d7bca8+0xc]); e desenha (máquina
// de estados em +0xc0). Em 30, depois da atualização original, este gancho repete a leitura da entrada e a atualização
// (a mesma amostra do controle não cria "apertou agora" de novo: um golpe não sai dobrado) e o desenho fica um só; a
// espera do vblank vira duas (hle_sys.cpp). Resultado: 30 quadros na tela e 60 passos de jogo por segundo.
extern std::atomic<int> g_limite_fps; // hle_sys.cpp
bool limite_30_por_pulo();            // hle_sys.cpp: em 30 o padrão é o pulo de desenho, e aqui tudo fica como em 60
static bool trinta_antigo() { return g_limite_fps.load() == 30 && !limite_30_por_pulo(); }
static std::atomic<vt::Thread *> g_t_update{nullptr}, g_t_main{nullptr};
static thread_local bool g_na_segunda = false;
static std::atomic<uint32_t> g_passos{0};
static std::atomic<uint32_t> g_arvore{0}, g_arvore_extra{0};
static std::atomic<int> g_arvore_pedidos{0};
// A luta NÃO anda em sub_8100190a: anda num job (sub_81036852) que a thread 'Job Main' roda 1x por quadro (achado pelo
// contador de quadros da luta, 0x81d38d60, escrito só pela Job Main; scripts/teste-velocidade.sh mede pelo relógio do
// round). O gancho principal calcula quantos passos extras o tempo real pede; o do job os roda ali mesmo, em seguida.
// sub_8104050c(this, s0 = passo em segundos): a atualização da luta (passo em ponto fixo x65536 em this+0x36fc, depois
// todos os subsistemas, entre eles sub_81037412 que chama o job sub_81036852). Chamada por ponteiro: o gancho serve.
constexpr uint32_t kPassoLuta = 0x81037413u;
static std::atomic<int> g_job_extras{0};
static std::atomic<uint32_t> g_jobs{0}, g_jobs_extras{0};
static void job_luta_gancho(arc_ctx *ctx, void (*orig)(arc_ctx *)) {
    const uint32_t a0 = ctx->r[0], a1 = ctx->r[1], a2 = ctx->r[2], a3 = ctx->r[3], r15 = ctx->r[15], sp = ctx->r[13];
    const uint64_t d0 = ctx->d[0]; // s0 = o passo de tempo (float)
    orig(ctx);
    g_jobs++;
    if (static uint32_t visto = 0; visto < 3) { // o passo que o jogo passa (log 3 vezes)
        float p;
        std::memcpy(&p, &d0, 4);
        logf("vitart: passo da luta: s0 = %g s (this 0x%08x)", p, a0), visto++;
    }
    if (g_na_segunda || !trinta_antigo()) return;
    int n = g_job_extras.exchange(0);
    n = n < 0 ? 0 : n > 3 ? 3 : n;
    if (!n) return;
    const uint32_t ret = ctx->r[0];
    g_na_segunda = true;
    for (int k = 0; k < n; k++) ctx->d[0] = d0, call_guest(ctx, kPassoLuta, {a0, a1, a2, a3}), g_jobs_extras++;
    g_na_segunda = false;
    ctx->r[0] = ret, ctx->r[13] = sp, ctx->r[15] = r15;
}
static void atualizacao_gancho(arc_ctx *ctx, void (*orig)(arc_ctx *)) {
    const uint32_t x = ctx->r[0];
    orig(ctx);
    g_passos++;
    if (!g_t_main.load()) g_t_main = vt::current();
    if (static const bool busca = getenv("VITART_SFXT_BUSCA") != nullptr; busca && !g_na_segunda) {
        // diagnóstico: contador/relógio da luta. Na luta, a cada 60 chamadas desta função (60 = 1 s no modo 60):
        // etapa 0 copia a memória, 1..3 filtram quem mudou ±60 (ou ±1.0) de novo
        static uint32_t n = 0;
        static int etapa = -1;
        if (vt::contexto_controles() == 2 && etapa < 4) {
            if (++n % 60 == 0 && n >= 600) {
                const uint32_t c = vt::busca_contador(++etapa, 60); // começa 10 s depois da luta abrir
#ifdef _WIN32
                if (etapa == 4 && c) vt::watch_set(c, 4, 6); // quem escreve o contador (função, thread e pilha)
#endif
            }
        }
    }
    if (static bool uma = false; !uma && getenv("VITART_SFXT_VT_QUADRO")) { // diagnóstico: o que o quadro chama em X+4
        uma = true;
        uint32_t o = x;
        for (int k = 0; k < 6 && o; k++) { // a cadeia de repasse obj->[obj+4]
            const uint32_t vt = rd32(o);
            logf("vitart: quadro: nível %d obj 0x%08x vt 0x%08x: [8] 0x%08x [0x10] 0x%08x [0x14] 0x%08x", k, o, vt, rd32(vt + 8),
                 rd32(vt + 0x10), rd32(vt + 0x14));
            o = rd32(o + 4);
        }
    }
    if (g_na_segunda || !trinta_antigo()) return;
    // Quantos passos de 1/60 s o tempo real pede desde o quadro anterior: 2 a 30 quadros/s, 3 a 20, até 4 por quadro
    // (o aparelho que não segura nem 30 continuava em câmera lenta com 2 fixos). Uma pausa longa (carregamento) não
    // vira rajada: acima de 250 ms o saldo zera.
    using clk = std::chrono::steady_clock;
    static clk::time_point ultimo = clk::now();
    static double saldo = 0;
    const clk::time_point agora = clk::now();
    const double dt = std::chrono::duration<double>(agora - ultimo).count();
    ultimo = agora;
    if (dt > 0.25) saldo = 0;
    else saldo += dt * 60.0 - 1.0; // o passo original deste quadro já foi
    int extras = (int)saldo;
    extras = extras < 0 ? 0 : extras > 3 ? 3 : extras;
    saldo -= extras;
    g_job_extras += extras; // o job da luta roda estes a mais (job_luta_gancho)
    static const bool arvore = getenv("VITART_SFXT_ARVORE") != nullptr;
    if (arvore) {
        g_arvore_pedidos += extras;
        extras = 0; // o passo extra é o da árvore de tarefas (arvore_gancho), não o de sub_8100190a
    }
    if (saldo > 1.0) saldo = 1.0; // o que passar do teto se perde (não acumula atraso)
    const uint32_t r0 = ctx->r[0], r15 = ctx->r[15], sp = ctx->r[13];
    constexpr uint32_t Q = 0x81d7bca8u;
    const uint32_t qv = rd32(Q);
    g_na_segunda = true;
    ctx->r[13] = (sp - 0x40u) & ~7u; // a estrutura do sub_817043f0 fica abaixo do sp do guest, fora das chamadas
    const uint32_t info = ctx->r[13];
    for (int k = 0; k < extras; k++) {
        const uint32_t a = call_guest(ctx, rd32(qv + 0x5c), {Q}), b = call_guest(ctx, rd32(qv + 0x60), {Q});
        wr32(info + 0, 0), wr32(info + 4, 0), wr32(info + 8, a), wr32(info + 12, b);
        call_guest(ctx, 0x817043f1u, {info});
        if (const uint32_t ev = call_guest(ctx, 0x816fc873u, {})) call_guest(ctx, rd32(qv + 0x38), {Q, 3, ev});
        call_guest(ctx, 0x8100190bu, {x});
        g_passos++;
    }
    g_na_segunda = false;
    ctx->r[13] = sp, ctx->r[0] = r0, ctx->r[15] = r15;
    // no modo 30, sempre no log: passos de lógica e quadros na tela por segundo (60 passos = velocidade certa)
    static auto t0 = clk::now();
    static uint32_t p0 = 0, q0 = 0;
    if (agora - t0 >= std::chrono::seconds(10)) {
        const double sec = std::chrono::duration<double>(agora - t0).count();
        static uint32_t j0 = 0, e0 = 0;
        static uint32_t a0 = 0, x0 = 0;
        logf("vitart: 30 FPS: %.1f passos de lógica/s, %.1f quadros/s; árvore %.1f/s (+%.1f extras/s)", (g_passos - p0) / sec,
             (vt::present_count() - q0) / sec, (g_arvore - a0) / sec, (g_arvore_extra - x0) / sec);
        a0 = g_arvore, x0 = g_arvore_extra;
        t0 = agora, p0 = g_passos, q0 = vt::present_count(), j0 = g_jobs, e0 = g_jobs_extras;
    }
}
// VITART_SFXT_CONTA=end1,end2,... (diagnóstico, até 4): chamadas/s de cada função (chamada por ponteiro) na luta
static uint32_t g_conta_end[4];
static std::atomic<uint32_t> g_conta_n[4];
template <int K>
static void conta_gancho(arc_ctx *ctx, void (*orig)(arc_ctx *)) {
    orig(ctx);
    if (vt::contexto_controles() != 2) return;
    g_conta_n[K]++;
    if (K != 0) return;
    static auto t0 = std::chrono::steady_clock::now();
    if (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10)) return;
    t0 = std::chrono::steady_clock::now();
    std::string r;
    for (int i = 0; i < 4 && g_conta_end[i]; i++) {
        char b[48];
        std::snprintf(b, sizeof b, "  0x%08x %.1f/s", g_conta_end[i], g_conta_n[i].exchange(0) / 10.0);
        r += b;
    }
    logf("vitart: conta:%s (quadro %u)", r.c_str(), vt::present_count());
}
// Jobs em execução agora (gancho leve no executor sub_8195a560) e o fim do último: o passo extra da árvore de tarefas
// só roda com a fila de jobs vazia (a rodada anterior da luta terminou).
static std::atomic<int> g_jobs_rodando{0};
static std::atomic<int64_t> g_job_fim_us{0};
static int64_t agora_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static void jobs_diag(arc_ctx *ctx, void (*orig)(arc_ctx *));
static void executor_gancho(arc_ctx *ctx, void (*orig)(arc_ctx *)) {
    static const bool diag = getenv("VITART_SFXT_JOBS") != nullptr;
    g_jobs_rodando++;
    if (diag) jobs_diag(ctx, orig);
    else orig(ctx);
    g_job_fim_us = agora_us();
    g_jobs_rodando--;
}
// O passo extra no modo 30 (VITART_SFXT_ARVORE=1): o laço da aplicação chama this->vt[0x14] = sub_816febb4, que
// sincroniza com a thread de desenho e depois roda X->vt[0x18] = a árvore de tarefas (onde a luta põe os jobs na fila).
// Repetir sub_816febb4 inteira trava (a sincronização é com o desenho, 1x por quadro); aqui só a árvore, com a fila vazia.
static void arvore_gancho(arc_ctx *ctx, void (*orig)(arc_ctx *)) {
    const uint32_t app = ctx->r[0];
    orig(ctx);
    const uint32_t sp = ctx->r[13], r15 = ctx->r[15]; // depois da original: o retorno certo está em r15
    g_arvore++;
    int n = g_arvore_pedidos.exchange(0);
    if (!trinta_antigo() || n <= 0) return;
    n = n > 3 ? 3 : n;
    const uint32_t ret = ctx->r[0];
    for (int k = 0; k < n; k++) {
        // a rodada de jobs da anterior terminou: ninguém rodando e o último acabou há 300 us (limite 30 ms)
        const int64_t t0 = agora_us();
        while (agora_us() - t0 < 30000 && (g_jobs_rodando.load() > 0 || agora_us() - g_job_fim_us.load() < 300))
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        const uint32_t x = call_guest(ctx, rd32(rd32(app) + 0x24), {app});
        call_guest(ctx, rd32(rd32(x) + 0x18), {x});
        g_arvore_extra++;
    }
    ctx->r[0] = ret, ctx->r[13] = sp, ctx->r[15] = r15;
}
// VITART_SFXT_JOBS=1 (diagnóstico): todo job passa pelo executor sub_8195a560 (x = [[job+0x10]]; chama x->[0x10](x->[0xc]),
// um trampolim de ponteiro de membro com o descritor [0] função/deslocamento na vtable, [4] ajuste (bit 0 = virtual), [8] objeto).
// Na luta: chamadas e tempo total por função de destino a cada 10 s (os 14 mais pesados), com a thread.
static void jobs_diag(arc_ctx *ctx, void (*orig)(arc_ctx *)) {
    const uint32_t job = ctx->r[0];
    const uint32_t x = rd32(rd32(ctx->r[0] + 0x10));
    uint32_t alvo = 0;
    if (x) {
        const uint32_t dsc = rd32(x + 0xc), f = rd32(dsc), adj = rd32(dsc + 4), obj = rd32(dsc + 8);
        alvo = (adj & 1) ? rd32(rd32(obj + ((int32_t)adj >> 1)) + f) : f;
    }
    const auto ti = std::chrono::steady_clock::now();
    orig(ctx);
    if (vt::contexto_controles() != 2) return;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ti).count();
#ifdef _WIN32
    // VITART_SFXT_JOBS=2: vigia de escrita no 1º job do passo do personagem (0x81037413) na luta: quem o põe na fila
    static const bool vigia = std::atoi(getenv("VITART_SFXT_JOBS")) == 2;
    static std::atomic<int> visto{0};
    if (vigia && alvo == 0x81037413u && ++visto == 200) {
        logf("vitart: jobs: vigiando o job 0x%08x (x 0x%08x)", job, x);
        vt::watch_set(job, 0x20, 12);
    }
#endif
    vt::Thread *t = vt::current();
    struct Soma { uint32_t n = 0; double ms = 0; std::string th; };
    static std::mutex m;
    static std::map<uint32_t, Soma> conta;
    static auto t0 = std::chrono::steady_clock::now();
    const std::lock_guard<std::mutex> l(m);
    Soma &so = conta[alvo];
    so.n++, so.ms += ms;
    if (t && so.th.find(t->name) == std::string::npos) so.th += (so.th.empty() ? "" : ",") + t->name;
    if (std::chrono::steady_clock::now() - t0 >= std::chrono::seconds(10)) {
        t0 = std::chrono::steady_clock::now();
        std::vector<std::pair<double, uint32_t>> v;
        for (auto &[a, c] : conta) v.push_back({c.ms, a});
        std::sort(v.rbegin(), v.rend());
        for (size_t i = 0; i < v.size() && i < 14; i++)
            logf("vitart: jobs: 0x%08x  %5u vezes  %8.1f ms  %s", v[i].second, conta[v[i].second].n, v[i].first, conta[v[i].second].th.c_str());
        logf("vitart: jobs: %zu destinos, quadro %u", conta.size(), vt::present_count());
        conta.clear();
    }
}
// VITART_SFXT_ESPERA=1 (diagnóstico): a função em VITART_SFXT_GANCHO (padrão sub_817a3d80; precisa ser chamada por
// ponteiro): chamadas/s, tempo e thread na luta. VITART_SFXT_ESPERA=2: no modo 30 chama de novo logo depois (passo extra).
static uint32_t g_gancho_teste = 0x817a3d81u;
static void espera_diag(arc_ctx *ctx, void (*orig)(arc_ctx *)) {
    const uint32_t a0 = ctx->r[0], a1 = ctx->r[1], a2 = ctx->r[2], a3 = ctx->r[3], sp = ctx->r[13], r15 = ctx->r[15];
    const uint64_t d0 = ctx->d[0];
    const auto ti = std::chrono::steady_clock::now();
    orig(ctx);
    static std::atomic<uint32_t> n{0};
    static std::atomic<double> soma{0};
    static auto t0 = std::chrono::steady_clock::now();
    n++, soma = soma + std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ti).count();
    static const int modo = std::atoi(getenv("VITART_SFXT_ESPERA"));
    static thread_local bool dentro = false;
    if (modo == 2 && !dentro && trinta_antigo() && vt::contexto_controles() == 2) {
        const uint32_t ret = ctx->r[0];
        dentro = true;
        ctx->d[0] = d0;
        call_guest(ctx, g_gancho_teste, {a0, a1, a2, a3});
        dentro = false;
        ctx->r[0] = ret, ctx->r[13] = sp, ctx->r[15] = r15;
    }
    if (std::chrono::steady_clock::now() - t0 >= std::chrono::seconds(10) && vt::contexto_controles() == 2) {
        vt::Thread *t = vt::current();
        logf("vitart: espera 0x%08x: %.1f chamadas/s, %.2f ms cada, thread '%s', this 0x%08x, quadro %u", g_gancho_teste, n / 10.0, n ? soma / n : 0.0,
             t ? t->name.c_str() : "?", a0, vt::present_count());
        n = 0, soma = 0, t0 = std::chrono::steady_clock::now();
    }
}
// VITART_SFXT_AMOSTRA=1 (diagnóstico): a cada 1 ms, em que HLE estão a thread principal e a 'Update_under' (e de onde
// chamaram), só na luta; histograma no log a cada 10 s. Mostra quem espera quem no quadro.
static void amostra_threads(arc_ctx *, uint32_t) {
    static const bool on = getenv("VITART_SFXT_AMOSTRA") != nullptr;
    if (!on || g_t_update.load()) return;
    vt::Thread *t = vt::current();
    if (!t || t->name != "Update_under") return;
    g_t_update = t;
    std::thread([] {
        std::map<std::string, int> h[2];
        auto t0 = std::chrono::steady_clock::now();
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (vt::contexto_controles() != 2) continue;
            vt::Thread *ts[2] = {g_t_main.load(), g_t_update.load()};
            for (int k = 0; k < 2; k++) {
                if (!ts[k]) continue;
                const char *n = ts[k]->in_hle.load();
                // a pilha da principal quando espera (as primeiras vezes): quem espera o quê
                static int pilhas = 0;
                if (k == 0 && n && !std::strcmp(n, "sceKernelWaitLwCond") && pilhas < 6) {
                    pilhas++;
                    std::string r;
                    for (uint32_t i = 0, sp = ts[k]->ctx.r[13]; i < 160 && r.size() < 260; i++) {
                        const uint32_t w = rd32(sp + 4 * i);
                        if ((w & 1) && w >= 0x81000000u && w < 0x81c00000u) {
                            char c[12];
                            std::snprintf(c, sizeof c, " %08x", w);
                            r += c;
                        }
                    }
                    logf("vitart: amostra: principal em WaitLwCond lr=%08x; pilha:%s", ts[k]->hle_lr.load(), r.c_str());
                }
                char b[96];
                std::snprintf(b, sizeof b, "%s lr=%08x", n ? n : "(código do jogo)", n ? ts[k]->hle_lr.load() : 0u);
                h[k][b]++;
            }
            if (std::chrono::steady_clock::now() - t0 >= std::chrono::seconds(10)) {
                t0 = std::chrono::steady_clock::now();
                for (int k = 0; k < 2; k++) {
                    std::vector<std::pair<int, std::string>> v;
                    for (auto &[s, c] : h[k]) v.push_back({c, s});
                    std::sort(v.rbegin(), v.rend());
                    for (size_t i = 0; i < v.size() && i < 6; i++)
                        logf("vitart: amostra %s: %5d  %s", k ? "Update_under" : "principal", v[i].first, v[i].second.c_str());
                    h[k].clear();
                }
            }
        }
    }).detach();
}
static const bool g_amostra = (vt::watch_import(amostra_threads), true);
// VITART_SFXT_CADEIA_QUADRO=1: também de onde o jogo lê o controle (lógica) e começa cena (desenho), na luta
static void vigia_passos(arc_ctx *ctx, uint32_t stub) {
    static const bool on = getenv("VITART_SFXT_CADEIA_QUADRO") != nullptr;
    if (!on || vt::contexto_controles() != 2 || (stub != 0x81bd4570u && stub != 0x81bd4a10u)) return;
    static uint32_t ultimo[2] = {0, 0};
    const int k = stub == 0x81bd4570u ? 0 : 1;
    if (vt::present_count() / 300 == ultimo[k]) return;
    ultimo[k] = vt::present_count() / 300;
    loga_cadeia(ctx, k == 0 ? "leitura do controle" : "começo de cena");
}
static const bool g_vigia_passos = (vt::watch_import(vigia_passos), true);
// VITART_SFXT_CENAS=1 (diagnóstico): nomes comparados pelo memcmp (stub 0x81bd5bd0) dentro de 0x81a8e620, a busca
// num std::map<string,...> que o jogo usa com os nomes de cena ("VersusCharaSelect" em 0x813ec1ba)
static void vigia_cenas(arc_ctx *ctx, uint32_t stub) {
    static const bool on = getenv("VITART_SFXT_CENAS") != nullptr;
    if (!on || stub != 0x81bd5bd0u) return;
    const uint32_t lr = ctx->r[14] & ~1u;
    if (lr < 0x81a8e620u || lr >= 0x81a8e800u) return;
    const uint32_t n = std::min<uint32_t>(ctx->r[2], 48);
    std::string a(ptr<char>(ctx->r[0]), n), b(ptr<char>(ctx->r[1]), n);
    static std::string ultimo;
    if (a + "|" + b == ultimo) return;
    ultimo = a + "|" + b;
    logf("vitart: cena: memcmp('%s', '%s') lr=%08x quadro %u", a.c_str(), b.c_str(), lr, vt::present_count());
}
static const bool g_vigia_cenas = (vt::watch_import(vigia_cenas), true);
// Pós-efeitos do jogo (conferido no código): o passe de CONTORNO (cel shading, desenhador 0x81792db0) e o de DOF
// (0x81792fcc) rodam todo quadro, chamados por ponteiro de método; os dois saem se [contexto+0x178] for 0. O contorno
// ainda confere um interruptor: parâmetros em [[contexto+0x178]+4]+0xC0 (0x81792216), +0 liga, +4 variante
// (técnica EdgeDetect* pela tabela 0x81ca1ee0), +8.. cor. No Vita os parâmetros vêm prontos (variante 3, cor ~0,9) e só
// o interruptor fica em 0: o shader de contorno (g_vEdge_PS) nunca era desenhado. Ligado, ele desenha 1x por quadro.
static std::atomic<bool> g_contorno_forcado{false};
static void contorno_gancho(arc_ctx *ctx, void (*orig)(arc_ctx *)) {
    if (const uint32_t obj = rd32(ctx->r[1] + 0x178)) {
        const uint32_t p = rd32(obj + 4) + 0xC0;
        // VITART_SFXT_CONTORNO=alterna (teste): ligado só nos quadros ímpares, para comparar quadros vizinhos
        static const char *teste = getenv("VITART_SFXT_CONTORNO");
        if (teste && !std::strcmp(teste, "alterna")) wr32(p, (vt::present_count() & 1) ? 1 : 0);
        else if (g_contorno_forcado) wr32(p, 0), g_contorno_forcado = false; // o contorno do menu agora é o do pós
    }
    orig(ctx);
}
// VITART_SFXT_POSFX=1 (diagnóstico): chamadas de cada desenhador e o objeto em [contexto+0x178]
template <int K>
static void posfx_diag(arc_ctx *ctx, void (*orig)(arc_ctx *)) {
    static std::atomic<uint64_t> chamadas{0};
    const uint32_t obj = rd32(ctx->r[1] + 0x178);
    if (K == 0) contorno_gancho(ctx, orig);
    else orig(ctx);
    const uint64_t c = ++chamadas;
    if (c <= 2 || c % 600 == 0)
        logf("vitart: pós-efeito %s: %llu chamadas; contexto 0x%08x obj 0x%08x%s", K == 0 ? "contorno" : "DOF",
             (unsigned long long)c, ctx->r[1], obj,
             K == 0 && obj ? (rd32(rd32(obj + 4) + 0xC0) ? " (ligado)" : " (desligado)") : "");
}
// VITART_SFXT_DOF=pula_alterna (teste): o desenhador do DOF só roda nos quadros pares; ímpares sem DOF
static void dof_teste(arc_ctx *ctx, void (*orig)(arc_ctx *)) {
    if (vt::present_count() & 1) {
        ctx->r[15] = ctx->r[14]; // pular = voltar como a função voltaria (o código gerado confere o retorno)
        return;
    }
    orig(ctx);
}
static const bool g_posfx = [] {
    if (getenv("VITART_SFXT_DOF")) vt::guest_hook(0x81792fcdu, dof_teste);
    if (getenv("VITART_SFXT_POSFX")) vt::guest_hook(0x81792db1u, posfx_diag<0>), vt::guest_hook(0x81792fcdu, posfx_diag<1>);
    else vt::guest_hook(0x81792db1u, contorno_gancho);
    vt::guest_hook(0x8100190bu, atualizacao_gancho); // limite de 30 FPS nativo (lógica duas vezes por quadro)
    if (const char *c = getenv("VITART_SFXT_CONTA")) {
        static void (*const fs[4])(arc_ctx *, void (*)(arc_ctx *)) = {conta_gancho<0>, conta_gancho<1>, conta_gancho<2>, conta_gancho<3>};
        for (int i = 0; i < 4 && *c; i++) {
            char *fim;
            g_conta_end[i] = (uint32_t)std::strtoul(c, &fim, 0) | 1u;
            vt::guest_hook(g_conta_end[i], fs[i]);
            c = *fim == ',' ? fim + 1 : fim;
        }
    }
    if (getenv("VITART_SFXT_ARVORE") || getenv("VITART_SFXT_JOBS")) vt::guest_hook(0x8195a561u, executor_gancho); // só nos testes
    if (getenv("VITART_SFXT_ARVORE")) vt::guest_hook(0x816febb5u, arvore_gancho);
    if (getenv("VITART_SFXT_ESPERA")) {
        if (const char *g = getenv("VITART_SFXT_GANCHO")) g_gancho_teste = (uint32_t)std::strtoul(g, nullptr, 0) | 1u;
        vt::guest_hook(g_gancho_teste, espera_diag);
    }
    if (getenv("VITART_SFXT_JOB_EXTRA")) vt::guest_hook(kPassoLuta, job_luta_gancho); // TRAVA a luta (dependências do job)
    return true;
}();

void display_set_turbo(bool on); // hle_sys.cpp

// VITART_SFXT_INSTANTANEO="q1,q2,...": grava o segmento de dados do eboot (0x81d01000, 0x27bc90 B) nos quadros dados,
// para achar por diferença o campo que diz a cena (menu / seleção / luta)
static void instantaneos() {
    static std::vector<uint32_t> quadros = [] {
        std::vector<uint32_t> v;
        const char *e = getenv("VITART_SFXT_INSTANTANEO");
        while (e && *e) {
            v.push_back((uint32_t)std::strtoul(e, nullptr, 10));
            e = std::strchr(e, ',');
            if (e) e++;
        }
        return v;
    }();
    if (quadros.empty()) return;
    const uint32_t q = vt::present_count();
    for (auto it = quadros.begin(); it != quadros.end(); ++it)
        if (q >= *it) {
            char nome[64];
            std::snprintf(nome, sizeof nome, "instantaneo_%05u.bin", *it);
            vt::commit_range(0x81d01000u, 0x27bc90); // E/S do host sobre memória do guest: páginas confirmadas antes
            if (FILE *f = std::fopen(nome, "wb")) {
                const size_t w = std::fwrite(ptr<void>(0x81d01000u), 1, 0x27bc90, f);
                if (w != 0x27bc90) logf("vitart: instantâneo: só %zu bytes gravados", w);
                std::fclose(f);
            }
            logf("vitart: instantâneo do quadro %u em %s", q, nome);
            quadros.erase(it);
            break;
        }
}

// Contexto dos controles de toque: o perfilador do jogo mantém em .bss uma tabela estática de rótulos
// "<Tarefa> : Update/Render" (entradas de 0x88 B a partir de 0x81f5c2e8, limpas quando a tarefa acaba). Conferido por
// diferença de memória entre cenas: menus = MenuWndImplOption, seleção de personagem = CharaSelect, tela VS = Versus +
// Battle, luta = Battle (TrophyViewer sempre). CharaSelect -> seleção, Battle -> luta, o resto -> menu.
static void contexto_controles_tick() {
    static uint32_t n = 0;
    if (n++ % 6) return;
    constexpr uint32_t BASE = 0x81f5c2e8u - 8 * 0x88u, PASSO = 0x88u, ENTRADAS = 48;
    bool sel = false, luta = false;
    for (uint32_t i = 0; i < ENTRADAS; i++) {
        const char *s = ptr<char>(BASE + i * PASSO);
        if (!s[0]) continue;
        if (!std::strncmp(s, "CharaSelect : ", 14)) sel = true;
        else if (!std::strncmp(s, "Battle : ", 9)) luta = true;
    }
    const int c = sel ? 1 : luta ? 2 : 0;
    if (c != vt::contexto_controles()) {
        static const char *nomes[] = {"menu", "seleção de personagem", "luta"};
        logf("vitart: controles de toque: contexto %s (quadro %u)", nomes[c], vt::present_count());
        vt::set_contexto_controles(c);
    }
}

void game_options_tick() {
    instantaneos();
    contexto_controles_tick();
    // Registro das DLCs: o gerenciador (*0x81d3ddd4, estado em +4) anda um passo por quadro, ~3 quadros por pacote;
    // com as 245 DLCs eram 12 s a 60 FPS. No estado 1 (registrando) os quadros saem sem esperar o vblank.
    {
        static bool turbo = false;
        const uint32_t o = rd32(0x81d3ddd4u);
        const bool agora = o && rd32(o + 4) == 1;
        if (agora != turbo) {
            static uint32_t alvo_salvo = 0;
            const uint32_t q = g_obj_quadro.load();
            if (q && agora) alvo_salvo = rd32(q + 0x44e0), wr32(q + 0x44e0, 0);
            if (q && !agora && alvo_salvo) wr32(q + 0x44e0, alvo_salvo), alvo_salvo = 0;
            display_set_turbo(turbo = agora);
            logf("vitart: DLC: registro %s (limitador 0x%08x)", agora ? "acelerado" : "terminado", q);
        }
    }
    // Telas com modelos 3D de menu (roupa e cor da seleção de personagem, ...) pedem ao limitador 1/30 s por quadro;
    // aqui o alvo fica em no máximo 1/60 s menos 2 ms (VITART_SFXT_30FPS=1 deixa como o jogo pede): o limitador dorme
    // em passos de 250 us (vigia_quadro) e passaria do prazo; o ritmo de 60 fica com a espera do vblank. O jogo mede o
    // dt real com mínimo de 1/60, então sair antes não acelera nada. Cada valor novo vai ao log.
    {
        static const bool original = getenv("VITART_SFXT_30FPS") != nullptr;
        static uint32_t visto = 0;
        const uint32_t q = g_obj_quadro.load();
        const uint32_t o = rd32(0x81d3ddd4u);
        if (q && !(o && rd32(o + 4) == 1)) {
            uint32_t bits = rd32(q + 0x44e0);
            float alvo;
            std::memcpy(&alvo, &bits, 4);
            // limite de 30 (atualizacao_gancho): o limitador do próprio jogo espera 1/30 s em todo quadro (1 ms antes, para a
            // espera do vblank acertar o prazo); o motor já usa esse alvo nas telas com modelos 3D
            const bool trinta = trinta_antigo(); // no pulo de desenho (padrão) o alvo é o de 60
            // VITART_SFXT_ALVO_TESTE=<segundos> (teste): o quadro do modo 30 mais longo, como num aparelho que não segura 30
    static const float alvo_teste = getenv("VITART_SFXT_ALVO_TESTE") ? (float)std::atof(getenv("VITART_SFXT_ALVO_TESTE")) : 0.f;
    const float meu = trinta ? (alvo_teste > 0 ? alvo_teste : 1.0f / 30.0f - 0.001f) : g_limitador_original ? 1.0f / 60.0f : 1.0f / 60.0f - 0.002f;
            const bool troca = !original && (trinta ? std::fabs(alvo - meu) > 1e-5f : alvo > meu * 1.001f);
            if (bits != visto) logf("vitart: limitador: o jogo pede %.4f s por quadro%s", alvo,
                                    troca ? (trinta ? " -> 1/30" : g_limitador_original ? " -> 1/60" : " -> 1/60 - 2 ms") : ""), visto = bits;
            if (troca) {
                const float s = meu;
                std::memcpy(&bits, &s, 4);
                wr32(q + 0x44e0, bits);
                visto = bits;
            }
        }
    }
    // VITART_DBG_DLC_ESTADO=1: transições do estado do gerenciador de DLC do jogo (objeto em *0x81d3ddd4, campo +4;
    // 3 = "não pôde ser carregado direito", ID_DLG_DLC_0001)
    if (static const bool dbg = getenv("VITART_DBG_DLC_ESTADO") != nullptr; dbg) {
        static uint32_t antes = 0xFFFFFFFFu;
        const uint32_t o = rd32(0x81d3ddd4u);
        const uint32_t e = o ? rd32(o + 4) : 0xFFFFFFFEu;
        if (e != antes) logf("vitart: DLC: estado do gerenciador %d -> %d (objeto 0x%08x)", (int)antes, (int)e, o);
        if (e != antes && o && rd32(o + 0x44)) { // lista de arquivos conferidos (registros de 28 bytes, std::string em +4)
            const uint32_t b = rd32(o + 0x44), f = rd32(o + 0x48);
            for (uint32_t r = b, k = 0; r < f && k < 6; r += 28, k++) {
                const uint32_t cap = rd32(r + 0x18), n = rd32(r + 0x14);
                const uint32_t sp = cap >= 16 ? rd32(r + 4) : r + 4;
                logf("vitart: DLC:   arquivo %u: %.*s (campo0 %08x)", k, (int)std::min<uint32_t>(n, 200), ptr<char>(sp), rd32(r));
            }
            logf("vitart: DLC:   %u arquivos, índice atual %u, erro +0x34 = %u", (f - b) / 28, rd32(o + 0x3c), rd32(o + 0x34));
        }
#ifdef _WIN32
        if (e == 1 && antes != 1 && getenv("VITART_DBG_DLC_VIGIA")) watch_set(o + (uint32_t)strtoul(getenv("VITART_DBG_DLC_VIGIA"), nullptr, 16), 4);
#endif
        antes = e;
    }
    static bool lido = false;
    if (!lido) {
        lido = true;
        sfxt_prepara_dlc(); // pacotes de DLC em <dados>/addcont0 (dlc.cpp), antes de o jogo procurar
#ifdef __ANDROID__
        sfxt_blinda_aviso(); // reinjeta o aviso no Menu Principal mesmo se trocarem o ENG.eaf (dlc.cpp)
#endif
        vt::menu::aplica_salvas(); // contador de FPS do menu de opções
        const int r = std::atoi(ini_str("resolucao", "0").c_str());
        if (r >= 1 && r <= 4) gvk::set_render_scale((uint32_t)r);
    }
    if (const int e = g_pedido_escala.exchange(0)) {
        gvk::set_render_scale((uint32_t)e);
        const int a = g_pedido_ampliacao.exchange(-1);
        if (a >= 0) gvk::vkb::set_upscale(a, gvk::vkb::upscale_sharpness());
    }
#ifdef _WIN32
    static bool antes[4] = {};
    const int teclas[4] = {VK_F5, VK_F6, VK_F7, VK_F8};
    for (int i = 0; i < 4; i++) {
        const bool agora = (GetAsyncKeyState(teclas[i]) & 0x8000) != 0 && GetForegroundWindow() != nullptr;
        if (agora && !antes[i]) {
            const uint32_t s = gvk::render_scale();
            if (i == 0 && s > 1) gvk::set_render_scale(s - 1);
            if (i == 1 && s < 4) gvk::set_render_scale(s + 1);
            if (i == 2) gvk::vkb::set_upscale((gvk::vkb::upscale_mode() + 1) % 3, gvk::vkb::upscale_sharpness());
            if (i == 3) {
                float n = gvk::vkb::upscale_sharpness() + 0.25f;
                gvk::vkb::set_upscale(gvk::vkb::upscale_mode(), n > 1.01f ? 0.f : n);
            }
            aviso(descreve());
        }
        antes[i] = agora;
    }
#endif
}
void enemy_hp_draw(uint32_t) {}
bool game_in_gameplay() { return false; }
uint32_t game_qte_auto(uint8_t &, uint8_t &) { return 0; }

std::string renderer_choice() {
    const char *r = getenv("VITART_RENDERER");
    return r ? r : "vulkan";
}

} // namespace vt

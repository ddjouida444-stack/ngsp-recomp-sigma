// aqui é só o porteiro: manda tudo pro Vulkan ou pro DX11 (detalhes em docs/renderizadores.md)
#include "gxm_vk.h"
#include "trophy_banner.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

namespace vt {
void logf(const char *fmt, ...); // core.cpp
std::string ini_str(const char *key, const char *def);
void ini_set(const char *key, const std::string &value);
}

namespace gvk {
namespace vkb {
#include "gxm_api.inc"
}
namespace dx11 {
#include "gxm_api.inc"
}

namespace {
Backend g_backend = Backend::vulkan;
std::string g_want = "auto";
} // namespace

void select_backend(const char *name) { g_want = name && *name ? name : "auto"; }
Backend backend() { return g_backend; }
const char *backend_name() { return g_backend == Backend::d3d11 ? "Direct3D 11" : "Vulkan"; }

#ifdef __ANDROID__
// no celular é Vulkan e pronto
bool init(bool validation, bool window) {
    g_backend = Backend::vulkan;
    return vkb::init(validation, window);
}
#define TO(f, ...) vkb::f(__VA_ARGS__)
#else
// tenta o Vulkan primeiro; se o PC torcer o nariz, vai de DX11 mesmo
bool init(bool validation, bool window) {
    if (g_want != "d3d11") {
        if (LoadLibraryA("vulkan-1.dll")) {
            g_backend = Backend::vulkan;
            if (vkb::init(validation, window)) return true;
            if (g_want == "vulkan") return false;
            vt::logf("vitart: Vulkan não iniciou (%s); usando o Direct3D 11", vkb::last_error());
        } else {
            if (g_want == "vulkan") return false;
            vt::logf("vitart: sem driver Vulkan (vulkan-1.dll); usando o Direct3D 11");
        }
    }
    g_backend = Backend::d3d11;
    return dx11::init(validation, window);
}

// daqui pra baixo é tudo repasse, nada de emocionante
#define TO(f, ...) (g_backend == Backend::d3d11 ? dx11::f(__VA_ARGS__) : vkb::f(__VA_ARGS__))
#endif

bool vertex_format_ok(uint32_t fmt, uint32_t comps) { return TO(vertex_format_ok, fmt, comps); }
bool present(uint32_t addr) { return TO(present, addr); }
bool window_closed() { return TO(window_closed); }
bool window_rect(int &x, int &y, int &w, int &h) { return TO(window_rect, x, y, w, h); }
bool pointer(float &nx, float &ny) { return TO(pointer, nx, ny); }
bool has_focus() { return TO(has_focus); }
void notify(const std::string &text) { TO(notify, text); }
bool is_target(uint32_t addr) { return TO(is_target, addr); }
bool is_depth(uint32_t addr) { return TO(is_depth, addr); }
void begin_scene(uint32_t color_addr, uint8_t stencil) { TO(begin_scene, color_addr, stencil); }
void shutdown() { TO(shutdown); }
uint32_t render_scale() { return TO(render_scale); }
uint32_t auto_render_scale() { return TO(auto_render_scale); }
bool set_render_scale(uint32_t s) { return TO(set_render_scale, s); }
float aspect_widen() { return TO(aspect_widen); }
bool set_aspect_widen(float w) { return TO(set_aspect_widen, w); }
void set_fps_counter(bool on) { TO(set_fps_counter, on); }
void draw_enemy_bars(uint32_t color_addr, const EnemyBar *bars, uint32_t n) { TO(draw_enemy_bars, color_addr, bars, n); }
uint32_t measured_fps() { return TO(measured_fps); }
void set_borderless(bool on) { TO(set_borderless, on); }
void set_vsync(bool on, bool fifo) { TO(set_vsync, on, fifo); }
uint32_t last_frame_depth_writes() { return TO(last_frame_depth_writes); }
void set_post_bypass(bool on) { TO(set_post_bypass, on); }
void post_stats(uint32_t out[6]) { TO(post_stats, out); }
void post_focus_values(float out[4]) { TO(post_focus_values, out); }
void set_video_frame(const uint8_t *rgba, uint32_t w, uint32_t h) { TO(set_video_frame, rgba, w, h); }
void notify_trophy(const TrophyBanner &t) { TO(notify_trophy, t); }
bool is_borderless() { return TO(is_borderless); }
bool draw(const Draw &d) { return TO(draw, d); }
void end_frame() { TO(end_frame); }
bool read_target(uint32_t addr, std::vector<uint8_t> &rgba, uint32_t &w, uint32_t &h) { return TO(read_target, addr, rgba, w, h); }
std::vector<uint32_t> targets() { return TO(targets); }
const char *last_error() { return TO(last_error); }
const std::vector<float> &debug_vs_output() { return TO(debug_vs_output); }
Stats take_stats() { return TO(take_stats); }
Stats peek_stats() { return TO(peek_stats); }

// ---------------------------------------------------------------- proporção da imagem na tela
namespace {
const char *const kPropIds[kPropN] = {"original", "tela", "18:9", "19.5:9", "20:9", "21:9", "4:3", "esticar", "preencher"};
std::atomic<float> g_tela_aspect{0.f}; // largura / altura da tela (do último present)
std::atomic<int> g_prop{-1};
std::mutex g_area_m;
// última área: a imagem ocupa [ax, ax+aw] x [ay, ay+ah] da tela (fração) e mostra [c0x, c1x] x [c0y, c1y] do jogo
float g_ax = 0, g_ay = 0, g_aw = 1, g_ah = 1, g_c0x = 0, g_c0y = 0, g_c1x = 1, g_c1y = 1;
} // namespace

int proporcao() {
    int p = g_prop.load();
    if (p < 0) {
        const std::string v = vt::ini_str("proporcao", "original");
        p = kPropOriginal;
        for (int i = 0; i < kPropN; i++)
            if (v == kPropIds[i]) p = i;
        g_prop = p;
    }
    return p;
}
void set_proporcao(int p) {
    p = ((p % kPropN) + kPropN) % kPropN;
    g_prop = p;
    vt::ini_set("proporcao", kPropIds[p]);
}
const char *proporcao_nome(int p) {
    static const char *const nomes[kPropN] = {"Original", "Tela do aparelho", "18:9", "19,5:9", "20:9", "21:9", "4:3", "Esticada", "Preencher"};
    return p >= 0 && p < kPropN ? nomes[p] : nomes[0];
}

void area_de_apresentacao(uint32_t sw, uint32_t sh, uint32_t iw, uint32_t ih, int32_t dst[4], float corte[4]) {
    const double W = sw ? sw : 1, H = sh ? sh : 1, ia = ih ? (double)iw / ih : 1.0;
    g_tela_aspect = (float)(W / H);
    double dw = W, dh = H, c0x = 0, c0y = 0, c1x = 1, c1y = 1;
    const int p = proporcao();
    if (p == kPropPreencher) { // a tela toda sem distorcer: corta o que sobra da imagem
        const double ta = W / H;
        if (ta > ia) { const double f = ia / ta; c0y = (1 - f) / 2, c1y = 1 - c0y; }
        else { const double f = ta / ia; c0x = (1 - f) / 2, c1x = 1 - c0x; }
    } else if (p != kPropEsticar) { // a maior caixa centrada na proporção escolhida
        const double ta = p == kProp43 ? 4.0 / 3.0 : ia; // nas nativas a imagem já vem na largura certa
        dw = W, dh = W / ta;
        if (dh > H) dh = H, dw = H * ta;
    }
    const int32_t iw32 = (int32_t)std::lround(dw), ih32 = (int32_t)std::lround(dh);
    dst[0] = ((int32_t)W - iw32) / 2, dst[1] = ((int32_t)H - ih32) / 2, dst[2] = iw32, dst[3] = ih32;
    corte[0] = (float)c0x, corte[1] = (float)c0y, corte[2] = (float)c1x, corte[3] = (float)c1y;
    const std::lock_guard<std::mutex> l(g_area_m);
    g_ax = (float)(dst[0] / W), g_ay = (float)(dst[1] / H), g_aw = (float)(dst[2] / W), g_ah = (float)(dst[3] / H);
    g_c0x = corte[0], g_c0y = corte[1], g_c1x = corte[2], g_c1y = corte[3];
}

float widen_desejado(bool luta) {
    const int p = proporcao();
    if (!luta || p < kPropTela || p > kProp21) return 1.f;
    const float alvo = p == kPropTela ? g_tela_aspect.load() : p == kProp18 ? 2.f : p == kProp195 ? 19.5f / 9.f
                                                                 : p == kProp20 ? 20.f / 9.f : 21.f / 9.f;
    if (!(alvo > 0)) return 1.f;
    const float w = alvo / (960.f / 544.f);
    return w < 1.f ? 1.f : w > 2.f ? 2.f : w; // tela mais estreita que o Vita: o original
}

bool tela_para_jogo(float &nx, float &ny) {
    const std::lock_guard<std::mutex> l(g_area_m);
    if (g_aw <= 0 || g_ah <= 0) return false;
    const float u = (nx - g_ax) / g_aw, v = (ny - g_ay) / g_ah;
    if (u < 0 || u > 1 || v < 0 || v > 1) return false;
    nx = g_c0x + u * (g_c1x - g_c0x), ny = g_c0y + v * (g_c1y - g_c0y);
    return true;
}

} // namespace gvk

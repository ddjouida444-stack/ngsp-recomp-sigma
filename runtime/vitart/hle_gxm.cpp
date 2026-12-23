// HLE do sceGxm para o vitart: camada de ESTADO. Objetos (contexto, shader patcher, programas,
// render targets, sync objects) existem como blocos na memória do guest (para o jogo guardar
// ponteiros válidos) com o estado no host. Ainda não desenha: grava o que cada cena pede e
// conclui as notificações na hora, para o jogo seguir o laço. O renderizador Vulkan entra aqui.
#include "vitart.h"
#include "menu_opcoes.h"
#include "trophy_banner.h"
#include "gxm_tex.h"
#include "gxm_texto.h"
#include "gxm_vk.h"
#include "gxm_window.h"
#include "pbr.h"
#include "video_hd.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO_WARNINGS
#include "stb_image.h"

#include <algorithm>
#ifdef VITART_HAS_SPIRV_TOOLS
#include "spirv-tools/libspirv.hpp"
#include "spirv-tools/optimizer.hpp"
#endif
#include <array>
#include <cmath>
#include <cstring>
#include <cerrno>
#include <iterator>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <deque>
#include <map>
#include <set>
#include <cctype>
#include <memory>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#ifdef __ANDROID__
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace vt {
std::string mods_dir_for(const std::string &psarc_name); // hle_io.cpp: pasta dos mods
void io_resumo(); // hle_io.cpp: sceIoOpen dos últimos 10 s e arquivos que não existem

constexpr uint32_t SCE_OK = 0;
constexpr uint32_t GXM_ERROR_INVALID_POINTER = 0x805B0009u;
constexpr uint32_t GXM_ERROR_INVALID_VALUE = 0x805B0004u;

// ------------------------------------------------------------------ objetos
struct VertexProgram {
    uint32_t program = 0; // SceGxmProgram* no guest
    std::vector<uint8_t> attributes, streams;
    uint32_t attr_count = 0, stream_count = 0;
};
struct FragmentProgram {
    uint32_t program = 0, vertex_program = 0, output_format = 0, msaa = 0;
    std::vector<uint8_t> blend;
};
struct DrawCall {
    uint32_t prim, index_type, index_data, index_count, vprog, fprog;
};
struct Scene {
    uint32_t render_target = 0, color_surface = 0, depth_surface = 0;
    std::vector<DrawCall> draws;
};
struct Context {
    uint32_t vertex_ring = 0, vertex_ring_size = 0, vertex_ring_pos = 0;
    uint32_t fragment_ring = 0, fragment_ring_size = 0, fragment_ring_pos = 0;
    uint32_t vprog = 0, fprog = 0;
    uint32_t streams[16] = {};
    uint32_t textures[16] = {};
    uint32_t tex_data[16][4] = {};
    bool tex_snap[16] = {};
    uint32_t vuniform = 0, funiform = 0;
    uint32_t vub[16] = {}, fub[16] = {}; // último default uniform buffer reservado
    uint32_t viewport_r[6] = {}, viewport_s[6] = {}; // argumentos crus (ABI de float ainda a confirmar)
    uint32_t depth_func = 7, depth_write = 1, cull = 0, two_sided = 0;
    uint32_t back_depth_func = 7, back_depth_write = 1; // valem com two_sided ligado
    gvk::Stencil stencil_front, stencil_back; // estado de stencil por face (frente/verso)
    bool front_frag_enable = true, viewport_enable = true;
    uint32_t clip_mode = 0, clip[4] = {};
    bool in_scene = false;
    bool pular = false; // cena de um quadro pulado (limite de 30 por pulo): os desenhos dela não vão à GPU
    Scene scene;
};

static std::mutex g_gxm_mutex;
static std::unordered_map<uint32_t, std::shared_ptr<Context>> g_contexts;
static std::unordered_map<uint32_t, std::shared_ptr<VertexProgram>> g_vprogs;
static std::unordered_map<uint32_t, std::shared_ptr<FragmentProgram>> g_fprogs;
static std::unordered_map<uint32_t, uint32_t> g_program_ids; // id -> SceGxmProgram*
static std::unordered_map<std::string, uint32_t> g_vprog_cache, g_fprog_cache;
static std::unordered_map<uint32_t, uint32_t> g_id_of_program;

static uint32_t new_object(uint32_t size, const char *what) {
    const uint32_t a = galloc(Pool::kernel, size, 16, what);
    if (!a)
        fatal("sem memória para objeto GXM %s", what);
    std::memset(ptr<uint8_t>(a), 0, size);
    return a;
}

static std::shared_ptr<Context> context_of(uint32_t h) {
    const std::lock_guard<std::mutex> lock(g_gxm_mutex);
    auto it = g_contexts.find(h);
    return it == g_contexts.end() ? nullptr : it->second;
}

// ------------------------------------------------------- estatística de quadros
static std::atomic<uint64_t> g_scenes{ 0 }, g_draws{ 0 }, g_frames{ 0 };
static auto g_last_report = std::chrono::steady_clock::now();
static uint64_t g_last_frames = 0;

static void report_frame() {
    const uint64_t f = ++g_frames;
    const auto now = std::chrono::steady_clock::now();
    const double dt = std::chrono::duration<double>(now - g_last_report).count();
    if (dt >= 5.0) {
        if (log_detalhado()) logf("vitart: gxm: %llu quadros (%.1f/s), %llu cenas, %llu desenhos no total", (unsigned long long)f,
            (f - g_last_frames) / dt, (unsigned long long)g_scenes.load(), (unsigned long long)g_draws.load());
        g_last_report = now;
        g_last_frames = f;
    }
}

// ============================================================ captura (diagnóstico)
// VITART_DUMP_FRAME=N e VITART_DUMP_DIR=dir: no N-ésimo quadro enviado, grava os descritores de
// textura usados nos desenhos (textures.txt) e a memória do jogo, para decodificar fora.
static uint32_t g_dump_frame = 0;
static std::string g_dump_dir;
static std::atomic<uint32_t> g_submitted{ 0 };
static thread_local bool g_dq_pular = false; // a thread de exibição entrega agora um quadro pulado (limite de 30 por pulo)
// Limite de 30 FPS por pulo (limite_30_por_pulo, hle_sys.cpp): a lógica do jogo e as listas de desenho continuam a 60
// por segundo (velocidade certa), mas nos quadros ímpares as cenas não vão à GPU e o quadro não é apresentado: 30 na
// tela, metade do trabalho da GPU e do vk_draw. Só pula a cena de um alvo que o jogo abriu nos 3 quadros anteriores
// (alvo novo, como uma textura feita uma vez no carregamento, é desenhado) e que foi desenhado de verdade nos 4
// anteriores (um alvo que só aparece em quadros ímpares ainda é atualizado de vez em quando).
bool limite_30_por_pulo(); // hle_sys.cpp
static std::mutex g_pulo_m;
static std::unordered_map<uint32_t, uint32_t> g_alvo_visto, g_alvo_feito; // alvo -> último quadro aberto / desenhado
static std::atomic<uint32_t> g_cenas_puladas{0}, g_cenas_feitas{0};
static bool quadro_pulado(uint32_t f) { return (f & 1) && limite_30_por_pulo(); }
static bool pulo_decide(uint32_t alvo) {
    if (!alvo) return false;
    const uint32_t f = g_submitted.load() + 1; // o quadro que o jogo está montando
    const bool pq = quadro_pulado(f);
    const std::lock_guard<std::mutex> l(g_pulo_m);
    bool pular = false;
    if (pq) {
        auto v = g_alvo_visto.find(alvo), d = g_alvo_feito.find(alvo);
        pular = v != g_alvo_visto.end() && f - v->second <= 3 && d != g_alvo_feito.end() && f - d->second <= 4;
    }
    g_alvo_visto[alvo] = f;
    if (!pular) g_alvo_feito[alvo] = f;
    if (g_alvo_visto.size() > 4096) g_alvo_visto.clear(), g_alvo_feito.clear(); // alvos de vida curta não acumulam
    (pular ? g_cenas_puladas : g_cenas_feitas)++;
    return pular;
}

static std::map<std::string, uint32_t> g_dump_textures; // descritor de 16 bytes -> desenhos
static std::mutex g_dump_mutex;
static FILE *g_draws_json = nullptr, *g_draws_bin = nullptr;

static void dump_init() {
    if (const char *f = std::getenv("VITART_DUMP_FRAME")) g_dump_frame = (uint32_t)std::atoi(f);
    if (const char *d = std::getenv("VITART_DUMP_DIR")) g_dump_dir = d;
    if (g_dump_frame && g_dump_dir.empty()) g_dump_dir = "dump";
}
static bool dumping() { return g_dump_frame && g_submitted.load() + 1 == g_dump_frame; }
static void dump_texture(uint32_t t) {
    if (!t || !dumping()) return;
    const std::lock_guard<std::mutex> lock(g_dump_mutex);
    g_dump_textures[std::string(ptr<char>(t), 16)]++;
}
static void dump_write(uint32_t fb) {
    std::filesystem::create_directories(g_dump_dir);
    {
        std::ofstream f(g_dump_dir + "/textures.txt");
        const std::lock_guard<std::mutex> lock(g_dump_mutex);
        for (auto &[d, n] : g_dump_textures) {
            const uint32_t *w = reinterpret_cast<const uint32_t *>(d.data());
            char line[96];
            std::snprintf(line, sizeof line, "%08x %08x %08x %08x %u\n", w[0], w[1], w[2], w[3], n);
            f << line;
        }
    }
    dump_regions(g_dump_dir, 0x81000000u, 0xB0000000u);
    {
        const std::lock_guard<std::mutex> lock(g_dump_mutex);
        if (g_draws_json) { fclose(g_draws_json); fclose(g_draws_bin); g_draws_json = g_draws_bin = nullptr; }
    }
    logf("vitart: captura do quadro %u em %s: %zu texturas, framebuffer 0x%08x", g_dump_frame, g_dump_dir.c_str(),
        g_dump_textures.size(), fb);
}

// Captura completa dos desenhos do quadro (draws.jsonl + draws.bin) para rasterizar fora.
static uint64_t g_draws_bin_pos = 0;
static uint32_t blob(const void *p, uint32_t n) {
    const uint32_t off = (uint32_t)g_draws_bin_pos;
    fwrite(p, 1, n, g_draws_bin);
    g_draws_bin_pos += n;
    return off;
}
static void dump_draw(Context &c, uint32_t prim, uint32_t itype, uint32_t idata, uint32_t icount) {
    std::shared_ptr<VertexProgram> vp;
    std::shared_ptr<FragmentProgram> fp;
    {
        const std::lock_guard<std::mutex> lock(g_gxm_mutex);
        auto v = g_vprogs.find(c.vprog);
        auto f = g_fprogs.find(c.fprog);
        if (v != g_vprogs.end()) vp = v->second;
        if (f != g_fprogs.end()) fp = f->second;
    }
    const std::lock_guard<std::mutex> lock(g_dump_mutex);
    if (!g_draws_json) {
        std::filesystem::create_directories(g_dump_dir);
        g_draws_json = fopen((g_dump_dir + "/draws.jsonl").c_str(), "w");
        g_draws_bin = fopen((g_dump_dir + "/draws.bin").c_str(), "wb");
    }
    if (!vp || !g_draws_json) return;
    const uint32_t isz = (itype & 0x01000000u) ? 4 : 2;
    uint32_t maxi = 0;
    for (uint32_t i = 0; i < icount; i++) {
        const uint32_t v = isz == 4 ? rd32(idata + 4 * i) : *ptr<uint16_t>(idata + 2 * i);
        if (v > maxi) maxi = v;
    }
    const uint32_t ioff = blob(ptr<void>(idata), icount * isz);
    fprintf(g_draws_json, "{\"prim\":%u,\"isz\":%u,\"icount\":%u,\"ioff\":%u,\"maxi\":%u,\"vp\":%u,\"fp\":%u",
        prim >> 26, isz, icount, ioff, maxi, vp->program, fp ? fp->program : 0);
    fprintf(g_draws_json, ",\"streams\":[");
    for (uint32_t i = 0; i < vp->stream_count; i++) {
        const uint16_t stride = *reinterpret_cast<const uint16_t *>(&vp->streams[4 * i]);
        const uint16_t src = *reinterpret_cast<const uint16_t *>(&vp->streams[4 * i + 2]);
        const uint32_t n = (std::min)((uint32_t)stride * (maxi + 1), 8u << 20);
        const uint32_t off = c.streams[i] ? blob(ptr<void>(c.streams[i]), n) : 0;
        fprintf(g_draws_json, "%s{\"stride\":%u,\"src\":%u,\"off\":%u,\"size\":%u,\"addr\":%u}", i ? "," : "", stride, src, off,
            c.streams[i] ? n : 0, c.streams[i]);
    }
    fprintf(g_draws_json, "],\"attrs\":[");
    for (uint32_t i = 0; i < vp->attr_count; i++) {
        const uint8_t *a = &vp->attributes[8 * i];
        fprintf(g_draws_json, "%s[%u,%u,%u,%u,%u]", i ? "," : "", a[0] | (a[1] << 8), a[2] | (a[3] << 8), a[4], a[5], a[6] | (a[7] << 8));
    }
    const uint32_t vsize = rd32(vp->program + 0x64) * 4, fsize = fp ? rd32(fp->program + 0x64) * 4 : 0;
    const bool hv = c.vuniform && vsize, hf = c.funiform && fsize;
    const uint32_t vu = hv ? blob(ptr<void>(c.vuniform), vsize) : 0;
    const uint32_t fu = hf ? blob(ptr<void>(c.funiform), fsize) : 0;
    fprintf(g_draws_json, "],\"vu\":[%u,%u],\"fu\":[%u,%u],\"tex\":[", vu, hv ? vsize : 0, fu, hf ? fsize : 0);
    bool first = true;
    for (int i = 0; i < 16; i++)
        if (c.textures[i]) {
            const uint32_t *w = ptr<uint32_t>(c.textures[i]);
            fprintf(g_draws_json, "%s[%d,%u,%u,%u,%u]", first ? "" : ",", i, w[0], w[1], w[2], w[3]);
            first = false;
        }
    fprintf(g_draws_json, "],\"vpr\":[%u,%u,%u,%u,%u,%u],\"vps\":[%u,%u,%u,%u,%u,%u]", c.viewport_r[0], c.viewport_r[1],
        c.viewport_r[2], c.viewport_r[3], c.viewport_r[4], c.viewport_r[5], c.viewport_s[0], c.viewport_s[1], c.viewport_s[2],
        c.viewport_s[3], c.viewport_s[4], c.viewport_s[5]);
    const uint32_t blend = fp && fp->blend.size() == 4 ? *reinterpret_cast<const uint32_t *>(fp->blend.data()) : 0;
    const uint32_t cs = c.scene.color_surface;
    {
        const uint32_t dsurf = c.scene.depth_surface;
        const uint32_t fmt = dsurf ? rd32(dsurf) : 0;
        const bool has = dsurf && (fmt == 0x00022000u || fmt == 0x00066000u || fmt == 0x000EE000u || fmt == 0x01266000u ||
                                   rd32(dsurf + 12) != 0);
        const gvk::Stencil &f = c.stencil_front, &bk = c.two_sided ? c.stencil_back : c.stencil_front;
        fprintf(g_draws_json, ",\"st\":[%d,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u]", has ? 1 : 0, f.func, f.fail, f.zfail,
                f.zpass, f.cmask, f.wmask, f.ref, bk.func, bk.fail, bk.zfail, bk.zpass, bk.cmask, bk.wmask, bk.ref);
    }
    fprintf(g_draws_json, ",\"blend\":%u,\"hasblend\":%d,\"outfmt\":%u,\"depth\":[%u,%u],\"cull\":%u,\"cs\":[%u,%u,%u,%u,%u],\"ds\":%u}\n",
        blend, fp && !fp->blend.empty() ? 1 : 0, fp ? fp->output_format : 0, c.depth_func, c.depth_write, c.cull,
        cs ? rd32(cs) : 0, cs ? rd32(cs + 8) : 0, cs ? rd32(cs + 12) : 0, cs ? rd32(cs + 16) : 0, cs ? rd32(cs + 20) : 0,
        c.scene.depth_surface ? rd32(c.scene.depth_surface + 8) : 0);
}


// =============================================================== renderizador (ao vivo)
// VITART_VULKAN=1 liga. O renderizador é o Vulkan ou o Direct3D 11 (gxm_backend.cpp): VITART_RENDERER ou
// renderer= no vitart_options.ini ("auto", "vulkan", "d3d11"). Os shaders vêm do cache gerado offline por
// tools/usse_build_cache.py (VITART_SPV_DIR, padrão "spv"; SPIR-V em .spv, DXBC em .dx11 com --d3d11), pelo
// FNV-1a de 64 bits do binário do programa; programa sem cache é gravado em <dir>/miss/<hash>.gxp para a
// próxima geração do cache, e o desenho fica de fora.
static uint32_t gxp_param(uint32_t prog, uint32_t i);
static bool uses_buffer0(uint32_t prog) {
    if (!prog) return false;
    const uint32_t n = rd32(prog + 0x24);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *q = ptr<uint8_t>(gxp_param(prog, i));
        if ((q[4] & 15) == 1 && (q[5] >> 4) == 0) return true;
    }
    return false;
}
static int g_vk = -1; // -1 = ainda não decidido
static std::string g_spv_dir;
static std::string g_shader_ext = ".spv"; // ".dx11" no Direct3D 11
static std::mutex g_proj_lock;
static float g_last_proj[16];
static bool g_proj_ok = false;
static std::atomic<uint32_t> g_present_frame{0}; // quadros apresentados
static std::atomic<uint32_t> g_present_any{0};   // também conta sem renderizador (vigia de travamento)
uint32_t present_count() { return g_present_any.load(); }
static float g_last_vp[16];
static std::vector<std::pair<std::array<float, 16>, int>> g_tf_cur, g_tf_last;
static uint32_t g_tf_frame = 0;
// os g_Transforms[0] do último quadro inteiro, com quantos desenhos usaram cada um
int frame_transforms(float (*out)[16], int *count, int max) {
    std::lock_guard<std::mutex> lk(g_proj_lock);
    int n = 0;
    for (auto &e : g_tf_last) {
        if (n >= max) break;
        std::memcpy(out[n], e.first.data(), sizeof(float) * 16);
        count[n++] = e.second;
    }
    return n;
}
static uint32_t g_vp_frame = 0;
// g_ViewProjection do último desenho que a usou e há quantos quadros foi; false se nunca apareceu
bool last_view_projection(float out[16], uint32_t &age) {
    std::lock_guard<std::mutex> lk(g_proj_lock);
    if (!g_vp_frame) return false;
    std::memcpy(out, g_last_vp, sizeof g_last_vp);
    age = g_present_frame.load() - g_vp_frame;
    return true;
}
bool last_projection(float out[16]) {
    std::lock_guard<std::mutex> lk(g_proj_lock);
    if (g_proj_ok) std::memcpy(out, g_last_proj, sizeof g_last_proj);
    return g_proj_ok;
}
static std::mutex g_vk_mutex;
static std::unordered_map<uint32_t, std::shared_ptr<std::vector<uint32_t>>> g_spv; // programa -> SPIR-V
// Texturas decodificadas por descritor. O conteúdo no guest é conferido (hash) uma vez por quadro
// apresentado: o Bink escreve cada quadro do vídeo no mesmo endereço.
struct TexEntry {
    std::shared_ptr<std::vector<uint8_t>> px;
    uint64_t hash = 0;
    uint32_t checked = UINT32_MAX;
    uint32_t rw = 0, rh = 0; // tamanho do PNG do pack de texturas (0 = textura original)
    uint64_t tp_key = 0;      // PNG do pack sendo decodificado em segundo plano
    uint64_t mat_key = 0;     // material PBR da textura (pbr.h; 0 = sem material)
    bool kbm_alt = false;     // há versão de teclado/mouse ou de Xbox (texpack_kbm, texpack_xbox) desta textura
    int icon_mode = -1;       // modo de ícones com que foi montada (refeita quando o modo muda)
    bool kbm_used = false;    // o PNG em uso é o de teclado/mouse ou o de Xbox (outra textura na GPU)
    uint64_t qhash = 0;       // hash rápido (amostras) da última verificação completa
    bool font = false;        // é o atlas da fonte da interface (ver squeeze_text)
    bool cube = false;        // px traz as 6 faces de uma textura cúbica
    uint8_t calma = 0;        // vezes seguidas que a conferência completa achou o mesmo conteúdo
    uint8_t trocas = 0;       // vezes que o conteúdo mudou no mesmo endereço (o vídeo muda a cada quadro)
    // cópia dos bytes da textura que muda no lugar (o atlas de letras do texto, que o jogo preenche letra por letra
    // conforme usa): comparada inteira a cada quadro, a letra nova aparece no mesmo quadro em que é desenhada
    std::vector<uint8_t> copia;
};
// Chave (a do pack, com a paleta) do atlas da fonte da interface: "godofwareurope", 256x256, a única fonte dos
// dois jogos (o mesmo atlas em todos os WADs, conferido com tools/texpack_match.py).
constexpr uint64_t kFontKey = 0xdd387c3eceaf6c63ull;

// Pack de texturas (vitart-data/texpack/*/index.tsv, montado por tools/texpack_build.py a partir de um
// pack do PCSX2): chave = FNV-1a 64 de (largura, altura) + os primeiros min(4096, nível base) bytes da
// textura do Vita; valor = PNG em HD. Os PNGs decodificados passam de ~1,5 GB -> os parados há mais de
// 10 s saem da memória (recarregam se voltarem à cena).
static std::unordered_map<uint64_t, std::string> g_texpack;
static uint64_t g_texpack_bytes = 0;
// Opção "HD Textures" do menu de pausa: desligada, as texturas voltam às do Vita (o cache é refeito).
static std::atomic<bool> g_texpack_on{true}, g_texcache_flush{false};
void texpack_set_enabled(bool on) {
    if (g_texpack_on.exchange(on) != on) g_texcache_flush = true;
}
// Ícones de teclado e mouse (vitart-data/texpack_kbm/*/index.tsv, mesmo formato e mesma chave): com o
// teclado/mouse como último controle usado (input_kbm_active, hle_sys.cpp), as texturas com os botões do
// PlayStation trocam pelos PNGs com as teclas (tools/kbm_glyphs.py). Valem mesmo com "HD Textures" desligado.
// Com um controle XInput, os de vitart-data/texpack_xbox (botões do Xbox, tools/kbm_atlas.py --xbox); com um da Sony,
// os de texpack_ps5 (botões do PS5, --ps5).
// No mapa de jobs/PNGs as chaves levam um sal por variante, para não se confundirem com as do pack normal.
int input_icon_mode(); // hle_sys.cpp: 0 = PlayStation, 1 = teclado/mouse, 2 = Xbox, 3 = Switch
static std::unordered_map<uint64_t, std::string> g_texkbm; // chave com sal -> PNG
constexpr uint64_t kKbmSalt = 0x4B424D5F49434F4Eull;      // "KBM_ICON"
constexpr uint64_t kXboxSalt = 0x58424F585F49434Full;     // "XBOX_ICO"
constexpr uint64_t kPs5Salt = 0x5053355F49434F4Eull;      // "PS5_ICON"
constexpr uint64_t kSwitchSalt = 0x4E53575F49434F4Eull;   // "NSW_ICON" (texpack_switch, tools/kbm_atlas.py --switch)
static bool g_icon_atlas[4] = {}; // modo de ícones (0 PS5, 1 teclado, 2 Xbox, 3 Switch) com atlas instalado
// (lido pela thread de kbm_icons.cpp: só consulta; quem carrega os packs é a thread de renderização)
bool icon_atlas_available(int mode) { return mode >= 0 && mode < 4 && g_icon_atlas[mode]; }
static void texpack_load();
// Packs feitos para o Vita3K (<dados>/texpack_vita3k/<jogo>/, qualquer subpasta): o nome do PNG é a chave do Vita3K
// (texpack_vita3k.cpp). Entram no mesmo mapa com um sal, para não se confundirem com as chaves do vitart.
namespace v3k { uint64_t hash(const uint32_t d[4]); }
constexpr uint64_t kV3kSalt = 0x56334B5F54455850ull; // "V3K_TEXP"
static size_t g_v3k_n = 0;
// chaves (com o sal) que vieram do pack do Vita3K: ele é feito das próprias texturas do Vita ampliadas, então o PNG
// entra como está (sem o acerto de alfa do pack do PS2, que estragava o recorte e custava uma varredura do HD inteiro)
static std::unordered_set<uint64_t> g_v3k_chaves;
static std::atomic<uint64_t> g_v3k_consultas{0}, g_v3k_acertos{0};
static const std::string &tp_path(uint64_t key) {
    auto it = g_texkbm.find(key);
    return it != g_texkbm.end() ? it->second : g_texpack[key];
}
bool texpack_available() {
    texpack_load();
    return !g_texpack.empty();
}
static void texpack_load() {
    static bool done = false;
    if (done) return;
    // Só os packs do jogo em execução (texpack/gow1 no GoW1...): carregar todos fazia o pack do GoW1 trocar
    // texturas do GoW2 que têm o mesmo tamanho e o mesmo começo (as faixas estranhas no menu principal do GoW2).
    if (!game_id()) return; // nada carregado ainda; o jogo, quando abrir, carrega o dele
    done = true;
    const std::string want = game_tag();
    std::error_code ec;
    const std::filesystem::path root = std::filesystem::path(data_path()) / "texpack";
    for (auto &dir : std::filesystem::directory_iterator(root, ec)) {
        if (getenv("VITART_NO_TEXPACK") || dir.path().filename().string() != want) continue;
        std::ifstream f(dir.path() / "index.tsv");
        std::string line;
        size_t n = 0;
        while (std::getline(f, line)) {
            const size_t tab = line.find('\t');
            if (tab == std::string::npos) continue;
            g_texpack[std::strtoull(line.substr(0, tab).c_str(), nullptr, 16)] = (dir.path() / line.substr(tab + 1)).string();
            n++;
        }
        if (n) logf("vitart: pack de texturas %s: %zu texturas", dir.path().filename().string().c_str(), n);
    }
    // pack do Vita3K: <dados>/texpack_vita3k/<jogo>/**/<16 hex>.png (a pasta do pack copiada como veio)
    if (!getenv("VITART_NO_TEXPACK")) {
        const std::filesystem::path vroot = std::filesystem::path(data_path()) / "texpack_vita3k" / want;
        for (auto it = std::filesystem::recursive_directory_iterator(vroot, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            const auto &f = it->path();
            if (!it->is_regular_file(ec) || f.extension() != ".png") continue;
            const std::string nome = f.stem().string();
            if (nome.size() < 16) continue;
            char *fim = nullptr;
            const uint64_t k = std::strtoull(nome.substr(0, 16).c_str(), &fim, 16);
            if (!fim || *fim) continue;
            if (g_texpack.emplace(k ^ kV3kSalt, f.string()).second) g_v3k_n++, g_v3k_chaves.insert(k ^ kV3kSalt);
        }
        if (g_v3k_n) logf("vitart: pack de texturas do Vita3K (%s): %zu texturas", vroot.string().c_str(), g_v3k_n);
    }
    // texturas dos mods do jogo em HD (<mods>/<id>/texpack, tools/mod_texpack.py): a chave é do conteúdo, então só
    // pegam com o mod ligado; o pack principal tem a vez se a chave for a mesma
    for (auto &dir : std::filesystem::directory_iterator(std::filesystem::path(mods_dir_for("")), ec)) {
        if (getenv("VITART_NO_TEXPACK")) break;
        std::ifstream ini(dir.path() / "mod.ini"), f(dir.path() / "texpack" / "index.tsv");
        std::string line;
        bool deste_jogo = false;
        while (std::getline(ini, line))
            if (line.rfind("game=", 0) == 0) deste_jogo = line.substr(5, want.size()) == want;
        if (!deste_jogo || !f) continue;
        size_t n = 0;
        while (std::getline(f, line)) {
            const size_t tab = line.find('\t');
            if (tab == std::string::npos || line[0] == '#') continue;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (g_texpack.emplace(std::strtoull(line.substr(0, tab).c_str(), nullptr, 16), (dir.path() / "texpack" / line.substr(tab + 1)).string()).second) n++;
        }
        if (n) logf("vitart: pack de texturas do mod %s: %zu texturas", dir.path().filename().string().c_str(), n);
    }
    // VITART_TEXKBM_DIR / VITART_TEXXBOX_DIR (testes): outra pasta de ícones, sem mexer na instalada
    for (const auto &[env, sub, salt, what, mode] : {std::tuple{"VITART_TEXKBM_DIR", "texpack_kbm", kKbmSalt, "teclado e mouse", 1},
                                                     std::tuple{"VITART_TEXXBOX_DIR", "texpack_xbox", kXboxSalt, "Xbox", 2},
                                                     std::tuple{"VITART_TEXPS5_DIR", "texpack_ps5", kPs5Salt, "PS5", 0},
                                                     std::tuple{"VITART_TEXSWITCH_DIR", "texpack_switch", kSwitchSalt, "Switch", 3}}) {
        const char *kd = getenv(env);
        const std::filesystem::path kroot = kd && *kd ? std::filesystem::path(kd) : std::filesystem::path(data_path()) / sub;
        for (auto &dir : std::filesystem::directory_iterator(kroot, ec)) {
            if (dir.path().filename().string() != want) continue;
            std::ifstream f(dir.path() / "index.tsv");
            std::string line;
            size_t n = 0;
            while (std::getline(f, line)) {
                const size_t tab = line.find('\t');
                if (tab == std::string::npos || line[0] == '#') continue;
                g_texkbm[std::strtoull(line.substr(0, tab).c_str(), nullptr, 16) ^ salt] = (dir.path() / line.substr(tab + 1)).string();
                n++;
            }
            if (n) logf("vitart: ícones de %s %s: %zu texturas", what, dir.path().filename().string().c_str(), n), g_icon_atlas[mode] = true;
        }
    }
}
static uint64_t fnv64(const uint8_t *p, size_t n, uint64_t h = 0xCBF29CE484222325ull) {
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}
// Assinatura 16x16 (luminância pré-multiplicada pelo alfa, e o alfa) de uma imagem RGBA.
static std::vector<float> texsig(const uint8_t *px, uint32_t w, uint32_t h) {
    std::vector<float> v(512, 0.f), n(256, 0.f);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t *p = px + 4 * ((size_t)y * w + x);
            const int c = (int)(y * 16 / h) * 16 + (int)(x * 16 / w);
            const float a = p[3] / 255.f;
            v[c] += (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) * a, v[256 + c] += p[3], n[c] += 1.f;
        }
    for (int c = 0; c < 256; c++)
        if (n[c] > 0) v[c] /= n[c], v[256 + c] /= n[c];
    return v;
}
static float texsig_corr(const std::vector<float> &a, const std::vector<float> &b) {
    double ma = 0, mb = 0;
    for (size_t i = 0; i < a.size(); i++) ma += a[i], mb += b[i];
    ma /= a.size(), mb /= b.size();
    double sab = 0, saa = 0, sbb = 0;
    for (size_t i = 0; i < a.size(); i++) sab += (a[i] - ma) * (b[i] - mb), saa += (a[i] - ma) * (a[i] - ma), sbb += (b[i] - mb) * (b[i] - mb);
    if (saa < 1e-6 && sbb < 1e-6) return 1.f; // as duas lisas
    return (float)(sab / std::sqrt(saa * sbb + 1e-9));
}
static std::unordered_map<uint64_t, bool> g_texpack_rejected; // chave -> PNG não parece a textura do Vita

// PNG do pack para esta textura, se houver e se for a mesma imagem (o Vita redesenhou algumas, como o
// HUD; o PS2 com o mesmo nome tinha outra arte e o PNG não encaixa). orig: a textura do Vita decodificada.
// Decodificação dos PNGs em segundo plano (até 3 ao mesmo tempo): no primeiro uso aparece a textura
// original e o HD entra quando fica pronto, sem engasgar a renderização ao entrar numa área nova.
struct TexpackJob {
    std::atomic<bool> done{false};
    std::shared_ptr<std::vector<uint8_t>> px;
    uint32_t w = 0, h = 0;
};
static std::unordered_map<uint64_t, std::shared_ptr<TexpackJob>> g_tp_jobs;
static std::mutex g_tp_sem_mutex;
static std::condition_variable g_tp_sem_cv;
static int g_tp_running = 0;
// Versão de teclado/mouse (kKbmSalt) ou de Xbox (kXboxSalt) da textura (chave com sal), se houver; 0 = nenhuma.
static uint64_t texkbm_key(const gxmtex::Info &info, size_t base_bytes, uint64_t salt) {
    texpack_load();
    if (g_texkbm.empty() || !base_bytes) return 0;
    const uint32_t wh[2] = {info.width, info.height};
    const uint64_t key = fnv64(ptr<uint8_t>(info.data), std::min<size_t>(4096, base_bytes),
                               fnv64(reinterpret_cast<const uint8_t *>(wh), 8));
    if (info.base == 0x95000000u && info.palette) {
        const uint64_t kp = fnv64(ptr<uint8_t>(info.palette), 1024, key) ^ salt;
        if (g_texkbm.count(kp)) return g_texpack_rejected.count(kp) ? 0 : kp;
    }
    return g_texkbm.count(key ^ salt) && !g_texpack_rejected.count(key ^ salt) ? key ^ salt : 0;
}
static uint64_t texpack_key(const gxmtex::Info &info, size_t base_bytes, const uint32_t *desc) {
    texpack_load();
    if (g_texpack.empty() || !base_bytes || !g_texpack_on) return 0;
    if (g_v3k_n && desc) { // pack do Vita3K primeiro: a chave dele é exata (conteúdo inteiro do primeiro nível)
        const uint64_t kv = v3k::hash(desc) ^ kV3kSalt;
        const uint64_t c = ++g_v3k_consultas;
        const bool achou = g_texpack.count(kv) && !g_texpack_rejected.count(kv);
        if (achou) ++g_v3k_acertos;
        if (static const bool lg = getenv("VITART_V3K_LOG") != nullptr; lg)
            logf("vitart: Vita3K: %016llX %ux%u base 0x%08x tipo %u %s", (unsigned long long)(kv ^ kV3kSalt), info.width,
                 info.height, info.base, info.type, achou ? "-> pack" : "");
        if ((c & 255) == 0) logf("vitart: pack do Vita3K: %llu de %llu texturas decodificadas têm PNG", (unsigned long long)g_v3k_acertos.load(),
                                 (unsigned long long)c);
        if (achou) return kv;
    }
    const uint32_t wh[2] = {info.width, info.height};
    const uint64_t key = fnv64(ptr<uint8_t>(info.data), std::min<size_t>(4096, base_bytes),
                               fnv64(reinterpret_cast<const uint8_t *>(wh), 8));
    // Com paleta (P8), a chave inclui a paleta inteira: variantes de cor da mesma imagem são texturas
    // diferentes (tools/texpack_match.py). Índices antigos, sem a paleta, continuam valendo.
    if (info.base == 0x95000000u && info.palette) {
        const uint64_t kp = fnv64(ptr<uint8_t>(info.palette), 1024, key);
        if (g_texpack.count(kp)) return g_texpack_rejected.count(kp) ? 0 : kp;
    }
    return g_texpack.count(key) && !g_texpack_rejected.count(key) ? key : 0;
}
// VITART_TEXDUMP=dir (diagnóstico): cada textura (até 2048x2048) decodificada pela primeira vez vai para
// dir/<chave do pack>_<l>x<a>_<hash do conteúdo>.rgba (RGBA cru), com a chave como em texpack_key (com a paleta, se P8).
// Serve para montar entradas de pack (tools/texpack_*.py) para texturas que o pack do PS2 não cobre.
// PNG RGBA sem compressão (blocos "stored" do deflate): basta para o dump e não precisa de biblioteca.
static void write_png(const std::string &path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    static uint32_t crc_tab[256];
    if (!crc_tab[1])
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t c = n;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_tab[n] = c;
        }
    std::vector<uint8_t> raw; // cada linha com o filtro 0 na frente
    raw.reserve((size_t)(w * 4 + 1) * h);
    for (uint32_t y = 0; y < h; y++) raw.push_back(0), raw.insert(raw.end(), rgba + (size_t)y * w * 4, rgba + (size_t)(y + 1) * w * 4);
    std::vector<uint8_t> z = {0x78, 0x01};
    uint32_t a = 1, b = 0;
    for (size_t o = 0; o < raw.size() || o == 0;) {
        const size_t n = std::min<size_t>(65535, raw.size() - o);
        z.push_back(o + n == raw.size() ? 1 : 0);
        z.push_back(n & 255), z.push_back(n >> 8), z.push_back(~n & 255), z.push_back((~n >> 8) & 255);
        z.insert(z.end(), raw.begin() + o, raw.begin() + o + n);
        o += n;
        if (!n) break;
    }
    for (uint8_t c : raw) a = (a + c) % 65521, b = (b + a) % 65521;
    for (int s = 24; s >= 0; s -= 8) z.push_back(((b << 16 | a) >> s) & 255);
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    auto be = [](uint32_t v) { return std::array<uint8_t, 4>{(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v}; };
    auto chunk = [&](const char *tipo, const std::vector<uint8_t> &d) {
        const auto len = be((uint32_t)d.size());
        std::fwrite(len.data(), 1, 4, f);
        uint32_t c = 0xFFFFFFFFu;
        for (int i = 0; i < 4; i++) c = crc_tab[(c ^ (uint8_t)tipo[i]) & 255] ^ (c >> 8);
        for (uint8_t x : d) c = crc_tab[(c ^ x) & 255] ^ (c >> 8);
        std::fwrite(tipo, 1, 4, f);
        if (!d.empty()) std::fwrite(d.data(), 1, d.size(), f);
        const auto cc = be(~c);
        std::fwrite(cc.data(), 1, 4, f);
    };
    std::fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    std::vector<uint8_t> ihdr;
    for (uint32_t v : {w, h}) { const auto x = be(v); ihdr.insert(ihdr.end(), x.begin(), x.end()); }
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0}); // 8 bits, RGBA
    chunk("IHDR", ihdr), chunk("IDAT", z), chunk("IEND", {});
    std::fclose(f);
}

// texdump=1 no ini (Settings.exe): as texturas originais do jogo, em PNG, em <dados>/texdump.
static void texdump(const gxmtex::Info &info, size_t base_bytes, const std::vector<uint8_t> &px) {
    static const char *env = getenv("VITART_TEXDUMP");
    static const bool png = !env && ini_flag("texdump", false);
    static const std::string dir_s = env ? std::string(env) : png ? data_path() + "/texdump" : std::string();
    const char *dir = dir_s.empty() ? nullptr : dir_s.c_str();
    if (!dir || !base_bytes || info.width * info.height > 2048 * 2048 || px.size() < 4ull * info.width * info.height) return;
    const uint32_t wh[2] = {info.width, info.height};
    uint64_t key = fnv64(ptr<uint8_t>(info.data), std::min<size_t>(4096, base_bytes), fnv64(reinterpret_cast<const uint8_t *>(wh), 8));
    if (info.base == 0x95000000u && info.palette) key = fnv64(ptr<uint8_t>(info.palette), 1024, key);
    // atlas com o começo igual (topo transparente) têm a mesma chave: o arquivo leva também o hash do conteúdo
    const uint64_t full = fnv64(ptr<uint8_t>(info.data), base_bytes, key);
    static std::set<uint64_t> seen;
    if (!seen.insert(full).second) return;
    std::filesystem::create_directories(dir);
    char name[80];
    std::snprintf(name, sizeof name, "/%016llx_%ux%u_%08x.%s", (unsigned long long)key, info.width, info.height, (uint32_t)full,
                  png ? "png" : "rgba");
    if (png) {
        write_png(std::string(dir) + name, px.data(), info.width, info.height);
    } else if (FILE *f = std::fopen((std::string(dir) + name).c_str(), "wb")) {
        std::fwrite(px.data(), 1, 4ull * info.width * info.height, f);
        std::fclose(f);
    }
}
// Limites do pack no celular (GameActivity, pela RAM e pela GPU; vitart_env.txt muda): VITART_TEXPACK_MAX = lado
// máximo em pixels (0 = o do PNG) e VITART_TEXPACK_MB = memória das imagens do pack na CPU. Cada PNG vira RGBA8: um de
// 4096 são 64 MB, e celular com 4-6 GB ou GPU de pouca banda (Mali) não aguenta o pack inteiro no tamanho do PC.
static uint32_t texpack_lado_max() {
    static const uint32_t v = [] { const char *e = getenv("VITART_TEXPACK_MAX"); return e ? (uint32_t)std::atoi(e) : 0u; }();
    return v;
}
static uint64_t texpack_orcamento() {
    static const uint64_t v = [] {
        const char *e = getenv("VITART_TEXPACK_MB");
        const uint64_t mb = e && std::atoi(e) > 0 ? (uint64_t)std::atoi(e) : 1536;
        return mb << 20;
    }();
    return v;
}
// metade em cada lado (média de 2x2), até caber em lado; devolve o novo tamanho em w/h
static void texpack_reduzir(std::vector<uint8_t> &px, uint32_t &w, uint32_t &h, uint32_t lado) {
    while (lado && (w > lado || h > lado) && w > 1 && h > 1) {
        const uint32_t nw = w / 2, nh = h / 2;
        std::vector<uint8_t> o((size_t)nw * nh * 4);
        for (uint32_t y = 0; y < nh; y++)
            for (uint32_t x = 0; x < nw; x++)
                for (int c = 0; c < 4; c++) {
                    const uint8_t *a = &px[((size_t)(2 * y) * w + 2 * x) * 4 + c], *b = a + (size_t)w * 4;
                    o[((size_t)y * nw + x) * 4 + c] = (uint8_t)((a[0] + a[4] + b[0] + b[4] + 2) / 4);
                }
        px.swap(o), w = nw, h = nh;
    }
}
// Lado máximo do HD desta textura: mais que o tamanho original vezes a escala de renderização (mínimo 2x) não chega à
// tela e só pesa na decodificação, na memória e no envio à GPU (o pack do Vita3K é 4x: 512 viraria 2048x2048, 16 MB).
// O teto do aparelho (VITART_TEXPACK_MAX) continua valendo por cima.
static uint32_t texpack_lado_para(uint32_t ow, uint32_t oh) {
    const uint32_t fator = std::max<uint32_t>(2, gvk::render_scale());
    // 4096 no máximo: maior que isso não chega à tela de nenhum aparelho (só ocupa 64 MB ou mais por imagem)
    uint32_t lado = std::min<uint32_t>(std::max(ow, oh) * fator, 4096);
    if (const uint32_t m = texpack_lado_max(); m && m < lado) lado = m;
    return lado;
}
#ifdef __ANDROID__
constexpr int kTpParalelos = 2; // celular: menos núcleos grandes livres para o jogo
#else
constexpr int kTpParalelos = 3;
#endif
static void texpack_start(uint64_t key, uint32_t ow, uint32_t oh) {
    if (g_tp_jobs.count(key)) return;
    auto job = std::make_shared<TexpackJob>();
    g_tp_jobs[key] = job;
    const std::string path = tp_path(key);
    const uint32_t lado = g_texkbm.count(key) ? texpack_lado_max() : texpack_lado_para(ow, oh);
    std::thread([job, path, lado] {
#ifdef __ANDROID__
        setpriority(PRIO_PROCESS, (id_t)gettid(), 10); // abaixo das threads do jogo: o PNG espera, o quadro não
#endif
        {
            std::unique_lock<std::mutex> l(g_tp_sem_mutex);
            g_tp_sem_cv.wait(l, [] { return g_tp_running < kTpParalelos; });
            g_tp_running++;
        }
        int x = 0, y = 0, c = 0;
        stbi_uc *img = stbi_load(path.c_str(), &x, &y, &c, 4);
        if (!img) { // no celular o atlas de ícones do PS5 falhava pelo caminho: tenta de novo lendo o arquivo inteiro
            const int e = errno;
            const char *motivo = stbi_failure_reason();
            std::ifstream f(path, std::ios::binary);
            std::vector<uint8_t> buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (!buf.empty()) img = stbi_load_from_memory(buf.data(), (int)buf.size(), &x, &y, &c, 4);
            logf("vitart: pack de texturas: %s falhou no stbi_load (%s, errno %d); da memória (%zu bytes): %s", path.c_str(),
                 motivo ? motivo : "?", e, buf.size(), img ? "ok" : (stbi_failure_reason() ? stbi_failure_reason() : "?"));
        }
        if (img) {
            job->px = std::make_shared<std::vector<uint8_t>>(img, img + (size_t)x * y * 4);
            job->w = (uint32_t)x, job->h = (uint32_t)y;
            stbi_image_free(img);
            texpack_reduzir(*job->px, job->w, job->h, lado);
        } else {
            logf("vitart: pack de texturas: não abriu %s", path.c_str());
        }
        {
            std::lock_guard<std::mutex> l(g_tp_sem_mutex);
            g_tp_running--;
        }
        g_tp_sem_cv.notify_one();
        job->done = true;
    }).detach();
}
// PNG pronto para a chave: valida pelo conteúdo contra a textura original e devolve o HD (ou nulo).
static std::shared_ptr<std::vector<uint8_t>> texpack_take(uint64_t key, const gxmtex::Info &info,
                                                          const std::vector<uint8_t> &orig, uint32_t &w, uint32_t &h,
                                                          bool &finished) {
    finished = false;
    auto it = g_tp_jobs.find(key);
    if (it == g_tp_jobs.end()) return finished = true, nullptr;
    if (!it->second->done) return nullptr;
    auto job = it->second;
    g_tp_jobs.erase(it);
    finished = true;
    if (!job->px || orig.empty()) return nullptr;
    if (g_v3k_chaves.count(key)) {
        w = job->w, h = job->h;
        g_texpack_bytes += job->px->size();
        static int lv = 0;
        if (lv++ < 5) logf("vitart: textura trocada pelo pack do Vita3K (%ux%u -> %ux%u)", info.width, info.height, w, h);
        return job->px;
    }
    const std::vector<float> so = texsig(orig.data(), info.width, info.height), sp = texsig(job->px->data(), job->w, job->h);
    static int rejected = 0, logged = 0;
    // O pack é feito por fãs: o PNG pode ser bem diferente da textura original e entra assim mesmo (o
    // usuário quer a troca). Só um PNG vazio (todo transparente) no lugar de uma textura visível fica de
    // fora: apagaria o objeto.
    double ao = 0, ap = 0;
    for (int c = 0; c < 256; c++) ao += so[256 + c], ap += sp[256 + c];
    if (ap < 0.01 * ao) {
        g_texpack_rejected[key] = true;
        if (rejected++ < 8) logf("vitart: pack de texturas: %s recusado (PNG vazio)", tp_path(key).c_str());
        return nullptr;
    }
    if (g_texkbm.count(key)) { // ícones de teclado e mouse: feitos sobre a textura do Vita, alfa já certo
        w = job->w, h = job->h;
        return job->px;
    }
    // Alfa na escala do Vita. O pack vem do PS2: lá 128 é opaco, e várias texturas usam o alfa para outra
    // coisa (valor uniforme, p. ex. 93, ou máscara de brilho), enquanto o shader do Vita lê o alfa como o
    // Vita o gravou. O PNG cru deixava inimigos meio transparentes e recortes onde o Vita não tem nenhum.
    //  - Vita com alfa uniforme: o PNG fica com esse mesmo alfa, constante;
    //  - desenho do alfa diferente (correlação < 0,55 nas 16x16 células, ou PNG sem recorte onde o Vita
    //    tem): o alfa vem da textura do Vita, ampliada (o recorte fica igual ao do jogo);
    //  - mesmo desenho: o alfa do PNG é escalado para a média do Vita (cortes e bordas em HD ficam).
    double mo = 0, mp = 0;
    for (int c = 0; c < 256; c++) mo += so[256 + c], mp += sp[256 + c];
    mo /= 256, mp /= 256;
    double vo = 0, vp = 0, cov = 0;
    for (int c = 0; c < 256; c++) {
        const double a = so[256 + c] - mo, b = sp[256 + c] - mp;
        vo += a * a, vp += b * b, cov += a * b;
    }
    const double sdo = std::sqrt(vo / 256), sdp = std::sqrt(vp / 256);
    const double corr = sdo > 1e-6 && sdp > 1e-6 ? cov / std::sqrt(vo * vp) : 0.0;
    uint8_t *px = job->px->data();
    const size_t npx = (size_t)job->w * job->h;
    static int fixed = 0;
    if (sdo < 6.0) {
        // O PNG tem recorte próprio onde o Vita é opaco (efeitos somados à tela, como o brilho das bolas de fogo
        // da Caixa de Pandora, fireefx): a cor da parte transparente do PNG é lixo (pontos brancos) e, com o alfa
        // constante, acendia o quadrado inteiro de cada partícula. A cor é multiplicada pelo alfa do PNG
        // (normalizado pelo máximo dele) antes: fora do recorte fica preto, que somado não aparece.
        // Só nos efeitos de fundo preto (borda escura na textura do Vita): nas superfícies o alfa do pack pode ser
        // máscara de brilho do PS2, e multiplicar escureceria a textura.
        double borda = 0;
        uint32_t nb = 0;
        for (uint32_t y = 0; y < info.height; y++)
            for (uint32_t x = 0; x < info.width; x++)
                if (y == 0 || x == 0 || y + 1 == info.height || x + 1 == info.width) {
                    const uint8_t *o = &orig[4 * ((size_t)y * info.width + x)];
                    borda += 0.299 * o[0] + 0.587 * o[1] + 0.114 * o[2], nb++;
                }
        if (sdp >= 6.0 && nb && borda / nb < 25.0) {
            uint8_t amax = 0;
            for (size_t i = 0; i < npx; i++) amax = std::max(amax, px[4 * i + 3]);
            if (amax) {
                for (size_t i = 0; i < npx; i++) {
                    const uint32_t k = std::min<uint32_t>(255u, px[4 * i + 3] * 255u / amax);
                    for (int c = 0; c < 3; c++) px[4 * i + c] = (uint8_t)((px[4 * i + c] * k + 127) / 255);
                }
                static int pm = 0;
                if (pm++ < 8) logf("vitart: pack de texturas: cor de %s multiplicada pelo recorte do PNG", g_texpack[key].c_str());
            }
        }
        const uint8_t a = (uint8_t)std::lround(std::min(255.0, mo));
        for (size_t i = 0; i < npx; i++) px[4 * i + 3] = a;
        if (fixed++ < 8) logf("vitart: pack de texturas: alfa de %s = %u (uniforme como no Vita)", g_texpack[key].c_str(), a);
    } else if (sdp < 6.0 || corr < 0.55) {
        const uint32_t ow = info.width, oh = info.height;
        for (uint32_t y = 0; y < job->h; y++) {
            const float fy = std::max(0.f, (y + 0.5f) * oh / job->h - 0.5f);
            const uint32_t y0 = std::min((uint32_t)fy, oh - 1), y1 = std::min(y0 + 1, oh - 1);
            const float ty = fy - y0;
            for (uint32_t x = 0; x < job->w; x++) {
                const float fx = std::max(0.f, (x + 0.5f) * ow / job->w - 0.5f);
                const uint32_t x0 = std::min((uint32_t)fx, ow - 1), x1 = std::min(x0 + 1, ow - 1);
                const float tx = fx - x0;
                auto A = [&](uint32_t xx, uint32_t yy) { return (float)orig[4 * ((size_t)yy * ow + xx) + 3]; };
                const float a = (A(x0, y0) * (1 - tx) + A(x1, y0) * tx) * (1 - ty) + (A(x0, y1) * (1 - tx) + A(x1, y1) * tx) * ty;
                px[4 * ((size_t)y * job->w + x) + 3] = (uint8_t)(a + 0.5f);
            }
        }
        if (fixed++ < 8) logf("vitart: pack de texturas: alfa de %s vindo do Vita (correlação %.2f)", g_texpack[key].c_str(), corr);
    } else if (mp > 0.5 && std::fabs(mo / mp - 1.0) > 0.06) {
        const double k = mo / mp;
        for (size_t i = 3, n = job->px->size(); i < n; i += 4) px[i] = (uint8_t)std::min(255.0, px[i] * k + 0.5);
        if (fixed++ < 8) logf("vitart: pack de texturas: alfa de %s ajustado ao do Vita (x%.2f)", g_texpack[key].c_str(), k);
    }
    w = job->w, h = job->h;
    g_texpack_bytes += job->px->size();
    if (logged++ < 5) logf("vitart: textura trocada pelo pack (%ux%u -> %ux%u)", info.width, info.height, w, h);
    return job->px;
}
static std::map<std::array<uint32_t, 4>, TexEntry> g_texcache;
static uint64_t content_hash(const uint8_t *p, size_t n, uint64_t h) {
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t v;
        std::memcpy(&v, p + i, 8);
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
    }
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}
// Hash rápido do conteúdo: descritor, paleta, primeiros e últimos 2 KB e 64 trechos de 64 bytes espalhados.
// Conferir todos os bytes de todas as texturas a cada quadro custava ~2 ms no GoW2 (centenas de texturas por
// quadro); o completo agora roda a cada 16 quadros por textura, escalonado (ver o uso abaixo).
static uint64_t quick_hash(const uint32_t *desc, const uint8_t *p, size_t n, const uint8_t *pal) {
    uint64_t h = content_hash(reinterpret_cast<const uint8_t *>(desc), 16, 1469598103934665603ull);
    if (pal) h = content_hash(pal, 1024, h);
    if (n <= 8192) return content_hash(p, n, h);
    h = content_hash(p, 2048, h);
    h = content_hash(p + n - 2048, 2048, h);
    const size_t step = (n - 4096) / 64;
    for (size_t i = 0; i < 64; i++) h = content_hash(p + 2048 + i * step, 64, h);
    return h;
}
static uint64_t g_vk_draws = 0, g_vk_skipped = 0, g_pbr_draws = 0, g_text_draws = 0; // g_text_draws: texto estreitado (squeeze_text)
// Censo do que fica de fora (VITART_VK_CENSUS=1): primitivas por tipo e formatos de textura sem decodificador.
static std::map<std::string, uint64_t> g_census;
static bool census() {
    static const bool on = getenv("VITART_VK_CENSUS") != nullptr;
    return on;
}
// Tempo de CPU (ns) por etapa, zerado a cada relatório: onde o quadro gasta.
static std::atomic<uint64_t> g_t_draw{0}, g_t_gvk{0}, g_t_present{0}, g_t_idx{0}, g_t_attr{0}, g_t_tex{0};
// partes do "estado+texturas" (medição no celular): conferência por hash, decodificação, pincel, widescreen
static std::atomic<uint64_t> g_t_hash{0}, g_t_dec{0}, g_t_pinc{0}, g_t_uw{0};
static std::atomic<uint32_t> g_n_dec{0};
// texturas decodificadas de novo (já tinham imagem): endereço -> vezes, para o log (quais são e por quê)
struct Redec { uint32_t vezes = 0, base = 0, w = 0, h = 0, n = 0, mudou = 0, icone = 0; };
static std::unordered_map<uint32_t, Redec> g_redec;
static std::mutex g_redec_m;
static uint64_t now_ns() {
#if defined(__aarch64__)
    return vt_now_ns();
#endif
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static bool vk_on() {
    if (g_vk < 0) {
        const char *e = getenv("VITART_VULKAN");
        g_vk = e && *e == '1';
        if (g_vk) {
            const char *d = getenv("VITART_SPV_DIR");
            g_spv_dir = d ? d : "spv";
            const char *r = getenv("VITART_RENDERER");
            gvk::select_backend(r ? r : renderer_choice().c_str());
            if (!gvk::init(getenv("VITART_VK_VALIDATION") != nullptr, true)) {
                logf("vitart: renderizador indisponível: %s", gvk::last_error());
                g_vk = 0;
            } else {
                g_shader_ext = gvk::backend() == gvk::Backend::d3d11 ? ".dx11" : ".spv";
                logf("vitart: renderizador %s ligado (shaders em %s)", gvk::backend_name(), g_spv_dir.c_str());
            }
        }
    }
    return g_vk == 1;
}

// Nome do programa no cache: FNV-1a de 64 bits do binário (tools/usse_build_cache.py).
static std::string spv_name(uint32_t prog) {
    const uint32_t size = rd32(prog + 8);
    const uint8_t *b = ptr<uint8_t>(prog);
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < size; i++) h = (h ^ b[i]) * 0x100000001B3ull;
    char name[64];
    std::snprintf(name, sizeof name, "%016llx", (unsigned long long)h);
    return name;
}
static std::shared_ptr<std::vector<uint32_t>> spv_read(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return nullptr;
    std::vector<char> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (raw.size() < 20) return nullptr;
    auto code = std::make_shared<std::vector<uint32_t>>(raw.size() / 4);
    std::memcpy(code->data(), raw.data(), code->size() * 4);
    return code;
}

// Bindings que o SPIR-V amostra como cubo (OpTypeImage com Dim Cube), para o renderizador ligar a vista CUBE.
static uint32_t spv_cube_mask(const std::vector<uint32_t> &w, uint32_t *usados = nullptr) {
    std::map<uint32_t, uint32_t> tipo_img, tipo_simg, ponteiro, var_tipo, binding;
    std::set<uint32_t> cubos;
    for (size_t i = 5; i < w.size();) {
        const uint32_t op = w[i] & 0xFFFF, n = w[i] >> 16;
        if (!n || i + n > w.size()) break;
        if (op == 25 && n > 3 && w[i + 3] == 3) cubos.insert(w[i + 1]);          // OpTypeImage, Dim Cube
        if (op == 27 && n > 2) tipo_simg[w[i + 1]] = w[i + 2];                       // OpTypeSampledImage
        if (op == 32 && n > 3) ponteiro[w[i + 1]] = w[i + 3];                        // OpTypePointer
        if (op == 59 && n > 2) var_tipo[w[i + 2]] = w[i + 1];                        // OpVariable
        if (op == 71 && n > 3 && w[i + 2] == 33) binding[w[i + 1]] = w[i + 3];       // OpDecorate Binding
        i += n;
    }
    uint32_t mask = 0;
    for (auto &[var, ptr_t] : var_tipo) {
        auto p = ponteiro.find(ptr_t);
        if (p == ponteiro.end()) continue;
        auto si = tipo_simg.find(p->second);
        const uint32_t img = si != tipo_simg.end() ? si->second : p->second;
        auto b = binding.find(var);
        if (cubos.count(img) && b != binding.end() && b->second < 32) mask |= 1u << b->second;
        // qualquer imagem amostrada (tipo de ponteiro para SampledImage) conta como binding usado
        if (usados && si != tipo_simg.end() && b != binding.end() && b->second < 32) *usados |= 1u << b->second;
    }
    return mask;
}
static std::unordered_map<uint32_t, uint32_t> g_cube_mask, g_used_mask; // por programa
#ifdef VITART_HAS_SPIRV_TOOLS
// Otimização SPIR-V no dispositivo (Mali/Adreno: reduz spills de pa[256]/sa[512]/temp[256]).
// Cache em <g_spv_dir>/opt/<nome>.spv para rodar uma única vez por shader.
static bool spv_otimizar(const std::vector<uint32_t> &in, std::vector<uint32_t> &out) {
    static const std::vector<std::string> passos = {
        "--private-to-local", "--scalar-replacement=0", "--ssa-rewrite", "--ccp", "--simplify-instructions",
        "--copy-propagate-arrays", "--eliminate-dead-code-aggressive", "--eliminate-dead-inserts",
        "--eliminate-local-single-store", "--eliminate-local-multi-store", "--redundancy-elimination",
        "--eliminate-dead-code-aggressive"};
    spvtools::Optimizer opt(SPV_ENV_VULKAN_1_1);
    opt.SetMessageConsumer([](spv_message_level_t, const char *, const spv_position_t &, const char *) {});
    if (!opt.RegisterPassesFromFlags(passos)) return false;
    out.clear();
    if (!opt.Run(in.data(), in.size(), &out) || out.size() < 5) return false;
    spvtools::SpirvTools val(SPV_ENV_VULKAN_1_1);
    val.SetMessageConsumer([](spv_message_level_t, const char *, const spv_position_t &, const char *) {});
    return val.Validate(out);
}
#endif
static std::shared_ptr<std::vector<uint32_t>> spv_of(uint32_t prog) {
    auto it = g_spv.find(prog);
    if (it != g_spv.end()) return it->second;
    const uint32_t size = rd32(prog + 8);
    const uint8_t *b = ptr<uint8_t>(prog);
    const std::string name = spv_name(prog);
    std::shared_ptr<std::vector<uint32_t>> code;
#ifdef VITART_HAS_SPIRV_TOOLS
    static const bool sem_opt = getenv("VITART_SEM_OTIMIZAR_SHADERS") != nullptr;
    const std::string opt_path = g_spv_dir + "/opt/" + name + g_shader_ext;
    if (!sem_opt && g_shader_ext == ".spv") code = spv_read(opt_path);
#endif
    if (!code) code = spv_read(g_spv_dir + "/" + name + g_shader_ext);
#ifdef VITART_HAS_SPIRV_TOOLS
    if (code && !sem_opt && g_shader_ext == ".spv" && !std::filesystem::exists(opt_path)) {
        std::vector<uint32_t> o2;
        if (code->size() >= 5 && spv_otimizar(*code, o2)) {
            std::error_code ec;
            std::filesystem::create_directories(g_spv_dir + "/opt", ec);
            std::ofstream oo(opt_path, std::ios::binary);
            if (oo) oo.write(reinterpret_cast<const char *>(o2.data()), (std::streamsize)(o2.size() * 4));
            code = std::make_shared<std::vector<uint32_t>>(std::move(o2));
        }
    }
#endif
    if (!code) {
        std::filesystem::create_directories(g_spv_dir + "/miss");
        std::ofstream o(g_spv_dir + "/miss/" + name + ".gxp", std::ios::binary);
        o.write(reinterpret_cast<const char *>(b), size);
        logf("vitart: programa 0x%08x sem %s no cache (%s)", prog, g_shader_ext.c_str() + 1, name.c_str());
    } else if (getenv("VITART_D3D11_LOG")) {
        logf("d3d11 dbg: programa %s -> %p", name.c_str(), (const void *)code->data()); // casa com o fs/vs do registro
    }
    if (code) {
        uint32_t usados = 0;
        g_cube_mask[prog] = spv_cube_mask(*code, &usados);
        g_used_mask[prog] = usados;
    }
    return g_spv[prog] = code;
}

// ------------------------------------------------------------------ PBR (pbr.h, docs/pbr.md)
// Variante PBR do fragmento (<hash>.pbr.spv, gerada pelo usse_build_cache.py); nula se não existe.
static std::unordered_map<uint32_t, std::shared_ptr<std::vector<uint32_t>>> g_spv_pbr;
// VITART_PBR_AB=1 com VITART_VK_DUMP: depois de cada captura, 4 quadros sem PBR e o último também é gravado
// (comparar com e sem PBR na mesma cena, um quadro de distância).
static bool g_pbr_ab_off = false;
// Por que um desenho com textura difusa não recebeu PBR (relatório a cada 10 s): sem material, blend,
// sem variante .pbr.spv, sem projeção em perspectiva.
static uint64_t g_pbr_why[4] = {};
static std::map<uint32_t, uint64_t> g_pbr_blends; // blends recusados (diagnóstico)
static std::shared_ptr<std::vector<uint32_t>> spv_pbr_of(uint32_t prog) {
    auto it = g_spv_pbr.find(prog);
    if (it != g_spv_pbr.end()) return it->second;
    auto code = spv_read(g_spv_dir + "/" + spv_name(prog) + ".pbr" + g_shader_ext);
    static int missing = 0;
    if (!code) {
        // o .spv normal pode ter vindo de uma captura que não existe mais: o programa vai para miss/ e a
        // próxima rodada do usse_build_cache.py gera a variante (sem textura difusa ele só o ignora)
        const std::string gxp = g_spv_dir + "/miss/" + spv_name(prog) + ".gxp";
        std::error_code ec;
        if (!std::filesystem::exists(gxp, ec)) {
            std::filesystem::create_directories(g_spv_dir + "/miss", ec);
            std::ofstream o(gxp, std::ios::binary);
            o.write(reinterpret_cast<const char *>(ptr<uint8_t>(prog)), rd32(prog + 8));
        }
        if (missing++ < 3)
            logf("vitart: PBR: sem %s.pbr%s no cache (rode tools/usse_build_cache.py de novo)", spv_name(prog).c_str(),
                 g_shader_ext.c_str());
    }
    return g_spv_pbr[prog] = code;
}
// O que o PBR lê dos parâmetros de um programa: o recurso da textura difusa (fragmento) e as palavras
// de g_Projection e das luzes no default uniform buffer (vértice, contêiner 14).
struct PbrProgInfo {
    int diffuse = -1;
    pbr::VertexInfo vi;
};
static const PbrProgInfo &pbr_prog(uint32_t prog) {
    static std::unordered_map<uint32_t, PbrProgInfo> cache;
    auto it = cache.find(prog);
    if (it != cache.end()) return it->second;
    PbrProgInfo info;
    const uint32_t n = rd32(prog + 0x24);
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t p = gxp_param(prog, i);
        const char *name = gstr(p + rd32(p));
        const uint32_t cat = *ptr<uint8_t>(p + 4) & 15, cont = *ptr<uint8_t>(p + 5) >> 4;
        const int res = (int)rd32(p + 12);
        if (cat == 2 && !std::strcmp(name, "sTextureSampler")) info.diffuse = res;
        if (cat == 1 && cont != 14 && !std::strcmp(name, "g_Transforms")) {
            // fora do contêiner 14: o buffer do contêiner começa no byte ldst_val do bloco (tabela em +0x78/+0x7C)
            const uint32_t nb = rd32(prog + 0x78), tb = prog + 0x7C + rd32(prog + 0x7C);
            for (uint32_t b = 0; b < nb && b < 16; b++)
                if ((rd32(tb + 8 * b) & 0xFFFF) == cont) info.vi.transforms = (int)(rd32(tb + 8 * b + 4) / 4) + res;
            continue;
        }
        if (cat != 1 || cont != 14) continue;
        if (!std::strcmp(name, "g_Projection")) info.vi.proj = res;
        else if (!std::strcmp(name, "g_ViewProjection")) info.vi.view_proj = res;
        else if (!std::strcmp(name, "g_mWVP_VS")) info.vi.wvp = res;
        else if (!std::strcmp(name, "g_Transforms")) info.vi.transforms = res;
        else if (!std::strcmp(name, "g_LightDir")) info.vi.light_dir = res;
        else if (!std::strcmp(name, "g_LightColor")) info.vi.light_color = res;
        else if (!std::strcmp(name, "g_Ambient")) info.vi.ambient = res;
    }
    return cache[prog] = info;
}
// O PBR só entra em superfícies opacas: sem blend, ONE/ZERO ou o pré-multiplicado ONE/ONE_MINUS_SRC_ALPHA,
// que é o modo do GoW para o cenário e os personagens (0x0051110f, medido: 90% dos desenhos com material).
// Aditivo, multiplicativo (fogo, brilho, sombras pintadas) e o alfa comum SRC_ALPHA (névoa, fumaça, chuva)
// ficam com a cor original: com PBR a névoa sumia.
static bool pbr_blend_ok(const gvk::Draw &d) {
    if (!d.has_blend || ((d.blend >> 8) & 15) == 0) return true;
    const uint32_t src = (d.blend >> 16) & 15, dst = (d.blend >> 20) & 15;
    return src == 1 && (dst == 0 || dst == 5);
}

// Formato de atributo (SceGxmAttributeFormat) -> float, normalizado quando pedido.
static float attr_value(const uint8_t *p, uint32_t fmt, uint32_t i) {
    switch (fmt) {
    case 0: return p[i];
    case 1: return (int8_t)p[i];
    case 2: return reinterpret_cast<const uint16_t *>(p)[i];
    case 3: return reinterpret_cast<const int16_t *>(p)[i];
    case 4: return p[i] / 255.0f;
    case 5: return (int8_t)p[i] / 127.0f;
    case 6: return reinterpret_cast<const uint16_t *>(p)[i] / 65535.0f;
    case 7: return reinterpret_cast<const int16_t *>(p)[i] / 32767.0f;
    case 8: {
        const uint16_t hbits = reinterpret_cast<const uint16_t *>(p)[i];
        const uint32_t s = (hbits >> 15) & 1, e = (hbits >> 10) & 31, m = hbits & 1023;
        float v = e == 0 ? std::ldexp((float)m, -24) : e == 31 ? (m ? NAN : INFINITY) : std::ldexp((float)(m | 1024), (int)e - 25);
        return s ? -v : v;
    }
    case 9: return reinterpret_cast<const float *>(p)[i];
    default: return 0.0f;
    }
}
static uint32_t attr_size(uint32_t fmt) { return fmt <= 1 || fmt == 4 || fmt == 5 ? 1 : fmt == 9 ? 4 : 2; }

// O GoW empacota vértices sem alinhamento: stride 19, com half floats nos bytes 3 e 11. O Vulkan exige que o
// endereço de cada componente seja múltiplo do tamanho dele; a NVIDIA lê assim mesmo, a AMD (RADV, AMDVLK, Steam
// Deck) busca do endereço arredondado e o vértice vira lixo: cores de arco-íris por triângulo na geometria
// iluminada (captura F9 de uma RX 9070 XT, quadro 27790: 610 de 675 desenhos). Os streams com atributo
// desalinhado são copiados para um layout alinhado a 4 bytes (só os atributos usados, na mesma ordem).
// hash rápido de um trecho de memória (8 bytes por vez): conferir se o vértice mudou
static uint64_t hash_rapido(const uint8_t *p, size_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        std::memcpy(&w, p + i, 8);
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
    }
    uint64_t w = 0;
    std::memcpy(&w, p + i, n - i);
    h = (h ^ w) * 0xc4ceb9fe1a85ec53ull;
    return h ^ (h >> 29);
}

// O "1" do quarto componente em cada formato (o que o Vulkan põe no w quando o formato tem 3 componentes)
static void attr_one(uint8_t *p, uint32_t fmt) {
    switch (fmt) {
    case 0: case 1: p[0] = 1; break;
    case 2: case 3: { const uint16_t v = 1; std::memcpy(p, &v, 2); break; }
    case 4: p[0] = 255; break;
    case 5: p[0] = 127; break;
    case 6: { const uint16_t v = 65535; std::memcpy(p, &v, 2); break; }
    case 7: { const uint16_t v = 32767; std::memcpy(p, &v, 2); break; }
    case 8: { const uint16_t v = 0x3C00; std::memcpy(p, &v, 2); break; }
    case 9: { const float v = 1.f; std::memcpy(p, &v, 4); break; }
    default: break;
    }
}

// expand (por atributo, na ordem de attrs): formato de 3 componentes que a GPU não lê como vértice (o driver da
// Qualcomm não tem R8G8B8/R16G16B16) vai com 4, o quarto = 1. Antes, um atributo assim mandava o desenho inteiro
// para a conversão em float na CPU (4 a 10 ms por quadro numa Adreno 619).
static void realign_streams(std::vector<gvk::VertexStream> &streams, std::vector<gvk::VertexAttr> &attrs, uint32_t nv,
                            std::vector<std::vector<uint8_t>> &store, const std::vector<uint8_t> *expand = nullptr) {
    static const bool off = getenv("VITART_VK_NO_REALIGN") != nullptr; // comparação: o layout cru como antes
    struct Realinhado {
        uint64_t h = 0;
        std::vector<uint8_t> out;
    };
    static thread_local std::unordered_map<uint64_t, Realinhado> cache;
    static thread_local size_t cache_bytes = 0;
    // teto de memória: esvazia antes de olhar os streams deste desenho (nenhum ponteiro dele aponta para o cache ainda;
    // os desenhos anteriores já foram copiados para o anel pelo gvk::draw)
    if (cache_bytes > (96u << 20) || cache.size() > 20000) cache.clear(), cache_bytes = 0;
    for (uint32_t b = 0; b < streams.size(); b++) {
        gvk::VertexStream &st = streams[b];
        bool bad = false, alarga = false;
        std::vector<gvk::VertexAttr *> mine;
        std::vector<uint8_t> exp_mine;
        for (size_t ai = 0; ai < attrs.size(); ai++) {
            gvk::VertexAttr &a = attrs[ai];
            if (a.stream != b) continue;
            mine.push_back(&a);
            const uint8_t e = expand && ai < expand->size() ? (*expand)[ai] : 0;
            exp_mine.push_back(e);
            if (e) alarga = true;
            const uint32_t cs = attr_size(a.fmt);
            if (a.offset % cs || st.stride % cs) bad = true;
        }
        if (off && !alarga) continue;
        if ((!bad && !alarga) || mine.empty()) continue;
        {   // em ordem de offset, levando junto a marca de alargar
            std::vector<size_t> ord(mine.size());
            for (size_t i = 0; i < ord.size(); i++) ord[i] = i;
            std::sort(ord.begin(), ord.end(), [&](size_t x, size_t y) { return mine[x]->offset < mine[y]->offset; });
            std::vector<gvk::VertexAttr *> m2;
            std::vector<uint8_t> e2;
            for (size_t i : ord) m2.push_back(mine[i]), e2.push_back(exp_mine[i]);
            mine.swap(m2), exp_mine.swap(e2);
        }
        std::vector<uint32_t> old_off(mine.size()), bytes(mine.size()), copia(mine.size());
        uint32_t cur = 0;
        for (size_t i = 0; i < mine.size(); i++) {
            old_off[i] = mine[i]->offset;
            const uint32_t cs = attr_size(mine[i]->fmt);
            bytes[i] = cs * mine[i]->comps;             // no layout novo (4 componentes se alargado)
            copia[i] = exp_mine[i] == 1 ? cs * 3 : bytes[i]; // o que vem do vértice original
            mine[i]->offset = cur;
            cur = (cur + bytes[i] + 3) & ~3u;
        }
        const uint32_t ns = cur ? cur : 4;
        // Cache por conteúdo: as malhas do GoW (vértices de 11 e 19 bytes) são as mesmas quadro após quadro, e
        // copiar cada vértice atributo por atributo em todo desenho custava 4 a 10 ms por quadro numa Adreno 619.
        // Conferir o conteúdo (hash rápido do trecho de origem) é várias vezes mais barato que refazer a cópia.
        static const bool sem_cache = getenv("VITART_VK_NO_REALIGN_CACHE") != nullptr;
        uint64_t chave = ((uint64_t)(uintptr_t)st.data * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)st.stride << 1) ^ ((uint64_t)nv << 20) ^
                         ((uint64_t)ns << 48);
        for (size_t i = 0; i < mine.size(); i++)
            chave = (chave ^ (old_off[i] | (uint64_t)copia[i] << 12 | (uint64_t)exp_mine[i] << 24 | (uint64_t)mine[i]->offset << 32 |
                              (uint64_t)mine[i]->fmt << 48)) * 1099511628211ull;
        const uint64_t hs = sem_cache ? 0 : hash_rapido(st.data, st.size);
        if (!sem_cache) {
            auto it = cache.find(chave);
            if (it != cache.end() && it->second.h == hs && it->second.out.size() == (size_t)nv * ns) {
                st.data = it->second.out.data();
                st.stride = ns;
                st.size = (uint32_t)it->second.out.size();
                continue;
            }
        }
        std::vector<uint8_t> &dst = sem_cache ? store.emplace_back((size_t)nv * ns, 0) : cache[chave].out;
        if (!sem_cache) {
            cache_bytes -= std::min(cache_bytes, dst.size());
            dst.assign((size_t)nv * ns, 0);
            cache_bytes += dst.size();
            cache[chave].h = hs;
        }
        for (uint32_t v = 0; v < nv; v++) {
            const uint8_t *src = st.data + (size_t)v * st.stride;
            uint8_t *out = dst.data() + (size_t)v * ns;
            for (size_t i = 0; i < mine.size(); i++) {
                if (exp_mine[i] & 0x10) { // formato sem suporte: este atributo vira float (o resto segue cru)
                    const uint32_t f0 = exp_mine[i] & 0x0F;
                    float *o = reinterpret_cast<float *>(out + mine[i]->offset);
                    for (uint32_t ch = 0; ch < mine[i]->comps; ch++) o[ch] = attr_value(src + old_off[i], f0, ch);
                    continue;
                }
                std::memcpy(out + mine[i]->offset, src + old_off[i], copia[i]);
                if (exp_mine[i] == 1) attr_one(out + mine[i]->offset + copia[i], mine[i]->fmt);
            }
        }
        static bool avisou = false;
        if (!avisou) {
            avisou = true;
            vt::logf("vitart: vértices desalinhados realinhados (stride %u -> %u; exigência do Vulkan, a AMD lê lixo sem isso)",
                     st.stride, ns);
        }
        st.data = dst.data();
        st.stride = ns;
        st.size = (uint32_t)dst.size();
    }
}

// Texto na proporção certa. A interface (FLP) é feita para 4:3 e o jogo estica tudo na largura do alvo 16:9; as
// letras saíam 1,33x mais largas. O shader da interface repassa a posição (a CPU do jogo já manda em coordenada
// de tela), então dá para estreitar aqui, numa cópia dos vértices: os glifos de cada desenho com o atlas da fonte
// viram linhas (triângulos ligados = um glifo; glifos lado a lado na mesma altura = uma linha) e cada linha
// encolhe na largura em volta da âncora: o centro se ela está centralizada na tela, senão a borda do lado em que
// está. Espaçamento e alinhamento continuam os do jogo; molduras, barras e ícones de malha ficam como estão.
// VITART_TEXTO_ESTICADO=1 desliga.
// Shader que repassa a posição (a interface: a CPU do jogo já manda em coordenada de tela): location do atributo
// "position" e nenhuma matriz nos uniforms; -1 se não é. Em cache por programa.
static int ui_pos_attr(uint32_t prog) {
    static std::unordered_map<uint32_t, int> cache;
    auto it = cache.find(prog);
    if (it != cache.end()) return it->second;
    int pos = -1, k = 0;
    bool matriz = false;
    std::string nomes;
    const uint32_t np = rd32(prog + 0x24);
    for (uint32_t i = 0; i < np; i++) {
        const uint32_t p = gxp_param(prog, i);
        const uint32_t cat = *ptr<uint8_t>(p + 4) & 15;
        std::string name = gstr(p + rd32(p));
        nomes += (nomes.empty() ? "" : " ") + name;
        for (char &ch : name) ch = (char)std::tolower((unsigned char)ch);
        if (cat == 0) {
            if (pos < 0 && name.find("position") != std::string::npos) pos = k;
            k++;
        } else if (cat == 1 && (name.find("proj") != std::string::npos || name.find("transform") != std::string::npos ||
                                name.find("world") != std::string::npos || name.find("view") != std::string::npos ||
                                name.find("mat") != std::string::npos)) {
            matriz = true;
        }
    }
    if (matriz) pos = -1;
    if (getenv("VITART_UI_LOG") && pos >= 0) logf("vitart: shader de interface 0x%08x: %s", prog, nomes.c_str());
    return cache[prog] = pos;
}
// o HUD de verdade é o FlashUI (atributos aPosition/aTexCoord); os "input.position" são passes do motor (névoa,
// resolve, sombras) que já cobrem a tela larga
static bool flash_ui(uint32_t prog) {
    static std::unordered_map<uint32_t, bool> cache;
    auto it = cache.find(prog);
    if (it != cache.end()) return it->second;
    bool r = false;
    const uint32_t np = rd32(prog + 0x24);
    for (uint32_t i = 0; i < np; i++) {
        const uint32_t p = gxp_param(prog, i);
        if ((*ptr<uint8_t>(p + 4) & 15) == 0 && !std::strcmp(gstr(p + rd32(p)), "aPosition")) r = true;
    }
    return cache[prog] = r;
}
static void squeeze_text(gvk::Draw &d, uint32_t prog, std::vector<uint8_t> &copy) {
    static const bool off = getenv("VITART_TEXTO_ESTICADO") != nullptr;
    if (off || !d.target_w || !d.target_h || !d.vertex_count || !d.index_data) return;
    const float s = (4.f / 3.f) / ((float)d.target_w / (float)d.target_h);
    if (s > 0.99f) return; // alvo 4:3 (ou mais estreito): nada esticado
    const int pos = ui_pos_attr(prog);
    if (pos < 0) return;
    if (squeeze_text_lines(d, pos, s, copy)) g_text_draws++;
}

// Ultrawide (gvk::aspect_widen): nos alvos de tela, a projeção dos shaders 3D ganha campo de visão na largura (a linha
// x de g_Projection / g_ViewProjection dividida por W, numa cópia dos uniforms) e o HUD encolhe de volta, preso ao
// lado em que está (squeeze_hud_x). O guest continua desenhando nos 720x408 dele; o host é W vezes mais largo.
static uint64_t g_uw_proj = 0, g_uw_hud = 0;
static HudGrupos g_hud2d, g_hud3d; // caixas do HUD por quadro: o lado é o da linha/painel, não o de cada desenho
static bool alvo_de_tela_g(uint32_t w, uint32_t h) { return h && w * 100 >= h * 170 && w * 100 <= h * 182; }
// HUD 3D (o do GoW1 é geometria com g_Projection presa à câmera, ~14 unidades à frente): os vértices vão para a tela
// na CPU com g_Transforms[0] e a projeção original. Peça perto da câmera, sem gravar profundidade e que não cobre a tela
// = HUD; devolve o lado (-1 borda esquerda, 1 direita, 0 centro) ou 2 se não é HUD.
static int ancora_hud_3d(const gvk::Draw &d, uint32_t vprog, uint32_t vuniform, uint32_t words, const pbr::VertexInfo &vi,
                         const float *P, const int *xr, const int *wr, const int *yr) {
    if (d.depth_write || !d.vertex_count || d.vertex_count > 4096) return 2;
    int loc = -1, k = 0;
    const uint32_t np = rd32(vprog + 0x24);
    for (uint32_t i = 0; i < np; i++) {
        const uint32_t pp = gxp_param(vprog, i);
        if ((*ptr<uint8_t>(pp + 4) & 15) != 0) continue;
        std::string name = gstr(pp + rd32(pp));
        for (char &ch : name) ch = (char)std::tolower((unsigned char)ch);
        if (loc < 0 && name.find("pos") != std::string::npos) loc = k;
        k++;
    }
    if (loc < 0) return 2;
    const float *T = vi.transforms >= 0 && (uint32_t)vi.transforms + 16 <= words ? ptr<float>(vuniform) + vi.transforms : nullptr;
    const uint8_t *base = nullptr;
    uint32_t stride = 0, fmt = 9;
    const float *cpu = nullptr;
    if (d.raw_attrs.empty()) {
        if ((uint32_t)loc >= d.attr_count) return 2;
        cpu = d.attrs + (size_t)loc * d.vertex_count * 4;
    } else {
        const gvk::VertexAttr *a = nullptr;
        for (const auto &x : d.raw_attrs)
            if (x.location == (uint32_t)loc) a = &x;
        if (!a || a->comps < 3) return 2;
        const gvk::VertexStream &st = d.raw_streams[a->stream];
        base = st.data + a->offset, stride = st.stride, fmt = a->fmt;
    }
    float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
    static const uint32_t dq = getenv("VITART_UI_LOG_QUADRO") ? (uint32_t)atoi(getenv("VITART_UI_LOG_QUADRO")) : 0;
    const bool diag = dq && g_present_frame.load() + 1 >= dq && g_present_frame.load() <= dq + 1;
    for (uint32_t v = 0; v < d.vertex_count; v++) {
        float q[3];
        for (int c = 0; c < 3; c++) q[c] = cpu ? cpu[4 * v + c] : attr_value(base + (size_t)v * stride, fmt, c);
        float e[4] = {q[0], q[1], q[2], 1.f};
        if (T)
            for (int r = 0; r < 3; r++) e[r] = T[r] * q[0] + T[4 + r] * q[1] + T[8 + r] * q[2] + T[12 + r];
        z0 = std::min(z0, e[2]), z1 = std::max(z1, e[2]);
        if (!diag && z1 - z0 > 0.5f) return 2; // não é plana: cenário (sai cedo, isto roda em todo desenho sem profundidade)
        if (!std::isfinite(e[2])) return 2;
        const float cx = P[xr[0]] * e[0] + P[xr[1]] * e[1] + P[xr[2]] * e[2] + P[xr[3]];
        const float cw = P[wr[0]] * e[0] + P[wr[1]] * e[1] + P[wr[2]] * e[2] + P[wr[3]];
        if (!(cw > 1e-4f)) { if (!diag) return 2; continue; }
        x0 = std::min(x0, cx / cw), x1 = std::max(x1, cx / cw);
        const float cy = P[yr[0]] * e[0] + P[yr[1]] * e[1] + P[yr[2]] * e[2] + P[yr[3]];
        y0 = std::min(y0, cy / cw), y1 = std::max(y1, cy / cw);
    }
    if (diag)
        if (FILE *lf = std::fopen("hud3d.log", "a"))
            std::fprintf(lf, "%08x nv %u z %.1f..%.1f x %.2f..%.2f T %d fmt %u P x[%.3f %.3f %.3f %.3f] w[%.3f %.3f %.3f %.3f]%c", vprog,
                         d.vertex_count, z0, z1, x0, x1, T ? 1 : 0, fmt, P[xr[0]], P[xr[1]], P[xr[2]], P[xr[3]], P[wr[0]], P[wr[1]],
                         P[wr[2]], P[wr[3]], 10),
                std::fclose(lf);
    if (x0 > x1 || x1 - x0 >= 1.9f || z1 - z0 > 0.5f) return 2; // HUD = peça plana (sprites expandidos no shader)
    // profundidade do HUD: a mais repetida entre as peças planas do quadro anterior (no GoW1, -1128,3); partículas
    // também são planas, mas cada uma numa profundidade
    // pontuação por profundidade com esquecimento (10% por quadro): o HUD aparece todo quadro na mesma, partículas não
    static uint32_t quadro = UINT32_MAX;
    static std::map<int, float> pontos;
    static float hud_z = NAN;
    if (const uint32_t f = g_present_frame.load(); f != quadro) {
        float melhor = 0;
        float z = NAN;
        for (auto it = pontos.begin(); it != pontos.end();) {
            it->second *= 0.9f;
            if (it->second > melhor) melhor = it->second, z = (float)it->first / 10.f;
            it = it->second < 0.05f ? pontos.erase(it) : std::next(it);
        }
        hud_z = melhor >= 4.f ? z : NAN, quadro = f;
    }
    pontos[(int)std::lround(z0 * 10.f)] += 1.f;
    if (!(std::fabs(z0 - hud_z) < 1.f)) return 2;
    // lado pelo grupo (a linha de texto, o painel) que esta peça formava com as outras no quadro anterior: o GoW1 manda
    // uma letra ou um trecho por desenho
    g_hud3d.quadro(g_present_frame.load());
    float gx0 = x0, gx1 = x1;
    g_hud3d.expandir(gx0, gx1, y0, y1);
    const float c = 0.5f * (gx0 + gx1);
    const int r = (gx0 < -0.02f && gx1 > 0.02f) || std::fabs(c) <= 0.1f ? 0 : c < 0 ? -1 : 1;
    if (diag)
        if (FILE *lf = std::fopen("hud3d.log", "a")) std::fprintf(lf, "  plano z %.1f hud_z %.1f -> %d%c", z0, hud_z, r, 10), std::fclose(lf);
    return r;
}
static uint64_t g_uw_hud3d = 0, g_uw_wvp = 0, g_uw_wvp_falhou = 0, g_uw_centro = 0, g_uw_orto = 0;

// Programa de vértice do Scaleform (o HUD e os menus do SFxT): uniforms texgen/cxmul/cxadd/vfuniforms/mvp
static bool scaleform_vs(uint32_t prog) {
    static std::unordered_map<uint32_t, bool> cache;
    auto it = cache.find(prog);
    if (it != cache.end()) return it->second;
    bool r = false;
    const uint32_t np = rd32(prog + 0x24);
    for (uint32_t i = 0; i < np && !r; i++) {
        const uint32_t p = gxp_param(prog, i);
        if ((*ptr<uint8_t>(p + 4) & 15) != 1) continue;
        const char *n = gstr(p + rd32(p));
        r = !std::strcmp(n, "texgen") || !std::strcmp(n, "cxmul") || !std::strcmp(n, "cxadd") || !std::strcmp(n, "vfuniforms") ||
            !std::strcmp(n, "mvp") || !std::strcmp(n, "vbatch");
    }
    return cache[prog] = r;
}

// Matriz ortográfica (o HUD da luta do SFxT): a linha w é (0, 0, 0, 1). Devolve os índices da linha x na ordem em
// que ela está guardada.
static bool linha_x_orto(const float *m, int idx[4]) {
    auto e = [](float a, float b) { return std::fabs(a - b) < 1e-5f; };
    if (e(m[12], 0) && e(m[13], 0) && e(m[14], 0) && e(m[15], 1)) { for (int c = 0; c < 4; c++) idx[c] = c; return true; }
    if (e(m[3], 0) && e(m[7], 0) && e(m[11], 0) && e(m[15], 1)) { for (int c = 0; c < 4; c++) idx[c] = 4 * c; return true; }
    return false;
}
// Largura em clip (-1..1) do desenho com a linha x dada: os vértices de IN.Position na CPU. -1 se não deu para ler.
static float largura_clip(const gvk::Draw &d, uint32_t vprog, const float *m, const int idx[4]) {
    if (!d.vertex_count || d.vertex_count > 8192) return -1;
    int loc = -1, k = 0;
    const uint32_t np = rd32(vprog + 0x24);
    for (uint32_t i = 0; i < np; i++) {
        const uint32_t pp = gxp_param(vprog, i);
        if ((*ptr<uint8_t>(pp + 4) & 15) != 0) continue;
        if (loc < 0 && !std::strcmp(gstr(pp + rd32(pp)), "IN.Position")) loc = k;
        k++;
    }
    if (loc < 0) return -1;
    const float *cpu = nullptr;
    const uint8_t *base = nullptr;
    uint32_t stride = 0, fmt = 9, comps = 3;
    if (d.raw_attrs.empty()) {
        if ((uint32_t)loc >= d.attr_count) return -1;
        cpu = d.attrs + (size_t)loc * d.vertex_count * 4;
    } else {
        const gvk::VertexAttr *a = nullptr;
        for (const auto &x : d.raw_attrs)
            if (x.location == (uint32_t)loc) a = &x;
        if (!a) return -1;
        const gvk::VertexStream &st = d.raw_streams[a->stream];
        base = st.data + a->offset, stride = st.stride, fmt = a->fmt, comps = a->comps;
    }
    float x0 = 1e30f, x1 = -1e30f;
    for (uint32_t v = 0; v < d.vertex_count; v++) {
        float q[4] = {0, 0, 0, 1};
        for (uint32_t c = 0; c < 3 && c < (cpu ? 3u : comps); c++) q[c] = cpu ? cpu[4 * v + c] : attr_value(base + (size_t)v * stride, fmt, (int)c);
        const float x = m[idx[0]] * q[0] + m[idx[1]] * q[1] + m[idx[2]] * q[2] + m[idx[3]];
        if (!std::isfinite(x)) continue;
        x0 = std::min(x0, x), x1 = std::max(x1, x);
    }
    return x0 <= x1 ? x1 - x0 : -1;
}

// Linha x (os 4 índices) de uma matriz mundo -> clip em perspectiva guardada em qualquer ordem: nas linhas lógicas
// x, y, z, w, as partes xyz de z e w são paralelas (as duas vêm do eixo z da câmera) e x é mais curta que y (na
// proporção do jogo, x = y / aspecto). Testa as linhas guardadas em m[4r..] e em m[r], m[r+4].... false se não é
// perspectiva (orto, 2D): fica como está.
static bool linha_x_wvp(const float *m, int idx[4]) {
    for (int ordem = 0; ordem < 2; ordem++) {
        float L[4][4];
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++) L[r][c] = ordem == 0 ? m[4 * r + c] : m[r + 4 * c];
        auto norma = [&](int r) { return std::sqrt(L[r][0] * L[r][0] + L[r][1] * L[r][1] + L[r][2] * L[r][2]); };
        const float nz = norma(2), nw = norma(3), nx = norma(0), ny = norma(1);
        if (!(nz > 1e-6f && nw > 1e-6f && nx > 1e-6f && ny > 1e-6f) || !std::isfinite(nz + nw + nx + ny)) continue;
        const float cosz = std::fabs(L[2][0] * L[3][0] + L[2][1] * L[3][1] + L[2][2] * L[3][2]) / (nz * nw);
        if (cosz < 0.999f || !(nx < ny)) continue;
        for (int c = 0; c < 4; c++) idx[c] = ordem == 0 ? c : 4 * c;
        return true;
    }
    return false;
}

static void ultrawide(gvk::Draw &d, uint32_t vprog, uint32_t vuniform, uint32_t vsize, std::vector<uint8_t> &uni_copy,
                      std::vector<uint8_t> &pos_copy) {
    const float W = gvk::aspect_widen();
    if (static int diag = getenv("VITART_UI_LOG") ? 3000 : 0; diag > 0 && flash_ui(vprog)) {
        static int conta = 0;
        if (++conta % 7 == 0) {
            diag--;
            uint32_t tex = 0;
            for (const auto &t : d.textures) tex = tex ? tex : t.target_addr;
            if (FILE *lf = std::fopen("hud_alvos.log", "a"))
                std::fprintf(lf, "alvo %08x %ux%u, lê alvo %08x, %u vértices, quadro %u\n", d.target_addr, d.target_w, d.target_h, tex,
                             d.vertex_count, g_present_frame.load()),
                    std::fclose(lf);
        }
    }
    if (std::fabs(W - 1.f) < 0.002f || !alvo_de_tela_g(d.target_w, d.target_h)) return;
    if (scaleform_vs(vprog)) { // HUD do SFxT: na faixa central, igual ao do Vita
        d.centro_original = true;
        g_uw_centro++;
        return;
    }
    if (const pbr::VertexInfo &wv = pbr_prog(vprog).vi; wv.wvp >= 0) { // SFxT: g_mWVP_VS
        if (!vuniform || (uint32_t)wv.wvp + 16 > vsize / 4) return;
        int ix[4];
        if (!linha_x_wvp(ptr<float>(vuniform) + wv.wvp, ix)) {
            // ortográfica: o HUD da luta. Fica na largura do Vita, centrado (igual ao original); o que cobre a tela
            // toda (fundos e passes de tela cheia) continua ocupando a largura nova
            const float *mo = ptr<float>(vuniform) + wv.wvp;
            if (!linha_x_orto(mo, ix)) { g_uw_wvp_falhou++; return; }
            const float lc = largura_clip(d, vprog, mo, ix);
            if (lc < 0 || lc >= 1.9f) { g_uw_wvp_falhou++; return; }
            g_uw_orto++;
        } else g_uw_wvp++;
        uni_copy.assign(ptr<uint8_t>(vuniform), ptr<uint8_t>(vuniform) + vsize);
        float *m = reinterpret_cast<float *>(uni_copy.data()) + wv.wvp;
        for (int i : ix) m[i] /= W;
        d.vert_uniforms = uni_copy.data();
        return;
    }
    const int pos = ui_pos_attr(vprog);
    if (pos >= 0) {
        if (flash_ui(vprog)) {
            g_hud2d.quadro(g_present_frame.load());
            if (squeeze_hud_x(d, pos, 1.f / W, pos_copy, &g_hud2d)) g_uw_hud++;
        }
        return;
    }
    if (!vuniform || !vsize) return;
    const pbr::VertexInfo &vi = pbr_prog(vprog).vi;
    const uint32_t words = vsize / 4;
    int base = -1, idx[4] = {0, 4, 8, 12};
    auto wrow = [](const float *m, int a, int b, int c, int e) {
        const float z = std::fabs(m[c]);
        if (!(z > 1e-6f) || !std::isfinite(z)) return false;
        return std::fabs(m[a]) < 1e-3f * z && std::fabs(m[b]) < 1e-3f * z && std::fabs(m[e]) < 1e-3f * z;
    };
    if (vi.proj >= 0 && (uint32_t)vi.proj + 16 <= words) {
        const float *m = ptr<float>(vuniform) + vi.proj;
        if (wrow(m, 3, 7, 11, 15)) base = vi.proj;                                       // colunas: x = 0, 4, 8, 12
        else if (wrow(m, 12, 13, 14, 15)) base = vi.proj, idx[1] = 1, idx[2] = 2, idx[3] = 3; // linhas: x = 0..3
    } else if (vi.view_proj >= 0 && (uint32_t)vi.view_proj + 16 <= words) {
        base = vi.view_proj; // GoW2: mundo -> clip pronto, em colunas (o mesmo uso do enemy_hp.cpp)
    }
    if (static const uint32_t dq = getenv("VITART_UI_LOG_QUADRO") ? (uint32_t)atoi(getenv("VITART_UI_LOG_QUADRO")) : 0; dq && g_present_frame.load() + 2 >= dq && g_present_frame.load() <= dq + 2) {
        std::string nomes;
        const uint32_t np = rd32(vprog + 0x24);
        for (uint32_t i = 0; i < np; i++) {
            const uint32_t p = gxp_param(vprog, i);
            nomes += std::string(" ") + gstr(p + rd32(p));
        }
        const float *m = ptr<float>(vuniform) + base;
        if (FILE *lf = std::fopen("hud_proj.log", "a"))
            std::fprintf(lf, "proj %08x %u vert prof %u/%d tf %s:%s%c", vprog, d.vertex_count, d.depth_func, (int)d.depth_write,
                         [&] {
                             static char b[220];
                             b[0] = 0;
                             if (vi.transforms >= 0 && (uint32_t)vi.transforms + 16 <= words) {
                                 const float *t = ptr<float>(vuniform) + vi.transforms;
                                 std::snprintf(b, sizeof b, "c(%.1f %.1f %.1f) l(%.1f %.1f %.1f)", t[12], t[13], t[14], t[3], t[7], t[11]);
                             }
                             return b;
                         }(),
                         nomes.c_str(), 10),
                std::fclose(lf);
    }
    if (base < 0) return;
    // HUD 3D preso à borda: x' = x / W + âncora * (1 - 1/W) * w (estreita em volta da borda, não do centro)
    int anc = 0;
    if (base == vi.proj) {
        const int wr_c[4] = {3, 7, 11, 15}, wr_l[4] = {12, 13, 14, 15};
        const int *wr = idx[1] == 4 ? wr_c : wr_l;
        const int yr_c[4] = {1, 5, 9, 13}, yr_l[4] = {4, 5, 6, 7};
        const int a = ancora_hud_3d(d, vprog, vuniform, words, vi, ptr<float>(vuniform) + base, idx, wr, idx[1] == 4 ? yr_c : yr_l);
        if (a != 2) anc = a, g_uw_hud3d++;
    }
    uni_copy.assign(ptr<uint8_t>(vuniform), ptr<uint8_t>(vuniform) + vsize);
    float *m = reinterpret_cast<float *>(uni_copy.data()) + base;
    if (anc) {
        const int wr_c[4] = {3, 7, 11, 15}, wr_l[4] = {12, 13, 14, 15};
        const int *wr = idx[1] == 4 ? wr_c : wr_l;
        for (int i = 0; i < 4; i++) m[idx[i]] = m[idx[i]] / W + (float)anc * (1.f - 1.f / W) * m[wr[i]];
    } else {
        for (int i : idx) m[i] /= W;
    }
    d.vert_uniforms = uni_copy.data();
    g_uw_proj++;
}

static uint64_t g_two_sided_draws = 0;
// Uniform do buffer padrão de um programa pelo nome: o índice em floats (ou -1). Guardado por programa.
static int uniform_padrao(uint32_t prog, const char *nome) {
    static std::mutex m;
    static std::map<std::pair<uint32_t, std::string>, int> cache;
    std::lock_guard<std::mutex> lk(m);
    auto k = std::make_pair(prog, std::string(nome));
    auto it = cache.find(k);
    if (it != cache.end()) return it->second;
    int r = -1;
    const uint32_t np = rd32(prog + 0x24);
    for (uint32_t i = 0; i < np && i < 256; i++) {
        const uint32_t pp = gxp_param(prog, i);
        if ((*ptr<uint8_t>(pp + 4) & 15) != 1 || (*ptr<uint8_t>(pp + 5) >> 4) != 14) continue;
        if (!std::strcmp(gstr(pp + rd32(pp)), nome)) r = (int)rd32(pp + 12);
    }
    return cache[k] = r;
}
// Sombreado de pincel dos personagens (g_Brush_PS): VITART_BRUSH=a,b,c,d multiplica cada componente (teste) e
// pincel_forca() (o menu) multiplica o conjunto escolhido. Cópia dos uniforms do fragmento, válida até o gvk::draw.
// O 2º componente é a força dos traços de tinta nos vincos (medido: 4x dá o pincel da versão de PS3; no Vita ~0,16).
float g_pincel[4] = {1, 1, 1, 1};
std::atomic<bool> g_pincel_on{false};
static void pincel(gvk::Draw &d, uint32_t fprog, std::vector<uint8_t> &copia) {
    static const bool teste = [] {
        const char *e = getenv("VITART_BRUSH");
        if (e) std::sscanf(e, "%f,%f,%f,%f", &g_pincel[0], &g_pincel[1], &g_pincel[2], &g_pincel[3]);
        return e != nullptr;
    }();
    if (!teste && g_pincel_on) g_pincel[0] = 1, g_pincel[1] = 3, g_pincel[2] = 1, g_pincel[3] = 1;
    if ((!teste && !g_pincel_on) || !d.frag_uniforms || !d.frag_uniforms_size) return;
    const int r = uniform_padrao(fprog, "g_Brush_PS");
    if (r < 0 || (uint32_t)(r + 4) * 4 > d.frag_uniforms_size) return;
    copia.assign(d.frag_uniforms, d.frag_uniforms + d.frag_uniforms_size);
    float *v = reinterpret_cast<float *>(copia.data()) + r;
    static int log = 0;
    if (teste && log++ < 3) logf("vitart: g_Brush_PS = %g %g %g %g (x %g %g %g %g)", v[0], v[1], v[2], v[3], g_pincel[0], g_pincel[1], g_pincel[2], g_pincel[3]);
    { // que shader e que texturas (a 2ª deve ser a do pincel)
        static std::set<uint32_t> vistos;
        if (teste && vistos.size() < 12 && vistos.insert(fprog).second) {
            std::string tx;
            for (const auto &t : d.textures) {
                char b[96];
                std::snprintf(b, sizeof b, " [%ux%u alvo %08x chave %016llx]", t.width, t.height, t.target_addr, (unsigned long long)t.key);
                tx += b;
            }
            logf("vitart: pincel: programa 0x%08x spv %s, %zu texturas:%s", fprog, spv_name(fprog).c_str(), d.textures.size(), tx.c_str());
        }
    }
    // VITART_BRUSH_ALTERNA=1: liga e desliga a cada 300 quadros (compara os mesmos lutadores na mesma luta)
    static const bool alterna = getenv("VITART_BRUSH_ALTERNA") != nullptr;
    if (!alterna || (vt::present_count() / 300) % 2 == 1)
        for (int i = 0; i < 4; i++) v[i] *= g_pincel[i];
    d.frag_uniforms = copia.data();
}
static const bool g_dbg_zalways = getenv("VITART_DBG_ZALWAYS") != nullptr;
static void vk_draw_impl(Context &c, uint32_t prim, uint32_t itype, uint32_t idata, uint32_t icount);
static void vk_draw(Context &c, uint32_t prim, uint32_t itype, uint32_t idata, uint32_t icount) {
    if (c.pular && c.in_scene) return;
    const uint64_t t0 = now_ns();
    vk_draw_impl(c, prim, itype, idata, icount);
    g_t_draw += now_ns() - t0;
}
static void vk_draw_impl(Context &c, uint32_t prim, uint32_t itype, uint32_t idata, uint32_t icount) {
    std::shared_ptr<VertexProgram> vp;
    std::shared_ptr<FragmentProgram> fp;
    {
        const std::lock_guard<std::mutex> lock(g_gxm_mutex);
        auto v = g_vprogs.find(c.vprog);
        auto f = g_fprogs.find(c.fprog);
        if (v != g_vprogs.end()) vp = v->second;
        if (f != g_fprogs.end()) fp = f->second;
    }
    const uint32_t cs = c.scene.color_surface;
    // Cena só de profundidade (mapa de sombra): o alvo é a própria superfície de profundidade, com uma cor de
    // enfeite do tamanho do render target.
    const uint32_t ds_only = !cs && c.scene.depth_surface && c.scene.render_target ? c.scene.depth_surface : 0;
    static const uint32_t dbg_fp_entrada = getenv("VITART_DBG_FP") ? (uint32_t)strtoul(getenv("VITART_DBG_FP"), nullptr, 16) : 0;
    if (dbg_fp_entrada && fp && fp->program == dbg_fp_entrada) {
        static int n = 0;
        if (n++ % 200 == 0) logf("dbg fp entrada: vp %d cs %08x ds %08x icount %u", vp ? 1 : 0, cs, c.scene.depth_surface, icount);
    }
    if (!vp || !fp || (!cs && !ds_only) || !icount) return;
    // VITART_DBG_PULA_VP=<hex>: não desenha o que usa este programa de vértice (bisseção de defeitos de imagem)
    static const std::vector<uint32_t> pula_list = []() {
        std::vector<uint32_t> r;
        const char *env = getenv("VITART_DBG_PULA_VP");
        while (env && *env) {
            char *end = nullptr;
            unsigned long v = strtoul(env, &end, 16);
            if (end == env) break;
            if (v) r.push_back((uint32_t)v);
            env = (*end == ',') ? end + 1 : nullptr;
        }
        return r;
    }();
    if (!pula_list.empty() && std::find(pula_list.begin(), pula_list.end(), vp->program) != pula_list.end())
        return;
    const std::lock_guard<std::mutex> lock(g_vk_mutex);
    auto vs = spv_of(vp->program), fs = spv_of(fp->program);
    if (!vs || !fs) {
        g_vk_skipped++;
        if (census()) g_census["sem shader"]++;
        return;
    }
    const uint64_t t_idx0 = now_ns();
    const uint32_t kind = prim >> 26; // 0 triângulos, 3 faixa, 4 leque (linhas e pontos ficam de fora)
    const uint32_t isz = (itype & 0x01000000u) ? 4 : 2;
    // Os índices do jogo vão para a GPU como estão (16 ou 32 bits), com a topologia nativa (lista, faixa,
    // leque); só a faixa de vértices usada é enviada e o deslocamento vira o vertexOffset do desenho.
    if (census()) g_census["primitiva " + std::to_string(kind) + (kind == 0 || kind == 3 || kind == 4 ? "" : " (pulada)")]++;
    if (kind != 0 && kind != 3 && kind != 4) return;
    const uint32_t nidx = kind == 0 ? icount / 3 * 3 : icount;
    if (nidx < 3) return;
    uint32_t maxi = 0, mini = UINT32_MAX;
    if (isz == 4) {
        const uint32_t *ix = ptr<uint32_t>(idata);
        for (uint32_t i = 0; i < nidx; i++) maxi = std::max(maxi, ix[i]), mini = std::min(mini, ix[i]);
    } else {
        const uint16_t *ix = ptr<uint16_t>(idata);
        uint32_t lo = 0xFFFF, hi = 0;
        for (uint32_t i = 0; i < nidx; i++) hi = std::max<uint32_t>(hi, ix[i]), lo = std::min<uint32_t>(lo, ix[i]);
        maxi = hi, mini = lo;
    }
    maxi -= mini;
    if (maxi > (1u << 20)) return;
    const uint32_t nv = maxi + 1;

    const uint64_t t_attr0 = now_ns();
    g_t_idx += t_attr0 - t_idx0;
    // Atributos: location k = k-ésimo parâmetro de entrada (categoria 0), ligado pelo índice de recurso.
    // vetores de rascunho reaproveitados entre desenhos (alocar e soltar a cada desenho pesava no perfil)
    static thread_local std::vector<uint32_t> locs;
    static thread_local std::vector<gvk::VertexStream> raw_streams;
    static thread_local std::vector<gvk::VertexAttr> raw_attrs;
    static thread_local std::vector<float> attrs;
    static thread_local std::vector<gvk::Texture> tex_tls;
    static thread_local std::vector<std::shared_ptr<std::vector<uint8_t>>> keep;
    locs.clear(), raw_streams.clear(), raw_attrs.clear(), keep.clear();
    const uint32_t nparams = rd32(vp->program + 0x24);
    std::vector<std::vector<uint8_t>> realigned; // streams realinhados (realign_streams): valem até o gvk::draw
    for (uint32_t i = 0; i < nparams; i++) {
        const uint32_t p = gxp_param(vp->program, i);
        if ((*ptr<uint8_t>(p + 4) & 15) == 0) locs.push_back(rd32(p + 12));
    }
    // Caminho cru: os streams vão como estão e a GPU converte (formatos nativos de vértice). Só se cada
    // location tem atributo com formato suportado; senão, conversão para vec4 na CPU como antes.
    {
        static const bool no_raw = getenv("VITART_VK_CPU_ATTRS") != nullptr;
        bool ok = !no_raw && !locs.empty();
        int binding_of[16];
        uint32_t end_of[16] = {};
        static thread_local std::vector<uint8_t> alargar;
        alargar.clear();
        std::fill(std::begin(binding_of), std::end(binding_of), -1);
        for (size_t k = 0; ok && k < locs.size(); k++) {
            bool found = false;
            for (uint32_t a = 0; a < vp->attr_count; a++) {
                const uint8_t *d = &vp->attributes[8 * a];
                const uint32_t st = d[0] | (d[1] << 8), off = d[2] | (d[3] << 8), fmt = d[4], comps = d[5], reg = d[6] | (d[7] << 8);
                if (reg != locs[k] || st >= 16 || !c.streams[st]) continue;
                uint32_t nc = comps < 4 ? comps : 4;
                uint8_t alarga = 0;
                static const bool forca3 = getenv("VITART_VK_FORCE_EXPAND3") != nullptr; // teste do alargar numa GPU que lê 3
                if (!gvk::vertex_format_ok(fmt, nc) || (forca3 && nc == 3 && fmt != 9)) {
                    static const bool sem_alargar = getenv("VITART_VK_NO_EXPAND3") != nullptr;
                    if (sem_alargar) break;
                    if (nc == 3 && gvk::vertex_format_ok(fmt, 4)) alarga = 1; // vai como 4, o quarto = 1 (realign_streams)
                    else if (fmt != 9 && gvk::vertex_format_ok(9, nc))
                        // formato que a GPU não lê como vértice (os USCALED/SSCALED, opcionais no Vulkan, não existem no
                        // driver da Qualcomm): só este atributo vira float, o resto do desenho segue cru
                        alarga = (uint8_t)(0x10 | fmt);
                    else break;
                    static uint32_t visto = 0; // um aviso por formato: o log diz o que esta GPU não tem
                    const uint32_t bit = 1u << (fmt * 4 + nc - 1 > 31 ? 31 : fmt * 4 + nc - 1);
                    if (!(visto & bit)) {
                        visto |= bit;
                        logf("vitart: formato de vértice %u x%u sem suporte na GPU: %s", fmt, nc,
                             alarga == 1 ? "vai com 4 componentes" : "este atributo vira float (o resto segue cru)");
                    }
                }
                if (binding_of[st] < 0) {
                    binding_of[st] = (int)raw_streams.size();
                    gvk::VertexStream vs_;
                    vs_.stride = *reinterpret_cast<const uint16_t *>(&vp->streams[4 * st]);
                    vs_.data = ptr<uint8_t>(c.streams[st] + mini * vs_.stride);
                    raw_streams.push_back(vs_);
                }
                end_of[st] = std::max(end_of[st], off + attr_size(fmt) * (alarga == 1 ? 3 : nc));
                gvk::VertexAttr va;
                va.location = (uint32_t)k, va.stream = (uint32_t)binding_of[st], va.offset = off;
                va.fmt = alarga & 0x10 ? 9u : fmt;          // convertido: float no layout novo
                va.comps = alarga == 1 ? 4 : nc;
                raw_attrs.push_back(va);
                alargar.push_back(alarga);
                found = true;
                break;
            }
            ok = found;
        }
        if (ok) {
            for (uint32_t st = 0; st < 16; st++)
                if (binding_of[st] >= 0) {
                    gvk::VertexStream &vs_ = raw_streams[binding_of[st]];
                    vs_.size = (nv - 1) * vs_.stride + end_of[st];
                }
            realign_streams(raw_streams, raw_attrs, nv, realigned, &alargar);
            static bool avisou = false;
            if (!avisou && std::find(alargar.begin(), alargar.end(), (uint8_t)1) != alargar.end()) {
                avisou = true;
                logf("vitart: atributos de 3 componentes sem suporte na GPU vão com 4 (sem a conversão em float na CPU)");
            }
        } else {
            raw_streams.clear(), raw_attrs.clear();
        }
    }
    attrs.assign(raw_attrs.empty() ? locs.size() * nv * 4 : 0, 0.0f);
    for (size_t k = 0; raw_attrs.empty() && k < locs.size(); k++)
        for (uint32_t a = 0; a < vp->attr_count; a++) {
            const uint8_t *d = &vp->attributes[8 * a];
            const uint32_t st = d[0] | (d[1] << 8), off = d[2] | (d[3] << 8), fmt = d[4], comps = d[5], reg = d[6] | (d[7] << 8);
            if (reg != locs[k] || st >= 16 || !c.streams[st]) continue;
            const uint32_t stride = *reinterpret_cast<const uint16_t *>(&vp->streams[4 * st]);
            const uint8_t *base = ptr<uint8_t>(c.streams[st] + mini * stride + off);
            float *dst = &attrs[k * nv * 4];
            const uint32_t nc = comps < 4 ? comps : 4;
            // o que falta do vec4 sai (0, 0, 0, 1), como o Vulkan faz no caminho cru (a AMD e o D3D11 passam por
            // aqui com os formatos de 3 componentes de 8/16 bits, e w = 0 jogava a posição para o infinito)
            if (nc < 4)
                for (uint32_t v = 0; v < nv; v++) dst[4 * v + 3] = 1.0f;
            if (fmt == 9) { // float: cópia direta
                for (uint32_t v = 0; v < nv; v++) std::memcpy(dst + 4 * v, base + (size_t)v * stride, 4 * nc);
            } else {
                for (uint32_t v = 0; v < nv; v++)
                    for (uint32_t ch = 0; ch < nc; ch++) dst[4 * v + ch] = attr_value(base + (size_t)v * stride, fmt, ch);
            }
            break;
        }

    const uint64_t t_tex0 = now_ns();
    g_t_attr += t_tex0 - t_attr0;
    gvk::Draw d;
    d.textures.swap(tex_tls), d.textures.clear();
    d.prim = kind;
    {
        auto cm = g_cube_mask.find(fp->program);
        d.fs_cube_mask = cm != g_cube_mask.end() ? cm->second : 0;
    }
    d.cull = c.cull;
    d.has_blend = fp->blend.size() == 4;
    d.blend = d.has_blend ? *reinterpret_cast<const uint32_t *>(fp->blend.data()) : 0;
    d.depth_func = (c.depth_func >> 22) & 7;
    d.depth_write = c.depth_write == 0;
    if (static const uint32_t dbg_fp = getenv("VITART_DBG_ZALWAYS") ? (uint32_t)strtoul(getenv("VITART_DBG_ZALWAYS"), nullptr, 16) : 0;
        dbg_fp && fp->program == dbg_fp)
        d.depth_func = getenv("VITART_DBG_ZFUNC") ? (uint32_t)atoi(getenv("VITART_DBG_ZFUNC")) : 7;
    d.frag_enable = c.front_frag_enable;
    d.clip_mode = c.clip_mode; std::memcpy(d.clip, c.clip, sizeof d.clip);
    std::memcpy(d.vps, c.viewport_s, sizeof d.vps);
    if (vp->program == 0x81a7b194u && fp->program == 0x81a7a500u) return;
    if (static const uint32_t sz = getenv("VITART_DBG_SEM_ZESCRITA")
            ? (uint32_t)strtoul(getenv("VITART_DBG_SEM_ZESCRITA"), nullptr, 16) : 0;
        sz && vp->program == sz)
        d.depth_write = false;
    if (vp->program == 0x81a7b194u) {
        static int nl = 0;
        if (nl++ < 20) logf("dbg tri_preto: frag_enable=%d (c=%d)", (int)d.frag_enable, (int)c.front_frag_enable);
    }
    if (static const uint32_t sc = getenv("VITART_DBG_SEM_COR")
            ? (uint32_t)strtoul(getenv("VITART_DBG_SEM_COR"), nullptr, 16) : 0;
        sc && vp->program == sc)
        d.frag_enable = false;
    if (cs) d.target_w = rd32(cs + 8), d.target_h = rd32(cs + 12), d.target_addr = rd32(cs + 20);
    else
        d.target_w = *ptr<uint16_t>(c.scene.render_target + 4), d.target_h = *ptr<uint16_t>(c.scene.render_target + 6),
        d.target_addr = rd32(ds_only + 8);
    d.depth_addr = c.scene.depth_surface ? rd32(c.scene.depth_surface + 8) : 0;
    static const bool vplog = getenv("VITART_VPLOG") != nullptr;
    if (vplog && d.depth_func != 7) {
        static uint32_t last = 0;
        if (g_present_frame.load() - last >= 300) {
            last = g_present_frame.load();
            logf("vitart: viewport z: desl %.4f escala %.4f, função %u escrita %d, alvo 0x%08x, prof 0x%08x", d.vps[4], d.vps[5],
                 d.depth_func, (int)d.depth_write, d.target_addr, d.depth_addr);
        }
    }
    // Stencil só existe se a superfície tem o plano S8 (formato com S8 ou ponteiro de stencil).
    if (c.scene.depth_surface) {
        const uint32_t fmt = rd32(c.scene.depth_surface);
        d.stencil = fmt == 0x00022000u || fmt == 0x00066000u || fmt == 0x000EE000u || fmt == 0x01266000u ||
                    rd32(c.scene.depth_surface + 12) != 0;
    }
    d.front = c.stencil_front;
    d.back = c.two_sided ? c.stencil_back : c.stencil_front;
    d.vertex_count = nv;
    d.attr_count = (uint32_t)locs.size();
    d.attrs = attrs.data();
    d.raw_streams.swap(raw_streams);
    d.raw_attrs.swap(raw_attrs);
    d.index_data = ptr<void>(idata);
    d.index_size = isz;
    d.vertex_offset = -(int32_t)mini;
    d.topology = kind == 3 ? 1 : kind == 4 ? 2 : 0;
    d.index_count = nidx;
    const uint32_t vsize = rd32(vp->program + 0x64) * 4, fsize = rd32(fp->program + 0x64) * 4;
    if (c.vuniform && vsize) d.vert_uniforms = ptr<uint8_t>(c.vuniform), d.vert_uniforms_size = vsize;
    if (c.funiform && fsize) d.frag_uniforms = ptr<uint8_t>(c.funiform), d.frag_uniforms_size = fsize;
    static thread_local std::vector<uint8_t> vmem_buf, fmem_buf;
    auto spv_max_mem_bytes = [](const std::vector<uint32_t> *spv, uint32_t prog) -> uint32_t {
        if (!spv || spv->size() < 6) return 0;
        static std::unordered_map<uint32_t, uint32_t> cache;
        auto it = cache.find(prog);
        if (it != cache.end()) return it->second;
        const uint32_t *w = spv->data();
        const size_t n = spv->size();
        uint32_t mem_var = 0;
        int64_t max_idx = -1;
        bool dynamic = false;
        std::unordered_map<uint32_t, uint32_t> consts;
        for (size_t i = 5; i < n; ) {
            const uint32_t wc = w[i] >> 16, op = w[i] & 0xFFFFu;
            if (!wc || i + wc > n) break;
            if (op == 5 && wc >= 3) {
                const char *nm = reinterpret_cast<const char *>(&w[i + 2]);
                if (nm[0]=='m' && nm[1]=='e' && nm[2]=='m' && nm[3]=='o' && nm[4]=='r' && nm[5]=='y' && nm[6]==0)
                    mem_var = w[i + 1];
            } else if (op == 43 && wc == 4) {
                consts[w[i + 2]] = w[i + 3];
            } else if (op == 65 && wc >= 5 && mem_var && w[i + 3] == mem_var) {
                auto ci = consts.find(w[i + 5]);
                if (ci == consts.end()) { dynamic = true; break; }
                if ((int64_t)ci->second > max_idx) max_idx = ci->second;
            }
            i += wc;
        }
        uint32_t res = (dynamic || max_idx < 0) ? 0u : (uint32_t)((max_idx + 1) * 4);
        cache[prog] = res;
        return res;
    };
    auto pack_ub = [&](uint32_t def_addr, uint32_t def_sz, const uint32_t *ubs, std::vector<uint8_t> &out, bool need0, uint32_t cap) -> bool {
        need0 = need0 && ubs[0] && ubs[0] != def_addr;
        auto copy_safe = [&](uint32_t addr, uint8_t *dst, uint32_t sz, const char *tag) {
            uint32_t rs = 0, rsz = 0;
            if (!addr || !region_of(addr, &rs, &rsz, nullptr) || addr < rs) {
                static int nl = 0;
                if (addr && nl++ < 10) logf("ngsp bad_ub %s=%08x", tag, addr);
                return;
            }
            const uint32_t av = (uint32_t)std::min<uint64_t>(sz, (uint64_t)rs + rsz - addr);
            std::memcpy(dst, ptr<uint8_t>(addr), av);
        };
        uint32_t max_i = 0;
        for (uint32_t i = 1; i < 16; i++) {
            uint32_t prs = 0, prsz = 0;
            if (ubs[i] && region_of(ubs[i], &prs, &prsz, nullptr) && ubs[i] >= prs)
                max_i = i;
        }
        if (!max_i && (!ubs[0] || (def_sz && !need0))) return false;
        const uint32_t base0 = 8192u;
        uint32_t rs = 0, rsz = 0;
        const uint32_t tail_sz = (max_i && ubs[max_i] && region_of(ubs[max_i], &rs, &rsz, nullptr) &&
                                  (uint64_t)ubs[max_i] + 32768u <= (uint64_t)rs + rsz) ? 32768u : 8192u;
        uint32_t full_sz = base0 + (max_i ? (max_i - 1) * 8192u + tail_sz : 0);
        uint32_t out_sz = (cap && cap < full_sz) ? cap : full_sz;
        out.assign(out_sz, 0);
        if (!need0 && def_addr && def_sz) copy_safe(def_addr, out.data(), std::min<uint32_t>(def_sz, out_sz), "def");
        else if (ubs[0]) copy_safe(ubs[0], out.data(), std::min<uint32_t>(8192u, out_sz), "u0");
        for (uint32_t i = 1; i <= max_i; i++) {
            if (!ubs[i]) continue;
            const uint32_t sz = (i == max_i) ? tail_sz : 8192u;
            const uint32_t off = base0 + (i - 1) * 8192u;
            if (off >= out_sz) break;
            copy_safe(ubs[i], out.data() + off, std::min<uint32_t>(sz, out_sz - off), "ui");
        }
        return true;
    };
    {
        static std::set<uint64_t> seen_vub;
        uint64_t key = (uint64_t)vp->program ^ ((uint64_t)vsize << 32) ^ ((uint64_t)(c.vub[2] != 0) << 61) ^ ((uint64_t)(c.vub[3] != 0) << 62);
        if (seen_vub.size() < 25 && (c.vub[1] || c.vub[2] || c.vub[3]) && seen_vub.insert(key).second) {
            logf("ngsp vub: vp=%08x vsize=%u v0=%08x v1=%08x v2=%08x v3=%08x v4=%08x v5=%08x",
                 vp->program, vsize, c.vub[0], c.vub[1], c.vub[2], c.vub[3], c.vub[4], c.vub[5]);
        }
    }
    {
        static std::set<uint32_t> seen_skin;
        if (seen_skin.size() < 25 && !seen_skin.count(vp->program)) {
            bool is_skin = false;
            std::string pnames;
            for (uint32_t i = 0; i < nparams && i < 16; i++) {
                const uint32_t pp = gxp_param(vp->program, i);
                if ((*ptr<uint8_t>(pp + 4) & 15) != 0) continue;
                const char *nm = gstr(pp + rd32(pp));
                pnames += std::string(pnames.empty() ? "" : ",") + nm;
                if (std::strstr(nm, "Blend") || std::strstr(nm, "Weight") || std::strstr(nm, "Bone") || std::strstr(nm, "Index"))
                    is_skin = true;
            }
            if (is_skin) {
                seen_skin.insert(vp->program);
                std::string as;
                for (uint32_t a = 0; a < vp->attr_count && a < 8; a++) {
                    const uint8_t *ad = &vp->attributes[8 * a];
                    const uint32_t st = ad[0] | (ad[1] << 8), off = ad[2] | (ad[3] << 8), fmt = ad[4], comps = ad[5], reg = ad[6] | (ad[7] << 8);
                    const uint32_t stride = st < vp->stream_count ? *reinterpret_cast<const uint16_t *>(&vp->streams[4 * st]) : 0;
                    char b[64];
                    std::snprintf(b, sizeof b, " [s%u+%u f%uc%u r%u st%u]", st, off, fmt, comps, reg, stride);
                    as += b;
                }
                logf("ngsp skin: vp=%08x spv=%s vsize=%u raw=%zu v0=%08x v1=%08x v2=%08x v3=%08x in=%s attrs=%s",
                     vp->program, spv_name(vp->program).c_str(), vsize, d.raw_attrs.size(),
                     c.vub[0], c.vub[1], c.vub[2], c.vub[3], pnames.c_str(), as.c_str());
            }
        }
    }
        if (vp->program == 0x81b56c84u || vp->program == 0x81b5def0u) {
        static std::set<uint32_t> seen_pair;
        if (seen_pair.insert(vp->program).second) {
            std::string ins;
            uint32_t np = rd32(vp->program + 0x24);
            for (uint32_t i = 0; i < np; i++) {
                uint32_t pp = gxp_param(vp->program, i);
                if ((*ptr<uint8_t>(pp + 4) & 15) == 0) {
                    if (!ins.empty()) ins += ",";
                    ins += gstr(pp + rd32(pp));
                }
            }
            logf("ngsp target: vp=%08x spv=%s vsize=%u raw=%d in=%s",
                 vp->program, spv_name(vp->program).c_str(), vsize, (int)d.raw_attrs.size(), ins.c_str());
        }
    }
    if (pack_ub(c.vuniform, vsize, c.vub, vmem_buf, uses_buffer0(vp->program), spv_max_mem_bytes(vs.get(), vp->program))) d.vert_mem = vmem_buf.data(), d.vert_mem_size = (uint32_t)vmem_buf.size();
    if (pack_ub(c.funiform, fsize, c.fub, fmem_buf, uses_buffer0(fp->program), spv_max_mem_bytes(fs.get(), fp->program))) d.frag_mem = fmem_buf.data(), d.frag_mem_size = (uint32_t)fmem_buf.size();
    d.vs = vs->data(), d.vs_size = (uint32_t)vs->size() * 4;
    d.fs = fs->data(), d.fs_size = (uint32_t)fs->size() * 4;
    const PbrProgInfo &pinfo_f = pbr_prog(fp->program);
    bool font_draw = false;    // amostra o atlas da fonte: é texto da interface
    int diffuse_idx = -1;      // posição da textura difusa em d.textures (só textura comum, não alvo)
    uint64_t diffuse_key = 0;  // material PBR dela
    // Só os slots que algum dos dois shaders amostra: o jogo deixa texturas velhas ligadas (até o alvo em que
    // desenha), e decodificar/conferir/copiar essas custava cópias de alvo inteiras por quadro.
    uint32_t usados = 0xFFFFFFFFu;
    if (static const bool todas = getenv("VITART_VK_TODAS_TEXTURAS") != nullptr; !todas) {
        auto uf = g_used_mask.find(fp->program), uv = g_used_mask.find(vp->program);
        if (uf != g_used_mask.end() && uv != g_used_mask.end()) usados = uf->second | uv->second;
    }
    for (uint32_t i = 0; i < 16; i++) {
        if (!c.textures[i] || !(usados >> i & 1)) continue;
        std::array<uint32_t, 4> w;
        if (c.tex_snap[i]) std::memcpy(w.data(), c.tex_data[i], 16);
        else std::memcpy(w.data(), ptr<uint32_t>(c.textures[i]), 16);
        const gxmtex::Info info = gxmtex::describe(w.data());
        if (census()) g_census["textura tipo " + std::to_string(info.type) + " base " + std::to_string(info.base >> 24)]++;
        gvk::Texture t;
        t.binding = i;
        // Palavra 0: endereçamento v em 3..5, u em 6..8, filtro de minificação em 10..11, de magnificação em 12..13.
        t.addr_v = (uint8_t)((w[0] >> 3) & 7), t.addr_u = (uint8_t)((w[0] >> 6) & 7);
        t.min = (uint8_t)((w[0] >> 10) & 3), t.mag = (uint8_t)((w[0] >> 12) & 3);
        // mip_filter no bit 9, número de níveis em 17..20, lod bias em 21..26.
        t.mip_filter = (uint8_t)((w[0] >> 9) & 1), t.mip_count = (uint8_t)((w[0] >> 17) & 15);
        t.lod_bias = (uint8_t)((w[0] >> 21) & 63);
        t.width = info.width, t.height = info.height;
        if (gvk::is_target(info.data)) {
            t.target_addr = info.data;
            if (census()) g_census["  -> alvo de cor (base " + std::to_string(info.base >> 24) + " tipo " + std::to_string(info.type) + ")"]++;
        } else if (gvk::is_depth(info.data)) {
            t.target_addr = info.data, t.depth = true;
            if (census()) g_census["  -> profundidade (base " + std::to_string(info.base >> 24) + " tipo " + std::to_string(info.type) + ")"]++;
        } else {
            if (census() && (info.base == 0x15000000u || info.base == 0x13000000u || info.base == 0x12000000u)) {
                char b[96];
                std::snprintf(b, sizeof b, "  -> base %u na memória %08x %ux%u", info.base >> 24, info.data, info.width, info.height);
                g_census[b]++;
            }
            TexEntry &e = g_texcache[w];
            const uint32_t frame = g_present_frame.load();
            if (e.checked != frame) {
                e.checked = frame;
                const bool cubo = gxmtex::is_cube(info);
                const uint32_t niveis = (uint32_t)((w[0] >> 17) & 15) + 1;
                size_t n = cubo ? gxmtex::cube_size(info, niveis) : gxmtex::data_size(info);
                if (n) {
                    // descritor com lixo (o SFxT deixa alguns): dados fora da memória mapeada = textura vazia,
                    // em vez de ler endereço que não existe
                    uint32_t rs = 0, rsz = 0;
                    if (!region_of(info.data, &rs, &rsz, nullptr) || (uint64_t)info.data + n > (uint64_t)rs + rsz) n = 0;
                    if ((info.base == 0x95000000u || info.base == 0x94000000u) &&
                        (!region_of(info.palette, &rs, &rsz, nullptr) || (uint64_t)info.palette + 1024 > (uint64_t)rs + rsz))
                        n = 0;
                }
                if (!gxmtex::known(info.base)) {
                    static std::set<uint32_t> avisados;
                    static std::mutex am;
                    const std::lock_guard<std::mutex> l(am);
                    if (avisados.insert(info.base | info.type).second)
                        logf("vitart: textura em formato não suportado 0x%08x (tipo %u, %ux%u, swizzle %u): sai branca",
                             info.base, info.type, info.width, info.height, info.swizzle);
                }
                const uint8_t *pal = n && (info.base == 0x95000000u || info.base == 0x94000000u) ? ptr<uint8_t>(info.palette) : nullptr;
                // amostras a cada quadro; todos os bytes a cada 16 quadros (fase pelo endereço: não caem juntas)
                const uint64_t t_h0 = now_ns();
                const uint64_t q = n ? quick_hash(w.data(), ptr<uint8_t>(info.data), n, pal) : 0;
                // a textura que não muda (4 conferências completas iguais seguidas, quase todas as de uma fase) é
                // conferida inteira a cada 64 quadros: as amostras de todo quadro ainda pegam uma troca (q != qhash)
                const uint32_t passo = e.calma >= 4 ? 63 : 15;
                bool full = !e.px || q != e.qhash || ((frame + (info.data >> 8)) & passo) == 0;
                // Textura que muda no lugar (já trocou, ou é um atlas de 8 bits de 64 KB a 4 MB, como o das letras): as
                // amostras não pegam uma letra nova (64 trechos num atlas de 1 MB) e a conferência completa vinha só a
                // cada 16-64 quadros: o texto ia se formando aos poucos. Aqui, comparação com a cópia em todo quadro
                // (memcmp de 1 MB ~ 0,05 ms; o hash completo só quando muda).
                if (n && n <= (4u << 20) && e.px && !cubo && (e.trocas >= 1 || (info.base == 0x00000000u && n >= 65536))) {
                    const uint8_t *g = ptr<uint8_t>(info.data);
                    if (e.copia.size() != n || std::memcmp(e.copia.data(), g, n) != 0) {
                        if (e.copia.size() == n) full = true; // mudou de verdade (a 1ª cópia só começa a vigiar)
                        e.copia.assign(g, g + n);
                    }
                } else if (!e.copia.empty()) {
                    std::vector<uint8_t>().swap(e.copia);
                }
                uint64_t h = e.hash;
                if (full) {
                    h = content_hash(reinterpret_cast<const uint8_t *>(w.data()), 16, 1469598103934665603ull);
                    if (n) h = content_hash(ptr<uint8_t>(info.data), n, h);
                    if (pal) h = content_hash(pal, 1024, h);
                    if (e.px) e.calma = h == e.hash ? (uint8_t)std::min(255, e.calma + 1) : 0;
                }
                e.qhash = q;
                const uint64_t t_h1 = now_ns();
                g_t_hash += t_h1 - t_h0;
                const int mode = input_icon_mode();
                if (e.px && (h != e.hash || (e.kbm_alt && e.icon_mode != mode))) {
                    std::lock_guard<std::mutex> lk(g_redec_m);
                    Redec &r = g_redec[info.data];
                    r.vezes++, r.base = info.base, r.w = info.width, r.h = info.height, r.n = (uint32_t)n;
                    r.mudou += h != e.hash, r.icone += e.kbm_alt && e.icon_mode != mode;
                }
                if (!e.px || h != e.hash || (e.kbm_alt && e.icon_mode != mode)) {
                    auto px = std::make_shared<std::vector<uint8_t>>();
                    const bool ok = n && (cubo ? gxmtex::decode_cube(ptr<uint8_t>(0), info, niveis, *px)
                                               : gxmtex::decode(ptr<uint8_t>(0), info, *px));
                    e.cube = cubo && ok;
                    e.rw = e.rh = 0, e.tp_key = 0, e.kbm_used = false, e.icon_mode = mode;
                    if (ok) texdump(info, n, *px);
                    if (static const bool tl = getenv("VITART_TEXLOG") != nullptr; tl) { // diagnóstico: cada textura decodificada
                        static std::set<uint64_t> seen;
                        const uint32_t wh[2] = {info.width, info.height};
                        uint64_t key = fnv64(ptr<uint8_t>(info.data), std::min<size_t>(4096, n), fnv64(reinterpret_cast<const uint8_t *>(wh), 8));
                        if (info.base == 0x95000000u && info.palette) key = fnv64(ptr<uint8_t>(info.palette), 1024, key);
                        if (seen.insert(key).second)
                            logf("vitart: textura %016llx %ux%u base 0x%08x tipo %u swizzle %u ok %d n %zu", (unsigned long long)key,
                                 info.width, info.height, info.base, info.type, info.swizzle, (int)ok, n);
                    }
                    const uint64_t kk0 = ok ? texkbm_key(info, n, kPs5Salt) : 0, kk1 = ok ? texkbm_key(info, n, kKbmSalt) : 0,
                                   kk2 = ok ? texkbm_key(info, n, kXboxSalt) : 0, kk3 = ok ? texkbm_key(info, n, kSwitchSalt) : 0;
                    const uint64_t kk = mode == 1 ? kk1 : mode == 2 ? kk2 : mode == 3 ? kk3 : kk0;
                    e.kbm_alt = kk0 || kk1 || kk2 || kk3;
                    if (ok) {
                        const uint32_t wh[2] = {info.width, info.height};
                        uint64_t fk = fnv64(ptr<uint8_t>(info.data), std::min<size_t>(4096, n), fnv64(reinterpret_cast<const uint8_t *>(wh), 8));
                        if (info.base == 0x95000000u && info.palette) fk = fnv64(ptr<uint8_t>(info.palette), 1024, fk);
                        e.font = fk == kFontKey;
                    }
                    if (kk) texpack_start(kk, info.width, info.height), e.tp_key = kk; // ícones de teclado/mouse ou de Xbox
                    else if (ok)
                        if (const uint64_t k = texpack_key(info, n, w.data())) texpack_start(k, info.width, info.height), e.tp_key = k; // HD em segundo plano
                    e.mat_key = ok ? pbr::key_for(ptr<uint8_t>(info.data), n, info.width, info.height,
                                                  info.base == 0x95000000u && info.palette ? ptr<uint8_t>(info.palette) : nullptr)
                                   : 0;
                    if (!ok) {
                        px.reset();
                        if (census()) {
                            char k[64];
                            std::snprintf(k, sizeof k, "textura sem decodificador: base 0x%08x tipo %u", info.base, info.type);
                            g_census[k]++;
                        }
                    }
                    if (e.px && h != e.hash && e.trocas < 255) e.trocas++;
                    e.px = px;
                    e.hash = h;
                    g_t_dec += now_ns() - t_h1, g_n_dec++;
                }
            }
            if (e.tp_key && e.px) {
                uint32_t rw = 0, rh = 0;
                bool finished = false;
                if (auto hd = texpack_take(e.tp_key, info, *e.px, rw, rh, finished))
                    e.px = hd, e.rw = rw, e.rh = rh, e.kbm_used = g_texkbm.count(e.tp_key) != 0;
                if (finished) e.tp_key = 0;
            }
            if (!e.px) continue;
            if ((int)i == pinfo_f.diffuse) diffuse_idx = (int)d.textures.size(), diffuse_key = e.mat_key;
            font_draw |= e.font;
            keep.push_back(e.px);
            t.rgba = e.px->data();
            t.cube = e.cube;
            t.key = (e.kbm_used ? e.hash ^ (e.icon_mode == 3 ? kSwitchSalt : e.icon_mode == 2 ? kXboxSalt : e.icon_mode == 1 ? kKbmSalt : kPs5Salt) : e.rw ? e.hash ^ 0x9E3779B97F4A7C15ull : e.hash) | 1; // HD do pack é outra textura na GPU
            // a partir da 2ª troca de conteúdo, a imagem da GPU é reaproveitada (só a textura original: HD e ícones têm
            // chave própria). Sem isso o vídeo criava uma imagem nova por quadro, que só saía 128 quadros depois.
            if (e.trocas >= 2 && !e.rw && !e.kbm_used)
                t.slot = ((uint64_t)info.data << 32 | (uint64_t)(info.width & 0xFFFF) << 16 | (info.height & 0xFFFF)) | 1;
            if (e.rw) {
                // HD do pack: tamanho do PNG e cadeia de mipmaps completa (sem cintilar de longe).
                t.width = e.rw, t.height = e.rh;
                uint32_t levels = 0;
                while ((std::max(e.rw, e.rh) >> (levels + 1)) > 0) levels++;
                t.mip_count = (uint8_t)std::min<uint32_t>(levels, 15), t.mip_filter = 1;
            }
        }
        d.textures.push_back(t);
    }
    if (c.vuniform) { // a última projeção de perspectiva, pro jogo projetar coisas na tela (last_projection)
        static const bool tf_diag = getenv("VITART_ENEMYLOG") != nullptr; // só no diagnóstico: custa por desenho
        if (const int ti = pbr_prog(vp->program).vi.transforms; tf_diag && ti >= 0 && (uint32_t)ti + 16 <= vsize / 4) {
            // g_Transforms[0] de cada desenho, contados por quadro (o mais repetido tende a ser a vista)
            std::lock_guard<std::mutex> lk(g_proj_lock);
            const uint32_t fr = g_present_frame.load();
            if (fr != g_tf_frame) g_tf_last.swap(g_tf_cur), g_tf_cur.clear(), g_tf_frame = fr;
            std::array<float, 16> m;
            std::memcpy(m.data(), ptr<float>(c.vuniform) + ti, sizeof(float) * 16);
            bool seen = false;
            for (auto &e : g_tf_cur)
                if (e.first == m) e.second++, seen = true;
            if (!seen && g_tf_cur.size() < 256) g_tf_cur.push_back({m, 1});
        }
        const int vpi = pbr_prog(vp->program).vi.view_proj;
        if (vpi >= 0 && (uint32_t)vpi + 16 <= vsize / 4) { // mundo -> clip pronto (g_ViewProjection)
            std::lock_guard<std::mutex> lk(g_proj_lock);
            std::memcpy(g_last_vp, ptr<float>(c.vuniform) + vpi, sizeof g_last_vp);
            g_vp_frame = g_present_frame.load();
        }
        float cm[16];
        if (pbr::projection(pbr_prog(vp->program).vi, ptr<float>(c.vuniform), vsize / 4, cm)) {
            std::lock_guard<std::mutex> lk(g_proj_lock);
            std::memcpy(g_last_proj, cm, sizeof cm);
            g_proj_ok = true;
        }
    }
    if (c.vuniform && pbr::config().post) {
        d.view_inv_ok = pbr::inv_projection(pbr_prog(vp->program).vi, ptr<float>(c.vuniform), vsize / 4, d.view_inv);
        if (static const bool dg = getenv("VITART_POST_DIAG") != nullptr; dg) { // por que o pós não roda
            static uint64_t n = 0, com_wvp = 0, ok = 0, prof = 0;
            n++;
            if (pbr_prog(vp->program).vi.wvp >= 0) com_wvp++;
            if (d.view_inv_ok) ok++;
            if (d.view_inv_ok && (d.depth_func != 7 || d.depth_write)) prof++;
            if (n % 20000 == 0)
                logf("vitart: pós diag: %llu desenhos, %llu com WVP, %llu com projeção, %llu deles 3D", (unsigned long long)n,
                     (unsigned long long)com_wvp, (unsigned long long)ok, (unsigned long long)prof);
        }
    }
    // PBR: troca o fragmento pela variante PBR quando a textura difusa tem material, o vértice tem
    // projeção em perspectiva e a superfície é opaca.
    if (diffuse_idx >= 0 && c.vuniform && pbr::enabled() && !g_pbr_ab_off) {
        const uint32_t frame = g_present_frame.load();
        std::shared_ptr<const pbr::Material> mat = pbr::material(diffuse_key, frame);
        if (!mat && pbr::config().all_surfaces) mat = pbr::neutral();
        std::shared_ptr<std::vector<uint32_t>> pfs;
        bool use = false;
        if (!mat) g_pbr_why[0]++;
        else if (!pbr_blend_ok(d)) g_pbr_why[1]++, g_pbr_blends[d.blend]++;
        else if (!(pfs = spv_pbr_of(fp->program))) g_pbr_why[2]++;
        else if (!pbr::params(pbr_prog(vp->program).vi, ptr<float>(c.vuniform), vsize / 4, frame, d.pbr_params)) g_pbr_why[3]++;
        else use = true;
        if (use) {
            d.pbr = true;
            d.fs = pfs->data(), d.fs_size = (uint32_t)pfs->size() * 4;
            const gvk::Texture &dt = d.textures[diffuse_idx];
            for (int k = 0; k < 2; k++) {
                gvk::Texture &m = d.pbr_maps[k];
                const auto &px = k ? mat->orm : mat->normal;
                m = dt; // mesma amostragem (endereçamento e filtro) da difusa
                m.target_addr = 0, m.depth = false;
                m.width = k ? mat->ow : mat->nw, m.height = k ? mat->oh : mat->nh;
                m.rgba = px->data();
                m.key = ((mat->key ^ (k ? 0x4F524D0000000000ull : 0x4E524D0000000000ull)) * 0x9E3779B97F4A7C15ull) | 1;
                m.mip_count = 1, m.mip_filter = 1, m.lod_bias = 31;
                keep.push_back(px);
            }
            g_pbr_draws++;
        }
    }
    std::vector<uint8_t> text_copy; // stream da posição com o texto já estreitado (vale até o gvk::draw)
    if (font_draw) squeeze_text(d, vp->program, text_copy);
    std::vector<uint8_t> uw_uniforms; // ultrawide: uniforms com a projeção mais larga (vale até o gvk::draw)
    std::vector<uint8_t> pincel_uniforms; // sombreado de pincel (teste)
    const uint64_t t_p0 = now_ns();
    pincel(d, fp->program, pincel_uniforms);
    const uint64_t t_p1 = now_ns();
    ultrawide(d, vp->program, c.vuniform, c.vuniform ? vsize : 0, uw_uniforms, text_copy);
    if (static const bool ts = getenv("VITART_TOP_SHADERS") != nullptr; ts && vp && fp) {
        const uint32_t cf = g_present_frame.load();
        struct TsStat { uint32_t draws = 0, tex = 0, cull = 0; uint64_t verts = 0; };
        static std::unordered_map<uint64_t, TsStat> g_ts;
        static uint32_t g_ts_last = 0;
        const uint64_t k = ((uint64_t)vp->program << 32) | fp->program;
        auto &st = g_ts[k];
        st.draws++; st.tex = (uint32_t)d.textures.size(); st.cull = (uint32_t)d.cull;
        st.verts += d.index_count ? d.index_count : d.vertex_count;
        if (cf - g_ts_last >= 300) {
            g_ts_last = cf;
            std::vector<std::pair<uint64_t, TsStat>> v(g_ts.begin(), g_ts.end());
            std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) { return a.second.verts > b.second.verts; });
            logf("ngsp top_sh f=%u n=%zu", cf, v.size());
            for (size_t i = 0; i < v.size() && i < 15; i++)
                logf("  #%zu vp=%08x fp=%08x d=%u v=%llu tex=%u cull=%u",
                     i + 1, (uint32_t)(v[i].first >> 32), (uint32_t)v[i].first,
                     v[i].second.draws, (unsigned long long)v[i].second.verts,
                     v[i].second.tex, v[i].second.cull);
            g_ts.clear();
        }
    }
    if (vp && vp->program == 0x81c32bbcu && fp && fp->program == 0x81c3299cu && !d.textures.empty()) {
        auto bvs = spv_of(0x81a7abf8u), bfs = spv_of(0x81a7a0c8u);
        if (bvs && bfs) {
            static const float vid_attrs[24] = {
                -1.f,  3.f, 0.f, 1.f,   3.f, -1.f, 0.f, 1.f,  -1.f, -1.f, 0.f, 1.f,
                 0.f, -1.f, 0.f, 0.f,   2.f,  1.f, 0.f, 0.f,   0.f,  1.f, 0.f, 0.f,
            };
            static const uint16_t vid_idx[3] = {0, 1, 2};
            d.vs = bvs->data(); d.vs_size = (uint32_t)bvs->size() * 4;
            d.fs = bfs->data(); d.fs_size = (uint32_t)bfs->size() * 4;
            d.raw_streams.clear(); d.raw_attrs.clear();
            d.attr_count = 2; d.vertex_count = 3; d.attrs = vid_attrs;
            d.index_data = vid_idx; d.index_size = 2; d.index_count = 3;
            d.vertex_offset = 0; d.topology = 0; d.cull = 0;
        }
    }
    {
        const uint32_t cf = g_present_frame.load();
        if (cf >= 1000) {
            static uint32_t cs_f = 0, cs_last_tgt = 0xffffffffu;
            static int cs_frames = 0, cs_d = 0, cs_seq = 0;
            if (cs_frames < 3 && cf >= cs_f + 150) {
                cs_f = cf; cs_frames++; cs_d = 0; cs_seq = 0; cs_last_tgt = 0xffffffffu;
            }
            if (cf == cs_f && cs_d < 48) {
                cs_seq++;
                const uint32_t rt0 = d.textures.empty() ? 0u : d.textures[0].target_addr;
                const bool tgt_changed = (d.target_addr != cs_last_tgt);
                const bool other_tgt = (d.target_addr != 0u && d.target_addr != 0xa0978000u);
                const bool reads_rt = (rt0 != 0u && d.target_addr != 0xa0978000u);
                if (tgt_changed || other_tgt || reads_rt) {
                    cs_last_tgt = d.target_addr;
                    cs_d++;
                    logf("ngsp cs#%d.%02d(s%03d) f=%u tgt=0x%08x(%ux%u) ic=%u vp=0x%08x(%s) fp=0x%08x(%s) tex=%zu rt0=0x%08x vpe=%d hb=%d blend=%08x df=%u dw=%d cull=%u sten=%d",
                         cs_frames, cs_d, cs_seq, cf, d.target_addr, d.target_w, d.target_h, d.index_count,
                         vp ? vp->program : 0, vp ? spv_name(vp->program).c_str() : "?",
                         fp ? fp->program : 0, fp ? spv_name(fp->program).c_str() : "?",
                         d.textures.size(), rt0, (int)c.viewport_enable, (int)d.has_blend, d.blend,
                         d.depth_func, (int)d.depth_write, d.cull, (int)d.stencil);
                } else {
                    cs_last_tgt = d.target_addr;
                }
            }
        }
    }
    {
        const uint32_t cf = g_present_frame.load();
        if (cf >= 2000 && d.target_addr == 0xa0978000u && fp && vp) {
            static std::set<uint64_t> seen_gnd;
            static std::mutex gm;
            const uint64_t key = ((uint64_t)vp->program << 32) | fp->program;
            const std::lock_guard<std::mutex> l(gm);
            if (seen_gnd.size() < 40 && seen_gnd.insert(key).second) {
                const uint32_t rt0 = d.textures.empty() ? 0u : d.textures[0].target_addr;
                logf("ngsp gnd#%02zu f=%u vp=0x%08x(%s) fp=0x%08x(%s) tex=%zu rt0=0x%08x hb=%d blend=%08x cull=%u sten=%d",
                     seen_gnd.size(), cf, vp->program, spv_name(vp->program).c_str(),
                     fp->program, spv_name(fp->program).c_str(),
                     d.textures.size(), rt0, (int)d.has_blend, d.blend, d.cull, (int)d.stencil);
            }
        }
    }
    const uint64_t tg = now_ns();
    g_t_pinc += t_p1 - t_p0, g_t_uw += tg - t_p1;
    g_t_tex += tg - t_tex0;
    if (static const uint32_t dbg = getenv("VITART_DBG_FP") ?
        (uint32_t)strtoul(getenv("VITART_DBG_FP"), nullptr, 16) : 0;
        dbg && fp->program == dbg) {
        static int n0 = 0, n1 = 0, p0 = 0, p1 = 0;
        bool want = false;
        if (!d.has_blend) { if (p0 < 25 && (n0++ % 200) == 0) want = true, p0++; }
        else { if (p1 < 15 && (n1++ % 10) == 0) want = true, p1++; }
        if (want) {
            std::string ts; char b[160];
            for (const auto &t : d.textures) {
                uint8_t r=0, g=0, bl=0, a=0;
                if (t.rgba && t.width && t.height) {
                    size_t o = ((size_t)(t.height/2)*t.width + t.width/2)*4;
                    r=t.rgba[o]; g=t.rgba[o+1]; bl=t.rgba[o+2]; a=t.rgba[o+3];
                }
                uint32_t w4[4] = {};
                uint32_t bi = t.binding;
                if (bi < 16 && c.textures[bi]) {
                    const void *src = c.tex_snap[bi]
                        ? (const void *)c.tex_data[bi]
                        : (const void *)ptr<uint32_t>(c.textures[bi]);
                    std::memcpy(w4, src, 16);
                }
                const auto inf = gxmtex::describe(w4);
                std::snprintf(b, sizeof b,
                    " t%u(%ux%u,ty=%u,fmt=%08x,sw=%u,d=%08x,rgba=%u,%u,%u,%u)",
                    bi, t.width, t.height, inf.type, inf.base,
                    inf.swizzle, inf.data, r, g, bl, a);
                ts += b;
            }
            uint32_t u0[20]={}, u1[4]={};
            if (d.frag_mem && d.frag_mem_size >= 80)
                std::memcpy(u0, d.frag_mem, 80);
            if (d.frag_mem && d.frag_mem_size >= 8208)
                std::memcpy(u1, (const uint8_t*)d.frag_mem + 8192, 16);
            logf("dbg fp %08x hb=%d b=%08x fm=%u t=%s",
                 dbg, (int)d.has_blend, d.blend, d.frag_mem_size, ts.c_str());
            logf("  f0[0..9]=%08x %08x %08x %08x %08x %08x %08x %08x %08x %08x",
                 u0[0],u0[1],u0[2],u0[3],u0[4],u0[5],u0[6],u0[7],u0[8],u0[9]);
            logf("  f0[10..19]=%08x %08x %08x %08x %08x %08x %08x %08x %08x %08x",
                 u0[10],u0[11],u0[12],u0[13],u0[14],u0[15],u0[16],u0[17],u0[18],u0[19]);
            logf("  f1[0..3]=%08x %08x %08x %08x", u1[0],u1[1],u1[2],u1[3]);
        }
    }
    // Dois lados com profundidade diferente no verso (sombras do SFxT: frente "menor ou igual", verso "maior ou
    // igual"): o Vulkan tem uma função só, então a frente e o verso vão em dois desenhos, cada um descartando o outro lado.
    {
        static int n_dbg = 0, nv_off = 0, n_menu = 0, n_ch1 = 0;
        const bool log_draw = (n_dbg < 10);
        const bool log_vpoff = (!c.viewport_enable && nv_off < 8);
        const bool log_menu = (g_present_frame.load() >= 1300 && g_present_frame.load() < 2000 && n_menu < 15);
        const bool log_ch1 = (g_present_frame.load() >= 2500 && n_ch1 < 15);
        if (log_draw || log_vpoff || log_menu || log_ch1) {
            if (log_draw) n_dbg++;
            if (log_vpoff) nv_off++;
            if (log_menu) n_menu++;
            if (log_ch1) n_ch1++;
            float v0[4] = {}, v1[4] = {}, v2[4] = {};
            if (d.raw_streams.size() && c.streams[0]) {
                const uint32_t st = d.raw_streams[0].stride;
                const uint8_t *p = ptr<uint8_t>(c.streams[0]);
                if (p && st >= 12) {
                    std::memcpy(v0, p, std::min(st, 16u));
                    std::memcpy(v1, p + st, std::min(st, 16u));
                    std::memcpy(v2, p + st * 2, std::min(st, 16u));
                }
            }
                    float fu0 = 0, fu1 = 0, fu2 = 0, fu3 = 0;
            if (d.frag_uniforms && d.frag_uniforms_size >= 16) {
                const float *fu = reinterpret_cast<const float *>(d.frag_uniforms);
                fu0 = fu[0]; fu1 = fu[1]; fu2 = fu[2]; fu3 = fu[3];
            }
            if (fp->program == 0x81a7a500u)
                logf("ngsp 81a7a500 fu=(%.2f,%.2f,%.2f,%.2f) clip=%u(%u,%u,%u,%u)", fu0, fu1, fu2, fu3, d.clip_mode, d.clip[0], d.clip[1], d.clip[2], d.clip[3]);
    const char *tag = log_ch1 ? "ch1" : (log_menu ? "menu" : (log_vpoff ? "vp_off" : "draw"));
            const int idx = log_ch1 ? n_ch1 : (log_menu ? n_menu : (log_vpoff ? nv_off : n_dbg));
            logf("ngsp spv#%d: vp=%s fp=%s", idx, spv_name(vp->program).c_str(), spv_name(fp->program).c_str());
            logf("ngsp %s#%d: tgt=0x%08x(%ux%u) vp=0x%08x fp=0x%08x df=%u dw=%d cull=%u sten=%d(%u) hb=%d blend=%08x tex=%zu vps=(%.1f,%.1f,%.1f,%.1f) v0=(%.2f,%.2f,%.2f,%.2f) v1=(%.2f,%.2f,%.2f,%.2f)",
                 tag, idx, d.target_addr, d.target_w, d.target_h, vp->program, fp->program,
                 d.depth_func, (int)d.depth_write, d.cull, (int)d.stencil, d.front.func,
                 (int)d.has_blend, d.blend, d.textures.size(),
                 d.vps[0], d.vps[1], d.vps[2], d.vps[3],
                 v0[0], v0[1], v0[2], v0[3], v1[0], v1[1], v1[2], v1[3]);
        }
    }
    if (fp && (fp->program == 0x81a7a500u || fp->program == 0x81c330a0u || fp->program == 0x81a7a0c8u)) {
        static int nf = 0;
        if (nf++ < 24) {
            float fu[4] = {};
            if (d.frag_uniforms && d.frag_uniforms_size >= 16)
                std::memcpy(fu, d.frag_uniforms, 16);
            logf("ngsp shader_fu fp=0x%08x tgt=0x%08x tex=%zu hb=%d blend=%08x fu=(%.3f,%.3f,%.3f,%.3f) clip=%u(%u,%u,%u,%u)",
                 fp->program, d.target_addr, d.textures.size(), (int)d.has_blend, d.blend,
                 fu[0], fu[1], fu[2], fu[3], d.clip_mode, d.clip[0], d.clip[1], d.clip[2], d.clip[3]);
        }
    }
    {
        static int nv = 0, nf2 = 0;
        for (size_t ti = 0; ti < d.textures.size(); ti++) {
            const auto &t = d.textures[ti];
            const uint32_t saddr = (uint32_t)(t.slot >> 32);
            const bool is_vid = (saddr >= 0x90e40000u && saddr < 0x91140000u);
            const bool is_bl = (fp && (fp->program == 0x81a7a0c8u || fp->program == 0x81c330a0u) && nf2 < 12);
            if ((is_vid && nv < 20) || is_bl) {
                if (is_vid) nv++; else nf2++;
                const size_t cidx = ((size_t)(t.height / 2) * t.width + t.width / 2) * 4;
                const uint8_t *px = (t.rgba && cidx + 3 < (size_t)t.width * t.height * 4) ? t.rgba + cidx : nullptr;
                logf("ngsp vtrace %s: tgt=0x%08x(%ux%u) vp=0x%08x(%s) fp=0x%08x(%s) ti=%zu bind=%u rt=0x%08x slot=0x%08x %ux%u hb=%d blend=%08x df=%u cull=%u sten=%d mid=(%u,%u,%u,%u)",
                     is_vid ? "VID" : "BLIT", d.target_addr, d.target_w, d.target_h,
                     vp ? vp->program : 0, vp ? spv_name(vp->program).c_str() : "?",
                     fp ? fp->program : 0, fp ? spv_name(fp->program).c_str() : "?",
                     ti, t.binding, t.target_addr, saddr,
                     t.width, t.height, (int)d.has_blend, d.blend, d.depth_func, d.cull, (int)d.stencil,
                     px ? px[0] : 0, px ? px[1] : 0, px ? px[2] : 0, px ? px[3] : 0);
                if (is_vid && nv <= 5) {
                    float v0[4] = {}, v1[4] = {}, v2[4] = {}, fu[4] = {}, vu[4] = {};
                    if (!d.raw_streams.empty() && d.raw_streams[0].data && d.raw_streams[0].stride >= 12) {
                        const uint8_t *p0 = (const uint8_t *)d.raw_streams[0].data;
                        const uint32_t st = d.raw_streams[0].stride;
                        std::memcpy(v0, p0, std::min<uint32_t>(16, st));
                        std::memcpy(v1, p0 + st, std::min<uint32_t>(16, st));
                        std::memcpy(v2, p0 + st * 2, std::min<uint32_t>(16, st));
                    }
                    if (d.frag_uniforms && d.frag_uniforms_size >= 16) std::memcpy(fu, d.frag_uniforms, 16);
                    if (d.vert_uniforms && d.vert_uniforms_size >= 16) std::memcpy(vu, d.vert_uniforms, 16);
                    logf("ngsp vgeom#%d: idx=%u vc=%u st=%u raw=%zu vps=(%.1f,%.1f,%.1f,%.1f) clip=%u(%u,%u,%u,%u) v0=(%.2f,%.2f,%.2f,%.2f) v1=(%.2f,%.2f,%.2f,%.2f) v2=(%.2f,%.2f,%.2f,%.2f) vu=(%.2f,%.2f,%.2f,%.2f) fu=(%.2f,%.2f,%.2f,%.2f)",
                         nv, d.index_count, d.vertex_count,
                         d.raw_streams.empty() ? 0u : d.raw_streams[0].stride, d.raw_attrs.size(),
                         d.vps[0], d.vps[1], d.vps[2], d.vps[3],
                         d.clip_mode, d.clip[0], d.clip[1], d.clip[2], d.clip[3],
                         v0[0], v0[1], v0[2], v0[3], v1[0], v1[1], v1[2], v1[3], v2[0], v2[1], v2[2], v2[3],
                         vu[0], vu[1], vu[2], vu[3], fu[0], fu[1], fu[2], fu[3]);
                }
            }
        }
    }
    {
        static int ng = 0;
        const uint32_t fpa = fp ? fp->program : 0;
        const bool is_g = (fpa == 0x81acebfcu || fpa == 0x81acf62cu || fpa == 0x81b097e4u || fpa == 0x81acf384u || fpa == 0x81b09d74u);
        if (is_g && g_present_frame.load() >= 1500 && ng < 20) {
            ng++;
            std::string ts;
            for (size_t i = 0; i < d.textures.size() && i < 3; i++) {
                const auto &t = d.textures[i];
                const size_t cidx = ((size_t)(t.height / 2) * t.width + t.width / 2) * 4;
                const uint8_t *px = (t.rgba && cidx + 3 < (size_t)t.width * t.height * 4) ? t.rgba + cidx : nullptr;
                char buf[96];
                snprintf(buf, sizeof buf, " t%u(rt=%x %ux%u mid=%u,%u,%u,%u)", t.binding, t.target_addr, t.width, t.height,
                         px ? px[0] : 0, px ? px[1] : 0, px ? px[2] : 0, px ? px[3] : 0);
                ts += buf;
            }
            std::string as;
            for (size_t i = 0; i < d.raw_attrs.size() && i < 5; i++) {
                const auto &ra = d.raw_attrs[i];
                char buf[48];
                snprintf(buf, sizeof buf, " [loc%u f%uc%u]", ra.location, ra.fmt, ra.comps);
                as += buf;
            }
            logf("ngsp gtex#%d vp=%08x fp=%08x ic=%u hb=%d%s%s", ng, vp ? vp->program : 0, fpa, d.index_count, (int)d.has_blend, ts.c_str(), as.c_str());
        }
    }
    const uint32_t bfunc = (c.back_depth_func >> 22) & 7;
    const bool bwrite = c.back_depth_write == 0;
    {
        static int ng_dbg = 0;
        if (ng_dbg < 10) {
            ng_dbg++;
            float v0[4] = {}, v1[4] = {}, v2[4] = {};
            if (!d.raw_streams.empty() && d.raw_streams[0].data && d.raw_streams[0].stride >= 12) {
                const uint8_t *p0 = (const uint8_t *)d.raw_streams[0].data;
                std::memcpy(v0, p0, std::min<uint32_t>(16, d.raw_streams[0].stride));
                if (d.vertex_count > 1) std::memcpy(v1, p0 + d.raw_streams[0].stride, std::min<uint32_t>(16, d.raw_streams[0].stride));
                if (d.vertex_count > 2) std::memcpy(v2, p0 + 2 * d.raw_streams[0].stride, std::min<uint32_t>(16, d.raw_streams[0].stride));
            } else if (attrs.size() >= 12) {
                std::memcpy(v0, &attrs[0], 16);
                std::memcpy(v1, &attrs[4], 16);
                std::memcpy(v2, &attrs[8], 16);
            }
            logf("ngsp draw#%d: tgt=0x%08x vp=0x%08x fp=0x%08x hb=%d blend=%08x raw=%zu v0=(%.2f,%.2f,%.2f,%.2f) v1=(%.2f,%.2f,%.2f,%.2f) v2=(%.2f,%.2f,%.2f,%.2f)",
                 ng_dbg, d.target_addr, vp->program, fp->program, (int)d.has_blend, d.blend, d.raw_attrs.size(),
                 v0[0], v0[1], v0[2], v0[3], v1[0], v1[1], v1[2], v1[3], v2[0], v2[1], v2[2], v2[3]);
        }
    }
    if (vp->program == 0x81c34648u && fp->program == 0x81c344bcu) {
        static int dl = 0;
        static uint32_t lastf = 0;
        const uint32_t fn = g_present_frame.load();
        if (dl < 6 && fn - lastf >= 20) {
            lastf = fn; dl++;
            const float *uf = (d.vert_uniforms && d.vert_uniforms_size >= 32) ? reinterpret_cast<const float *>(d.vert_uniforms) : nullptr;
            const uint32_t *uu = (d.vert_uniforms && d.vert_uniforms_size >= 32) ? reinterpret_cast<const uint32_t *>(d.vert_uniforms) : nullptr;
            const gvk::Texture *t0 = d.textures.size() > 0 ? &d.textures[0] : nullptr;
            const gvk::Texture *t1 = d.textures.size() > 1 ? &d.textures[1] : nullptr;
            logf("ngsp dof_uni f=%u tgt=%08x(%ux%u) vsz=%u u=[%.5g,%.5g,%.5g,%.5g | %08x,%08x,%08x,%08x] vz=(%.4f,%.4f) t0=%08x(d=%d %ux%u f=%u/%u/%u) t1=%08x(%ux%u) b=%08x",
                 fn, d.target_addr, d.target_w, d.target_h, d.vert_uniforms_size,
                 uf?uf[0]:0, uf?uf[1]:0, uf?uf[2]:0, uf?uf[3]:0,
                 uu?uu[4]:0, uu?uu[5]:0, uu?uu[6]:0, uu?uu[7]:0,
                 d.vps[4], d.vps[5],
                 t0?t0->target_addr:0, t0?(int)t0->depth:0, t0?t0->width:0, t0?t0->height:0, t0?t0->min:0, t0?t0->mag:0, t0?t0->mip_filter:0,
                 t1?t1->target_addr:0, t1?t1->width:0, t1?t1->height:0, d.blend);
        }
    }
    if (d.target_addr == 0xa0978000u && d.index_count >= 12 && !d.textures.empty()) {
        const uint32_t fn = g_present_frame.load();
        if (fn >= 1500) {
            static std::set<uint64_t> seen_gnd;
            uint32_t rt0 = 0, rt_mask = 0;
            for (size_t i = 0; i < d.textures.size() && i < 8; i++) {
                if (d.textures[i].target_addr) {
                    rt_mask |= (1u << i);
                    if (!rt0) rt0 = d.textures[i].target_addr;
                }
            }
            const uint64_t key = ((uint64_t)vp->program << 32) ^ (uint64_t)fp->program ^ ((uint64_t)rt_mask << 16) ^ (uint64_t)d.blend;
            if (seen_gnd.size() < 60 && seen_gnd.insert(key).second) {
                logf("ngsp gnd#%zu f=%u vp=%08x fp=%08x ic=%u tex=%zu rtm=%02x rt0=%08x hb=%d b=%08x df=%u dw=%d",
                     seen_gnd.size(), fn, vp->program, fp->program, d.index_count,
                     d.textures.size(), rt_mask, rt0, (int)d.has_blend, d.blend, d.depth_func, (int)d.depth_write);
            }
        }
    }
    static const char *skip_fp = getenv("VITART_SKIP_FP");
    if (skip_fp && *skip_fp && fp && spv_name(fp->program) == skip_fp)
        return;
    static const bool log_agua = getenv("VITART_LOG_AGUA") != nullptr;
    if (log_agua && vp && fp) {
        static std::set<std::array<uint32_t, 3>> seen;
        static std::mutex am;
        const std::lock_guard<std::mutex> l(am);
        if (seen.size() < 600 && seen.insert({vp->program, fp->program, d.blend}).second) {
            logf("agua draw#%zu f=%u vp=%s fp=%s tgt=%08x ic=%u blend=%d/%08x tex=%zu fusz=%u",
                 seen.size(), g_present_frame.load(), spv_name(vp->program).c_str(),
                 spv_name(fp->program).c_str(), d.target_addr, d.index_count,
                 (int)d.has_blend, d.blend, d.textures.size(), d.frag_uniforms_size);
            for (const auto &t : d.textures)
                logf("agua   tex b=%u %ux%u rt=%08x depth=%d cube=%d data=%d", t.binding,
                     t.width, t.height, t.target_addr, (int)t.depth, (int)t.cube, t.rgba != nullptr);
            const float *u = reinterpret_cast<const float *>(d.frag_uniforms);
            for (uint32_t i = 0; u && i + 4 <= d.frag_uniforms_size / 4 && i < 32; i += 4)
                logf("agua   fu[%u]= %.4g %.4g %.4g %.4g", i, u[i], u[i + 1], u[i + 2], u[i + 3]);
        }
    }
    bool drew;
    if (c.two_sided && (bfunc != d.depth_func || bwrite != d.depth_write) && !g_dbg_zalways) {
        const uint32_t ffunc = d.depth_func;
        const bool fwrite = d.depth_write;
        d.face = 1;
        drew = gvk::draw(d);
        d.face = 2, d.depth_func = bfunc, d.depth_write = bwrite;
        drew = gvk::draw(d) && drew;
        d.face = 0, d.depth_func = ffunc, d.depth_write = fwrite;
        g_two_sided_draws++;
    } else
        drew = gvk::draw(d);
    g_t_gvk += now_ns() - tg;
    d.raw_streams.swap(raw_streams), d.raw_attrs.swap(raw_attrs), d.textures.swap(tex_tls); // a capacidade volta ao rascunho
    keep.clear();
    if (!drew)
        logf("vitart: desenho Vulkan falhou: %s", gvk::last_error());
    else
        g_vk_draws++;
}

// Travadas: quadro com intervalo > 25 ms (depois do carregamento) vai para o log com o que aconteceu
// nele -- texturas e pipelines novos, tempos de criação --, e a cada 10 s sai um resumo do ritmo.
extern std::atomic<int> g_limite_fps; // hle_sys.cpp
static void hitch_tick() {
    using clk = std::chrono::steady_clock;
    static clk::time_point last = clk::now(), window = clk::now();
    static gvk::Stats prev{};
    static uint32_t frames = 0, wframes = 0, slow = 0, logged = 0;
    static uint32_t c_tex = 0, c_pipe = 0, c_gpu = 0, c_outra = 0; // causa provável das travadas da janela
    static uint32_t worst_q = 0;
    static double worst = 0;
    const auto now = clk::now();
    const double ms = std::chrono::duration<double, std::milli>(now - last).count();
    last = now;
    const gvk::Stats st = gvk::peek_stats();
    auto d64 = [](uint64_t a, uint64_t b) { return a >= b ? a - b : a; };
    auto d32 = [](uint32_t a, uint32_t b) { return a >= b ? a - b : a; };
    frames++, wframes++;
    if (frames > 300 && ms > (g_limite_fps.load() == 30 ? 45.0 : 25.0)) { // com o limite de 30, o quadro normal tem 33 ms
        slow++;
        if (ms > worst) worst = ms, worst_q = g_present_frame.load();
        const uint32_t tx = d32(st.uploads, prev.uploads), pp = d32(st.pipes, prev.pipes);
        const double gw = d64(st.wait_ns, prev.wait_ns) / 1e6;
        if (pp) c_pipe++;
        else if (tx) c_tex++;
        else if (gw > 5.0) c_gpu++;
        else c_outra++;
        // enxuto: as 10 primeiras e as grandes (>= 100 ms) uma a uma; o resto entra no ritmo
        if ((log_detalhado() || logged < 10 || ms >= 100.0) && logged++ < 400)
            logf("vitart: travada %.1f ms (quadro %u): texturas novas %u (%.1f ms), pipelines %u (%.1f ms), cópias %u, "
                 "espera GPU %.1f ms",
                 ms, g_present_frame.load(), d32(st.uploads, prev.uploads), d64(st.alloc_ns, prev.alloc_ns) / 1e6,
                 d32(st.pipes, prev.pipes), d64(st.pipe_ns, prev.pipe_ns) / 1e6, d32(st.snapshots, prev.snapshots),
                 d64(st.wait_ns, prev.wait_ns) / 1e6);
    }
    prev = st;
    if (now - window > std::chrono::seconds(10)) {
        if (frames > 300 && !slow) logf("vitart: ritmo: %u quadros em 10 s, nenhuma travada", wframes);
        else if (frames > 300)
            logf("vitart: ritmo: %u quadros em 10 s, %u travadas (pior %.1f ms no quadro %u; com pipeline novo %u, textura nova %u, "
                 "espera da GPU %u, outra causa %u)", wframes, slow, worst, worst_q, c_pipe, c_tex, c_gpu, c_outra);
        c_tex = c_pipe = c_gpu = c_outra = 0;
        io_resumo();
        static uint64_t pbr_prev = 0, draws_prev = 0;
        if (g_pbr_draws != pbr_prev)
            logf("vitart: PBR em %llu de %llu desenhos nos últimos 10 s", (unsigned long long)(g_pbr_draws - pbr_prev),
                 (unsigned long long)(g_vk_draws - draws_prev));
        pbr_prev = g_pbr_draws, draws_prev = g_vk_draws;
        if (log_detalhado()) logf("vitart: PBR recusado: sem material %llu, blend %llu, sem variante %llu, sem perspectiva %llu",
             (unsigned long long)g_pbr_why[0], (unsigned long long)g_pbr_why[1], (unsigned long long)g_pbr_why[2],
             (unsigned long long)g_pbr_why[3]);
        for (auto &[b, n] : g_pbr_blends)
            if (n > 1000) logf("vitart:   blend recusado 0x%08x: %llu desenhos", b, (unsigned long long)n);
        g_pbr_blends.clear();
        g_pbr_why[0] = g_pbr_why[1] = g_pbr_why[2] = g_pbr_why[3] = 0;
        {
            uint32_t ps[6];
            gvk::post_stats(ps);
            if (log_detalhado() || ps[0])
                logf("vitart: pós: %u aplicados, sem matriz %u, sem ponto do HUD %u, alvo da tela 0x%08x, último 3D %u, HUD em %u",
                     ps[0], ps[1], ps[2], ps[3], ps[4], ps[5]);
            float fv[4];
            gvk::post_focus_values(fv);
            if (log_detalhado() || ps[0]) logf("vitart: pós: foco %.3f, alvo %.3f, profundidade mín %.7f máx %.7f", fv[0], fv[1], fv[2], fv[3]);
        }
        window = now, slow = 0, worst = 0, wframes = 0;
    }
}

void gxm_present(uint32_t fb) {
    if (g_vk != 1) return;
    if (g_dq_pular) { // quadro pulado: nada foi à GPU, a tela fica com o anterior
        game_options_tick();
        return;
    }
    if (limite_30_por_pulo()) { // a cada 10 s: o ritmo do jogo (60 = velocidade certa) e o da tela
        using clk = std::chrono::steady_clock;
        static clk::time_point t0 = clk::now();
        static uint32_t q0 = 0, n = 0, p0 = 0, f0 = 0;
        n++;
        const auto agora = clk::now();
        if (agora - t0 >= std::chrono::seconds(10)) {
            const double sec = std::chrono::duration<double>(agora - t0).count();
            const uint32_t pu = g_cenas_puladas.load(), fe = g_cenas_feitas.load();
            const uint32_t dp = pu - p0, df = fe - f0;
            logf("vitart: 30 por pulo: %.1f quadros do jogo/s, %.1f na tela/s, %u cenas puladas e %u desenhadas (%.0f%%)",
                 (present_count() - q0) / sec, n / sec, dp, df, dp + df ? 100.0 * dp / (dp + df) : 0.0);
            t0 = agora, q0 = present_count(), n = 0, p0 = pu, f0 = fe;
        }
    }
    hitch_tick();
    { // widescreen nativo: a largura que a proporção escolhida pede agora (só na luta); troca entre quadros
        const float w = gvk::widen_desejado(vt::contexto_controles() == 2);
        if (std::fabs(w - gvk::aspect_widen()) > 0.002f) {
            const bool ok = gvk::set_aspect_widen(w);
            logf("vitart: widescreen nativo: largura x%.3f %s (3D %llu, falhou %llu, HUD no centro %llu)", w, ok ? "ligada" : "FALHOU",
                 (unsigned long long)g_uw_wvp, (unsigned long long)g_uw_wvp_falhou, (unsigned long long)g_uw_centro);
        }
        static uint32_t nq = 0;
        if (w > 1.002f && ++nq % 600 == 0)
            logf("vitart: widescreen nativo: x%.3f, 3D alargados %llu, HUD da luta %llu, HUD Scaleform %llu, sem mexer %llu", w,
                 (unsigned long long)g_uw_wvp, (unsigned long long)g_uw_orto, (unsigned long long)g_uw_centro,
                 (unsigned long long)g_uw_wvp_falhou);
    }
    game_options_tick(); // opções do PC no menu de pausa do jogo (game_options.cpp)
    if (g_texcache_flush.exchange(false)) {
        const std::lock_guard<std::mutex> lock(g_vk_mutex);
        g_texcache.clear(); // tudo é decodificado de novo no próximo uso, com ou sem o pack
        g_texpack_bytes = 0;
        logf("vitart: texturas HD %s", g_texpack_on ? "ligadas" : "desligadas");
    }
    {
        const std::lock_guard<std::mutex> lock(g_vk_mutex);
        pbr::tick(g_present_frame.load()); // pbr.ini ao vivo e mapas parados fora da memória
    }
    if (g_texpack_bytes > texpack_orcamento()) {
        const std::lock_guard<std::mutex> lock(g_vk_mutex);
        const uint32_t now = g_present_frame.load();
        for (auto &[k, e] : g_texcache)
            if (e.rw && e.px && now - e.checked > 300) {
                g_texpack_bytes -= std::min<uint64_t>(g_texpack_bytes, e.px->size());
                e.px.reset();
            }
    }
    enemy_hp_draw(fb); // barras de vida dos inimigos (enemy_hp.cpp), antes da captura e do present
    static uint32_t frame = 0;
    static const uint32_t dump_at = getenv("VITART_VK_DUMP") ? (uint32_t)std::atoi(getenv("VITART_VK_DUMP")) : 0;
    static const bool pbr_ab = getenv("VITART_PBR_AB") != nullptr;
    // a leitura do alvo pode ver um quadro anterior (quadros em voo): o PBR fica desligado por 4 quadros
    // e a captura sem ele é a do último
    static int ab_left = 0;
    // cena remasterizada: o quadro dela vai para a tela no lugar do alvo (e para a captura também)
    const uint8_t *vf = nullptr;
    uint32_t vw = 0, vh = 0;
    const bool vid = video_hd_frame(video_bink_frame(), vf, vw, vh);
    const bool ab_dump = ab_left > 0 && --ab_left == 0;
    if (ab_dump) g_pbr_ab_off = false, gvk::set_post_bypass(false);
    static const uint32_t dump_de = getenv("VITART_VK_DUMP_DE") ? (uint32_t)std::atoi(getenv("VITART_VK_DUMP_DE")) : 0;
    static const uint32_t dump_ate = getenv("VITART_VK_DUMP_ATE") ? (uint32_t)std::atoi(getenv("VITART_VK_DUMP_ATE")) : UINT32_MAX;
    if (++frame == dump_at || ab_dump || (dump_at && frame >= dump_de && frame <= dump_ate && frame % (dump_at < 300 ? dump_at : 300) == 0)) {
        if (pbr_ab && !ab_dump) g_pbr_ab_off = true, ab_left = 4, gvk::set_post_bypass(true);
        // Quadro apresentado em PPM (RGB): medir a imagem sem captura de tela.
        std::vector<uint8_t> px;
        uint32_t w, h;
        if (vid) px.assign(vf, vf + (size_t)vw * vh * 4), w = vw, h = vh;
        if (vid || gvk::read_target(fb, px, w, h)) {
            if (menu::aberto()) { // a captura de teste também mostra o menu de opções (na tela ele vai direto na swapchain)
                gvk::BannerImage bi;
                if (gvk::render_menu_panel(menu::painel(), h, bi) && bi.w <= w && bi.h <= h) {
                    const uint32_t x0 = (w - bi.w) / 2, y0 = (h - bi.h) / 2;
                    for (uint32_t y = 0; y < bi.h; y++)
                        for (uint32_t x = bi.row_from[y]; x < bi.row_to[y]; x++) {
                            const uint32_t c = bi.px[(size_t)y * bi.w + x]; // BGRA
                            uint8_t *o = &px[4 * ((size_t)(y0 + y) * w + x0 + x)];
                            o[0] = (uint8_t)(c >> 16), o[1] = (uint8_t)(c >> 8), o[2] = (uint8_t)c;
                        }
                }
            }
            char path[96];
            // VITART_VK_DUMP_PREFIXO: duas instâncias na mesma pasta (teste online) sem sobrescrever uma à outra
            static const char *prefixo = getenv("VITART_VK_DUMP_PREFIXO") ? getenv("VITART_VK_DUMP_PREFIXO") : "";
            std::snprintf(path, sizeof path, "%svkframe_%05u.ppm", prefixo, frame);
            if (FILE *f = fopen(path, "wb")) {
                fprintf(f, "P6\n%u %u\n255\n", w, h);
                for (size_t i = 0; i < (size_t)w * h; i++) fwrite(&px[4 * i], 1, 3, f);
                fclose(f);
            }
            logf("vitart: quadro %u apresentado -> %s (%llu desenhos Vulkan, %llu sem shader)", frame, path,
                 (unsigned long long)g_vk_draws, (unsigned long long)g_vk_skipped);
        }
    }
    // Depuração: VITART_VK_DUMP_ALVOS=<quadro> grava a cor de todos os alvos conhecidos (alvo_<endereço>.ppm).
    static const uint32_t alvos_at = getenv("VITART_VK_DUMP_ALVOS") ? (uint32_t)std::atoi(getenv("VITART_VK_DUMP_ALVOS")) : 0;
    if (alvos_at && frame % alvos_at == 0)
        for (uint32_t a : {0xa0480000u, 0xa0900000u, 0xa1040000u, 0xa1140000u, 0xa1180000u, 0xa0b80000u, 0xa06c0000u}) {
            std::vector<uint8_t> px;
            uint32_t w, h;
            if (!gvk::read_target(a, px, w, h)) continue;
            char path[64];
            std::snprintf(path, sizeof path, "alvo_%05u_%08x.ppm", frame, a);
            if (FILE *f = fopen(path, "wb")) {
                fprintf(f, "P6\n%u %u\n255\n", w, h);
                for (size_t i = 0; i < (size_t)w * h; i++) fwrite(&px[4 * i], 1, 3, f);
                fclose(f);
            }
            {
                std::vector<uint8_t> dp;
                uint32_t dw2, dh2;
                if (gvk::read_target(a | 1, dp, dw2, dh2)) {
                    const float *z = reinterpret_cast<const float *>(dp.data());
                    float mn = 1e9f, mxz = -1e9f;
                    double sm = 0;
                    for (size_t i = 0; i < (size_t)dw2 * dh2; i++) mn = std::min(mn, z[i]), mxz = std::max(mxz, z[i]), sm += z[i];
                    logf("dbg profundidade %u alvo %08x %ux%u: min %.5f max %.5f media %.5f", frame, a, dw2, dh2, mn, mxz,
                         sm / ((double)dw2 * dh2));
                }
            }
            std::snprintf(path, sizeof path, "alvo_%05u_%08x_a.pgm", frame, a);
            if (FILE *f = fopen(path, "wb")) {
                fprintf(f, "P5\n%u %u\n255\n", w, h);
                for (size_t i = 0; i < (size_t)w * h; i++) fwrite(&px[4 * i + 3], 1, 1, f);
                fclose(f);
            }
        }
    g_present_frame++;
    if (!gvk::is_target(fb)) {
        static int warned = 0;
        if (warned++ < 3) logf("vitart: apresentar 0x%08x: não é alvo de nenhuma cena", fb);
    }
    {
        static int ng_p = 0;
        if (ng_p < 5) {
            ng_p++;
    if (g_present_frame.load() >= 1300) { static int mp = 0; if (mp++ < 15) logf("ngsp menu_present#%d: frame=%u", mp, g_present_frame.load()); }
            logf("ngsp present#%d: fb=0x%08x", ng_p, fb);
        }
    }
    const uint64_t tp = now_ns();
    if (vid) gvk::set_video_frame(vf, vw, vh);
    gvk::present(fb);
    g_t_present += now_ns() - tp;
    if (census() && frame % 600 == 0) {
        for (auto &[k, n] : g_census) logf("vitart: censo: %s: %llu", k.c_str(), (unsigned long long)n);
    }
    // a cada N quadros: detalhado = 4 a 5 linhas a cada 120; enxuto = 1 linha a cada 600 (~10 s), com o essencial
    static const uint32_t N = log_detalhado() ? 120 : 600;
    if (frame % N == 0) {
        const double qn = N; // médias por quadro
        if (!log_detalhado()) {
            const gvk::Stats s = gvk::take_stats();
            const double tex = g_t_tex.exchange(0) / (qn * 1e6), idx = g_t_idx.exchange(0) / (qn * 1e6), attr = g_t_attr.exchange(0) / (qn * 1e6);
            g_t_hash = 0, g_t_dec = 0, g_n_dec = 0, g_t_pinc = 0, g_t_uw = 0;
            {
                std::lock_guard<std::mutex> lk(g_redec_m);
                g_redec.clear();
            }
            logf("vitart: por quadro (média de %u): CPU desenho %.1f ms, hle %.1f ms, apresentar %.1f ms | GPU %.1f ms (pós %.1f, "
                 "apresentação %.1f), espera %.1f ms | %.0f desenhos, %.1f passadas, %.1f texturas novas, %u pipelines novos, "
                 "%.1f Mpx",
                 N, g_t_draw.exchange(0) / (qn * 1e6), idx + attr + tex, g_t_present.exchange(0) / (qn * 1e6), s.gpu_ns / (qn * 1e6),
                 s.post_gpu_ns / (qn * 1e6), s.pres_gpu_ns / (qn * 1e6), s.wait_ns / (qn * 1e6), s.draws / qn, s.passes / qn,
                 s.uploads / qn, s.pipes, s.pass_px / (qn * 1e6));
            g_t_gvk = 0;
        } else {
        logf("vitart: tempo por quadro (média de %u): vk_draw %.1f ms (gvk::draw %.1f ms), apresentar %.1f ms", N,
             g_t_draw.exchange(0) / (qn * 1e6), g_t_gvk.exchange(0) / (qn * 1e6), g_t_present.exchange(0) / (qn * 1e6));
        logf("vitart:   hle por quadro: índices %.1f ms, atributos %.1f ms, estado+texturas %.1f ms",
             g_t_idx.exchange(0) / (qn * 1e6), g_t_attr.exchange(0) / (qn * 1e6), g_t_tex.exchange(0) / (qn * 1e6));
        if (frame % 600 == 0) { // as mais redecodificadas nos últimos 600 quadros
            std::vector<std::pair<uint32_t, Redec>> v;
            {
                std::lock_guard<std::mutex> lk(g_redec_m);
                v.assign(g_redec.begin(), g_redec.end());
                g_redec.clear();
            }
            std::sort(v.begin(), v.end(), [](auto &x, auto &y) { return x.second.vezes > y.second.vezes; });
            uint32_t total = 0;
            for (auto &x : v) total += x.second.vezes;
            if (total) logf("vitart:   redecodificadas em 600 quadros: %u vezes, %zu texturas", total, v.size());
            for (size_t i = 0; i < v.size() && i < 6; i++)
                logf("vitart:     0x%08x base 0x%08x %ux%u %u bytes: %u vezes (conteúdo mudou %u, ícone %u)", v[i].first, v[i].second.base,
                     v[i].second.w, v[i].second.h, v[i].second.n, v[i].second.vezes, v[i].second.mudou, v[i].second.icone);
        }
        logf("vitart:   estado+texturas: conferência %.2f ms, decodificação %.2f ms (%.1f texturas), pincel %.2f ms, widescreen %.2f ms",
             g_t_hash.exchange(0) / (qn * 1e6), g_t_dec.exchange(0) / (qn * 1e6), g_n_dec.exchange(0) / qn, g_t_pinc.exchange(0) / (qn * 1e6),
             g_t_uw.exchange(0) / (qn * 1e6));
        const gvk::Stats s = gvk::take_stats();
        logf("vitart:   gvk por quadro: espera %.1f ms, GPU %.1f ms, imagens %.1f ms, pipelines %.1f ms, anel %.1f ms, "
             "descritores %.1f ms; %.1f envios, %.1f desenhos, %.1f cópias de alvo, %.1f texturas, %u pipelines novos; "
             "%.1f passadas, %.1f barreiras, %.1f leituras diretas de alvo, %.1f limpezas na passada; apresentação: imagem %.1f ms, anterior %.1f ms, entrega %.1f ms; "
             "anel %.2f MB copiados, %.2f MB reaproveitados; GPU do pós %.1f ms, GPU da apresentação %.1f ms, passadas %.2f Mpx",
             s.wait_ns / (qn * 1e6), s.gpu_ns / (qn * 1e6), s.alloc_ns / (qn * 1e6), s.pipe_ns / (qn * 1e6), s.ring_ns / (qn * 1e6),
             s.desc_ns / (qn * 1e6), s.submits / qn, s.draws / qn, s.snapshots / qn, s.uploads / qn, s.pipes, s.passes / qn, s.barriers / qn, s.direct_reads / qn, s.clears_in_pass / qn,
             s.acquire_ns / (qn * 1e6), s.pfence_ns / (qn * 1e6), s.qpresent_ns / (qn * 1e6), s.ring_bytes / (qn * 1e6), s.reused_bytes / (qn * 1e6),
             s.post_gpu_ns / (qn * 1e6), s.pres_gpu_ns / (qn * 1e6), s.pass_px / (qn * 1e6));
        }
    }
    if (gvk::window_closed()) {
        logf("vitart: janela fechada (%llu desenhos Vulkan, %llu sem shader, %llu de texto em 4:3)", (unsigned long long)g_vk_draws,
             (unsigned long long)g_vk_skipped, (unsigned long long)g_text_draws);
        gvk::shutdown();
        std::exit(0);
    }
}

// =============================================================== inicialização
struct DisplayEntry {
    std::vector<uint8_t> data;
    bool pular = false; // quadro pulado (limite de 30 por pulo): o callback roda, a apresentação não
};
static uint32_t g_display_cb = 0, g_display_data_size = 0, g_display_max_pending = 2;
static std::mutex g_dq_mutex;
static std::condition_variable g_dq_cv;
static std::deque<DisplayEntry> g_dq;
static uint32_t g_dq_buffer = 0; // cópia dos dados do callback no guest (uma por entrada pendente)

static void display_thread(Thread *t) {
    for (;;) {
        DisplayEntry e;
        {
            std::unique_lock<std::mutex> lock(g_dq_mutex);
            g_dq_cv.wait(lock, [] { return !g_dq.empty(); });
            e = std::move(g_dq.front());
        }
        g_dq_pular = e.pular;
        if (g_display_cb) {
            std::memcpy(ptr<uint8_t>(g_dq_buffer), e.data.data(), e.data.size());
            call_guest(&t->ctx, g_display_cb, { g_dq_buffer });
        }
        g_dq_pular = false;
        {
            const std::lock_guard<std::mutex> lock(g_dq_mutex);
            g_dq.pop_front();
        }
        g_dq_cv.notify_all();
        report_frame();
    }
}

VT_HLE(sceGxmInitialize) {
    const uint32_t p = arg(ctx, 0);
    if (!p) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    g_display_max_pending = rd32(p + 4) ? rd32(p + 4) : 2;
    g_display_cb = rd32(p + 8);
    g_display_data_size = rd32(p + 12);
    g_dq_buffer = new_object(g_display_data_size ? g_display_data_size : 16, "gxm:display-data");
    dump_init();
    spawn_host_thread("SceGxmDisplayQueue", display_thread);
    logf("vitart: sceGxmInitialize: callback 0x%08x, dados %u bytes, até %u pendentes, parameter buffer 0x%x",
        g_display_cb, g_display_data_size, g_display_max_pending, rd32(p + 16));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmTerminate) { ret(ctx, SCE_OK); }
VT_HLE(sceGxmMapMemory) { ret(ctx, SCE_OK); }
VT_HLE(sceGxmUnmapMemory) { ret(ctx, SCE_OK); }
VT_HLE(sceGxmMapVertexUsseMemory) {
    if (arg(ctx, 2)) wr32(arg(ctx, 2), arg(ctx, 0));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmMapFragmentUsseMemory) {
    if (arg(ctx, 2)) wr32(arg(ctx, 2), arg(ctx, 0));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmUnmapVertexUsseMemory) { ret(ctx, SCE_OK); }
VT_HLE(sceGxmUnmapFragmentUsseMemory) { ret(ctx, SCE_OK); }

VT_HLE(sceGxmCreateContext) {
    // (const SceGxmContextParams *params, SceGxmContext **context)
    const uint32_t p = arg(ctx, 0);
    if (!p || !arg(ctx, 1)) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    auto c = std::make_shared<Context>();
    c->vertex_ring = rd32(p + 16);
    c->vertex_ring_size = rd32(p + 20);
    c->fragment_ring = rd32(p + 24);
    c->fragment_ring_size = rd32(p + 28);
    const uint32_t h = new_object(0x100, "gxm:context");
    {
        const std::lock_guard<std::mutex> lock(g_gxm_mutex);
        g_contexts[h] = c;
    }
    wr32(arg(ctx, 1), h);
    logf("vitart: sceGxmCreateContext -> 0x%08x (anel de vértices 0x%08x+0x%x, de fragmentos 0x%08x+0x%x)", h,
        c->vertex_ring, c->vertex_ring_size, c->fragment_ring, c->fragment_ring_size);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmDestroyContext) { ret(ctx, SCE_OK); }

VT_HLE(sceGxmGetRenderTargetMemSize) {
    if (!arg(ctx, 1)) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    wr32(arg(ctx, 1), 0x10000);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmCreateRenderTarget) {
    // (const SceGxmRenderTargetParams *params, SceGxmRenderTarget **renderTarget)
    if (!arg(ctx, 1)) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    const uint32_t h = new_object(0x40, "gxm:render-target");
    std::memcpy(ptr<uint8_t>(h), ptr<uint8_t>(arg(ctx, 0)), 0x14); // flags, largura/altura, regiões...
    wr32(arg(ctx, 1), h);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmDestroyRenderTarget) { ret(ctx, SCE_OK); }
VT_HLE(sceGxmSyncObjectCreate) {
    if (!arg(ctx, 0)) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    wr32(arg(ctx, 0), new_object(0x10, "gxm:sync"));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmSyncObjectDestroy) { ret(ctx, SCE_OK); }

// Superfícies: o layout de SceGxmColorSurface é privado do sistema; guardamos os parâmetros nele
// mesmo (o jogo não lê de volta), no nosso formato.
VT_HLE(sceGxmColorSurfaceInit) {
    // (surface, colorFormat, surfaceType, scaleMode, outputRegisterSize, width, height, strideInPixels, data)
    const uint32_t s = arg(ctx, 0);
    if (!s) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    std::memset(ptr<uint8_t>(s), 0, 0x30);
    wr32(s + 0, arg(ctx, 1));  // formato
    wr32(s + 4, arg(ctx, 2));  // tipo (linear/tiled/swizzled)
    wr32(s + 8, arg(ctx, 5));  // largura
    wr32(s + 12, arg(ctx, 6)); // altura
    wr32(s + 16, arg(ctx, 7)); // stride em pixels
    wr32(s + 20, arg(ctx, 8)); // dados
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmDepthStencilSurfaceInit) {
    // (surface, depthStencilFormat, surfaceType, strideInSamples, depthData, stencilData)
    const uint32_t s = arg(ctx, 0);
    if (!s) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    std::memset(ptr<uint8_t>(s), 0, 0x18);
    wr32(s + 0, arg(ctx, 1));
    wr32(s + 4, arg(ctx, 3));
    wr32(s + 8, arg(ctx, 4));
    wr32(s + 12, arg(ctx, 5));
    ret(ctx, SCE_OK);
}
static std::set<uint32_t> g_force_load; // superfícies de profundidade com "force load" ligado
VT_HLE(sceGxmDepthStencilSurfaceSetForceLoadMode) {
    const std::lock_guard<std::mutex> lock(g_gxm_mutex);
    if (arg(ctx, 1)) g_force_load.insert(arg(ctx, 0)); else g_force_load.erase(arg(ctx, 0));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmDepthStencilSurfaceSetForceStoreMode) { ret(ctx, SCE_OK); }

// ============================================================ shader patcher
VT_HLE(sceGxmShaderPatcherCreate) {
    // (const SceGxmShaderPatcherParams *params, SceGxmShaderPatcher **shaderPatcher)
    if (!arg(ctx, 1)) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    wr32(arg(ctx, 1), new_object(0x40, "gxm:shader-patcher"));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmShaderPatcherDestroy) { ret(ctx, SCE_OK); }
// diagnóstico de pós-efeitos (VITART_GXP_NOMES): programas com parâmetros de contorno/DOF/brilho/desfoque e
// quantos desenhos cada um teve
static std::mutex g_gxp_pos_m;
static std::map<uint32_t, std::string> g_gxp_pos;   // GXP -> rótulo (as palavras que casaram)
static std::map<uint32_t, uint64_t> g_gxp_pos_desenhos;
static std::atomic<uint64_t> g_draw_count{0};
uint64_t gxm_draw_count() { return g_draw_count.load(std::memory_order_relaxed); }
VT_HLE(sceGxmShaderPatcherRegisterProgram) {
    // (patcher, const SceGxmProgram *programHeader, SceGxmShaderPatcherId *programId)
    const uint32_t prog = arg(ctx, 1);
    if (!prog || !arg(ctx, 2)) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    if (rd32(prog) != 0x00505847u) // "GXP\0"
        logf("vitart: RegisterProgram: 0x%08x não começa com GXP", prog);
    // VITART_GXP_NOMES=1 (diagnóstico): nomes de parâmetros de cada programa novo; os de pós-efeito (contorno,
    // DOF, brilho, desfoque) vão ao log, para saber se o jogo carrega esses shaders no Vita
    if (static const bool gn = getenv("VITART_GXP_NOMES") != nullptr; gn && rd32(prog) == 0x00505847u) {
        static std::set<uint32_t> vistos;
        static std::mutex m;
        std::lock_guard<std::mutex> lk(m);
        const uint32_t tam = std::min<uint32_t>(rd32(prog + 8), 1u << 20);
        if (vistos.insert(prog ^ tam).second) {
            const char *b = ptr<char>(prog);
            std::string nomes, atual;
            bool interessa = false;
            for (uint32_t i = 0; i < tam; i++) {
                const char ch = b[i];
                if (std::isalnum((unsigned char)ch) || ch == '_' || ch == '.') { atual += ch; continue; }
                if (atual.size() >= 4 && ch == 0) {
                    nomes += atual + " ";
                    std::string l = atual;
                    for (char &x : l) x = (char)std::tolower((unsigned char)x);
                    for (const char *k : {"edge", "dof", "glare", "blur", "gauss", "focus", "motion", "lum", "toon"})
                        if (l.find(k) != std::string::npos && l.find("glarecoeff") == std::string::npos) {
                            interessa = true;
                            std::lock_guard<std::mutex> lp(g_gxp_pos_m);
                            std::string &r = g_gxp_pos[prog];
                            if (r.find(atual) == std::string::npos) r += atual + " ";
                        }
                }
                atual.clear();
            }
            logf("vitart: gxp %08x (%u B)%s: %s", prog, tam, interessa ? " [PÓS-EFEITO]" : "", nomes.c_str());
        }
    }
    // O jogo registra o mesmo programa várias vezes: um id por programa basta.
    bool fresh = false;
    {
        const std::lock_guard<std::mutex> lock(g_gxm_mutex);
        uint32_t &id = g_id_of_program[prog];
        if (!id) {
            id = new_object(0x10, "gxm:program-id");
            g_program_ids[id] = prog;
            fresh = true;
        }
        wr32(id, prog);
        wr32(arg(ctx, 2), id);
    }
    // SPIR-V carregado no registro (no carregamento da fase, não no 1º desenho); sem cache, o .gxp vai
    // para spv/miss já aqui, então uma passagem pelo boot colhe o conjunto inteiro de shaders.
    if (fresh && vk_on()) {
        const std::lock_guard<std::mutex> lock(g_vk_mutex);
        g_spv.erase(prog); // endereço reaproveitado por outro programa
        spv_of(prog);
    }
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmShaderPatcherUnregisterProgram) { ret(ctx, SCE_OK); }
VT_HLE(sceGxmShaderPatcherGetProgramFromId) {
    const uint32_t id = arg(ctx, 0);
    ret(ctx, id ? rd32(id) : 0);
}
VT_HLE(sceGxmShaderPatcherCreateVertexProgram) {
    // (patcher, programId, attributes, attributeCount, streams, streamCount, SceGxmVertexProgram **out)
    const uint32_t id = arg(ctx, 1), out = arg(ctx, 6);
    if (!id || !out) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    // Como o patcher real: a mesma combinação devolve o mesmo programa (o jogo pede a cada uso, então
    // a chave é montada direto da memória do guest e o objeto só é criado na falta).
    const uint32_t program = rd32(id), attr_count = arg(ctx, 3), stream_count = arg(ctx, 5);
    thread_local std::string key;
    key.assign(reinterpret_cast<const char *>(&program), 4);
    if (arg(ctx, 2)) key.append(ptr<char>(arg(ctx, 2)), 8 * attr_count);
    key.push_back('|');
    if (arg(ctx, 4)) key.append(ptr<char>(arg(ctx, 4)), 4 * stream_count);
    const std::lock_guard<std::mutex> lock(g_gxm_mutex);
    uint32_t &h = g_vprog_cache[key];
    if (!h) {
        auto vp = std::make_shared<VertexProgram>();
        vp->program = program;
        vp->attr_count = attr_count;
        vp->stream_count = stream_count;
        if (arg(ctx, 2)) vp->attributes.assign(ptr<uint8_t>(arg(ctx, 2)), ptr<uint8_t>(arg(ctx, 2)) + 8 * attr_count);
        if (arg(ctx, 4)) vp->streams.assign(ptr<uint8_t>(arg(ctx, 4)), ptr<uint8_t>(arg(ctx, 4)) + 4 * stream_count);
        h = new_object(0x20, "gxm:vertex-program");
        wr32(h, vp->program);
        g_vprogs[h] = vp;
    }
    wr32(out, h);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmShaderPatcherCreateFragmentProgram) {
    // (patcher, programId, outputFormat, multisampleMode, blendInfo, vertexProgram, SceGxmFragmentProgram **out)
    const uint32_t id = arg(ctx, 1), out = arg(ctx, 6);
    if (!id || !out) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    const uint32_t f[4] = {rd32(id), arg(ctx, 2), arg(ctx, 3), arg(ctx, 5) ? rd32(arg(ctx, 5)) : 0};
    thread_local std::string key;
    key.assign(reinterpret_cast<const char *>(f), sizeof f);
    if (arg(ctx, 4)) key.append(ptr<char>(arg(ctx, 4)), 4); // SceGxmBlendInfo: 4 bytes
    const std::lock_guard<std::mutex> lock(g_gxm_mutex);
    uint32_t &h = g_fprog_cache[key];
    if (!h) {
        auto fp = std::make_shared<FragmentProgram>();
        fp->program = f[0];
        fp->output_format = f[1];
        fp->msaa = f[2];
        if (arg(ctx, 4)) fp->blend.assign(ptr<uint8_t>(arg(ctx, 4)), ptr<uint8_t>(arg(ctx, 4)) + 4);
        fp->vertex_program = f[3];
        h = new_object(0x20, "gxm:fragment-program");
        wr32(h, fp->program);
        g_fprogs[h] = fp;
    }
    wr32(out, h);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmShaderPatcherReleaseVertexProgram) { ret(ctx, SCE_OK); }
VT_HLE(sceGxmShaderPatcherReleaseFragmentProgram) { ret(ctx, SCE_OK); }

// ============================================== consultas ao binário GXP
// Cabeçalho: +0x24 parameter_count, +0x28 parameters_offset (relativo ao próprio campo),
// +0x64 default_uniform_buffer_count (em palavras de 4 bytes). Parâmetro (16 bytes): +0 name_offset
// (relativo ao parâmetro), +4 categoria:4 tipo:4 componentes:4 contêiner:4, +6 semântica,
// +7 índice de semântica, +8 tamanho do array, +12 índice de recurso.
static uint32_t gxp_param(uint32_t prog, uint32_t i) { return prog + 0x28 + rd32(prog + 0x28) + 16 * i; }

VT_HLE(sceGxmProgramGetParameterCount) { ret(ctx, arg(ctx, 0) ? rd32(arg(ctx, 0) + 0x24) : 0); }
VT_HLE(sceGxmProgramGetParameter) {
    const uint32_t prog = arg(ctx, 0), i = arg(ctx, 1);
    ret(ctx, (prog && i < rd32(prog + 0x24)) ? gxp_param(prog, i) : 0);
}
VT_HLE(sceGxmProgramFindParameterByName) {
    const uint32_t prog = arg(ctx, 0);
    const char *name = gstr(arg(ctx, 1));
    if (!prog) return ret(ctx, 0);
    const uint32_t n = rd32(prog + 0x24);
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t p = gxp_param(prog, i);
        if (std::strcmp(gstr(p + rd32(p)), name) == 0)
            return ret(ctx, p);
    }
    ret(ctx, 0);
}
// (programa, semântica, índice): só atributos (categoria 0) têm semântica. O SFxT usa; o GoW não.
VT_HLE(_sceGxmProgramFindParameterBySemantic) {
    const uint32_t prog = arg(ctx, 0), sem = arg(ctx, 1), idx = arg(ctx, 2);
    if (!prog) return ret(ctx, 0);
    const uint32_t n = rd32(prog + 0x24);
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t p = gxp_param(prog, i);
        const uint8_t *b = ptr<uint8_t>(p);
        if ((b[4] & 0xF) == 0 && b[6] == sem && (b[7] & 0xF) == idx)
            return ret(ctx, p);
    }
    ret(ctx, 0);
}
VT_HLE(sceGxmProgramParameterGetName) { ret(ctx, arg(ctx, 0) ? arg(ctx, 0) + rd32(arg(ctx, 0)) : 0); }
VT_HLE(sceGxmProgramParameterGetCategory) { ret(ctx, ptr<uint8_t>(arg(ctx, 0))[4] & 0xF); }
VT_HLE(sceGxmProgramParameterGetType) { ret(ctx, ptr<uint8_t>(arg(ctx, 0))[4] >> 4); }
VT_HLE(sceGxmProgramParameterGetComponentCount) { ret(ctx, ptr<uint8_t>(arg(ctx, 0))[5] & 0xF); }
VT_HLE(sceGxmProgramParameterGetContainerIndex) { ret(ctx, ptr<uint8_t>(arg(ctx, 0))[5] >> 4); }
VT_HLE(sceGxmProgramParameterGetSemantic) { ret(ctx, ptr<uint8_t>(arg(ctx, 0))[6]); }
VT_HLE(_sceGxmProgramParameterGetSemantic) { hle_sceGxmProgramParameterGetSemantic(ctx); }
VT_HLE(sceGxmProgramParameterGetSemanticIndex) { ret(ctx, ptr<uint8_t>(arg(ctx, 0))[7] & 0xF); }
VT_HLE(sceGxmProgramParameterGetArraySize) { ret(ctx, rd32(arg(ctx, 0) + 8)); }
VT_HLE(sceGxmProgramParameterGetResourceIndex) { ret(ctx, rd32(arg(ctx, 0) + 12)); }

// ================================================================= texturas
// Bitfields de SceGxmTexture (vita-headers/psp2/gxm.h), palavra a palavra.
namespace tex {
inline uint32_t &w(uint32_t t, int k) { return *ptr<uint32_t>(t + 4 * k); }
inline uint32_t get(uint32_t v, int lo, int n) { return (v >> lo) & ((1u << n) - 1); }
inline void set(uint32_t &v, int lo, int n, uint32_t x) { const uint32_t m = ((1u << n) - 1) << lo; v = (v & ~m) | ((x << lo) & m); }
inline uint32_t type(uint32_t t) { return get(w(t, 1), 29, 3) << 29; }
inline bool pot_dims(uint32_t ty) { return ty == 0x00000000u || ty == 0x40000000u; } // SWIZZLED, CUBE
inline int bit_width(uint32_t x) { int n = 0; while (x) { n++; x >>= 1; } return n; }
} // namespace tex

static uint32_t texture_init(arc_ctx *ctx, uint32_t ty) {
    // (texture, data, texFormat, width, height, mipCount)
    using namespace tex;
    const uint32_t t = arg(ctx, 0), data = arg(ctx, 1), fmt = arg(ctx, 2), wd = arg(ctx, 3), ht = arg(ctx, 4), mips = arg(ctx, 5);
    if (!t) return GXM_ERROR_INVALID_POINTER;
    if (wd == 0 || ht == 0 || wd > 4096 || ht > 4096 || mips > 13) return GXM_ERROR_INVALID_VALUE;
    std::memset(ptr<uint8_t>(t), 0, 16);
    uint32_t &w0 = w(t, 0), &w1 = w(t, 1), &w2 = w(t, 2), &w3 = w(t, 3);
    set(w0, 17, 4, std::min<uint32_t>(15, mips ? mips - 1 : 0)); // mip_count
    set(w0, 21, 6, 31);                                          // lod_bias neutro
    set(w0, 31, 1, fmt >> 31);                                   // format0
    set(w0, 3, 3, 1);                                            // v: CLAMP
    set(w0, 6, 3, 1);                                            // u: CLAMP
    if (pot_dims(ty)) {
        set(w1, 0, 4, bit_width(ht) - 1);
        set(w1, 16, 4, bit_width(wd) - 1);
    } else {
        set(w1, 0, 12, ht - 1);
        set(w1, 12, 12, wd - 1);
    }
    set(w1, 24, 5, (fmt >> 24) & 0x1F);
    set(w1, 29, 3, ty >> 29);
    w2 = data & ~3u;
    set(w3, 28, 3, (fmt >> 12) & 7);
    set(w3, 31, 1, 1); // normalize
    return SCE_OK;
}
VT_HLE(sceGxmTextureInitSwizzled) { ret(ctx, texture_init(ctx, 0x00000000u)); }
VT_HLE(sceGxmTextureInitSwizzledArbitrary) { ret(ctx, texture_init(ctx, 0xA0000000u)); }
VT_HLE(sceGxmTextureInitLinear) { ret(ctx, texture_init(ctx, 0x60000000u)); }
VT_HLE(sceGxmTextureInitTiled) { ret(ctx, texture_init(ctx, 0x80000000u)); }
VT_HLE(sceGxmTextureInitCube) { ret(ctx, texture_init(ctx, 0x40000000u)); }
VT_HLE(sceGxmTextureInitCubeArbitrary) { ret(ctx, texture_init(ctx, 0xE0000000u)); }
VT_HLE(sceGxmTextureInitLinearStrided) {
    // (texture, data, texFormat, width, height, byteStride): o stride ocupa os campos de mip/filtro.
    using namespace tex;
    const uint32_t t = arg(ctx, 0), data = arg(ctx, 1), fmt = arg(ctx, 2), wd = arg(ctx, 3), ht = arg(ctx, 4), stride = arg(ctx, 5);
    if (!t) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    if (wd == 0 || ht == 0 || wd > 4096 || ht > 4096 || (stride & 3) || stride < 4 || stride > 131072)
        return ret(ctx, GXM_ERROR_INVALID_VALUE);
    std::memset(ptr<uint8_t>(t), 0, 16);
    uint32_t &w0 = w(t, 0), &w1 = w(t, 1), &w2 = w(t, 2), &w3 = w(t, 3);
    const uint32_t sc = (stride >> 2) - 1;
    set(w0, 9, 1, sc & 1);
    set(w0, 10, 2, (sc >> 1) & 3);
    set(w0, 17, 4, (sc >> 3) & 0xF);
    set(w0, 21, 6, (sc >> 7) & 0x3F);
    set(w0, 31, 1, fmt >> 31);
    set(w0, 3, 3, 1);
    set(w0, 6, 3, 1);
    set(w1, 0, 12, ht - 1);
    set(w1, 12, 12, wd - 1);
    set(w1, 24, 5, (fmt >> 24) & 0x1F);
    set(w1, 29, 3, 0xC0000000u >> 29);
    w2 = data & ~3u;
    set(w3, 28, 3, (fmt >> 12) & 7);
    set(w3, 31, 1, 1);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmTextureGetFormat) {
    using namespace tex;
    const uint32_t t = arg(ctx, 0);
    ret(ctx, (get(w(t, 0), 31, 1) << 31) | (get(w(t, 1), 24, 5) << 24) | (get(w(t, 3), 28, 3) << 12));
}
VT_HLE(sceGxmTextureGetType) { ret(ctx, tex::type(arg(ctx, 0))); }
VT_HLE(sceGxmTextureGetWidth) {
    using namespace tex;
    const uint32_t t = arg(ctx, 0);
    ret(ctx, pot_dims(type(t)) ? 1u << get(w(t, 1), 16, 4) : get(w(t, 1), 12, 12) + 1);
}
VT_HLE(sceGxmTextureGetHeight) {
    using namespace tex;
    const uint32_t t = arg(ctx, 0);
    ret(ctx, pot_dims(type(t)) ? 1u << get(w(t, 1), 0, 4) : get(w(t, 1), 0, 12) + 1);
}
VT_HLE(sceGxmTextureGetStride) {
    using namespace tex;
    const uint32_t t = arg(ctx, 0);
    if (type(t) != 0xC0000000u) return ret(ctx, 0);
    const uint32_t w0 = w(t, 0);
    const uint32_t sc = get(w0, 9, 1) | (get(w0, 10, 2) << 1) | (get(w0, 17, 4) << 3) | (get(w0, 21, 6) << 7);
    ret(ctx, (sc + 1) << 2);
}
VT_HLE(sceGxmTextureGetMipmapCount) {
    using namespace tex;
    const uint32_t t = arg(ctx, 0);
    ret(ctx, type(t) == 0xC0000000u ? 0 : get(w(t, 0), 17, 4) + 1);
}
VT_HLE(sceGxmTextureGetPalette) { ret(ctx, tex::get(tex::w(arg(ctx, 0), 3), 0, 26) << 6); }
VT_HLE(sceGxmTextureSetPalette) {
    tex::set(tex::w(arg(ctx, 0), 3), 0, 26, arg(ctx, 1) >> 6);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmTextureSetMinFilter) {
    if (tex::type(arg(ctx, 0)) != 0xC0000000u) tex::set(tex::w(arg(ctx, 0), 0), 10, 2, arg(ctx, 1));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmTextureSetMagFilter) {
    tex::set(tex::w(arg(ctx, 0), 0), 12, 2, arg(ctx, 1));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmTextureSetUAddrMode) {
    tex::set(tex::w(arg(ctx, 0), 0), 6, 3, arg(ctx, 1));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmTextureSetVAddrMode) {
    tex::set(tex::w(arg(ctx, 0), 0), 3, 3, arg(ctx, 1));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmTextureSetMipFilter) {
    if (tex::type(arg(ctx, 0)) != 0xC0000000u) tex::set(tex::w(arg(ctx, 0), 0), 9, 1, arg(ctx, 1) ? 1 : 0);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmTextureSetMipmapCount) {
    // mip_count guarda níveis - 1 (até 13 níveis).
    const uint32_t n = arg(ctx, 1);
    if (n > 13) return ret(ctx, GXM_ERROR_INVALID_VALUE);
    if (tex::type(arg(ctx, 0)) != 0xC0000000u) tex::set(tex::w(arg(ctx, 0), 0), 17, 4, n ? n - 1 : 0);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmTextureSetLodMin) {
    // lod_min: 2 bits baixos na palavra 2 (bits 0..1), 2 altos na palavra 3 (bits 26..27).
    const uint32_t v = arg(ctx, 1);
    if (tex::type(arg(ctx, 0)) != 0xC0000000u) {
        tex::set(tex::w(arg(ctx, 0), 2), 0, 2, v & 3);
        tex::set(tex::w(arg(ctx, 0), 3), 26, 2, v >> 2);
    }
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmTextureSetLodBias) {
    if (tex::type(arg(ctx, 0)) != 0xC0000000u) tex::set(tex::w(arg(ctx, 0), 0), 21, 6, arg(ctx, 1));
    ret(ctx, SCE_OK);
}

// ============================================================= cenas e desenho
VT_HLE(sceGxmBeginScene) {
    // (context, flags, renderTarget, validRegion, vertexSyncObject, fragmentSyncObject, colorSurface, depthStencil)
    auto c = context_of(arg(ctx, 0));
    if (!c) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    c->in_scene = true;
    c->scene = Scene{ arg(ctx, 2), arg(ctx, 6), arg(ctx, 7), {} };
    c->pular = pulo_decide(arg(ctx, 6) ? arg(ctx, 6) : arg(ctx, 7));
    if (c->pular) return ret(ctx, SCE_OK);
    if (vk_on() && arg(ctx, 6)) {
        bool load;
        {
            const std::lock_guard<std::mutex> lock(g_gxm_mutex);
            load = g_force_load.count(arg(ctx, 7)) != 0;
        }
        if (!load) gvk::begin_scene(rd32(arg(ctx, 6) + 20));
    } else if (vk_on() && arg(ctx, 7) && arg(ctx, 2)) {
        if (census()) g_census["cena só de profundidade"]++;
        gvk::begin_scene(rd32(arg(ctx, 7) + 8));
    }
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmEndScene) {
    // (context, const SceGxmNotification *vertexNotification, const SceGxmNotification *fragmentNotification)
    auto c = context_of(arg(ctx, 0));
    if (!c) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    c->in_scene = false;
    g_scenes++;
    // Sem GPU ainda: a cena "termina" já; as notificações liberam o jogo para reusar os buffers.
    for (int k = 1; k <= 2; k++)
        if (const uint32_t n = arg(ctx, k))
            if (const uint32_t addr = rd32(n))
                __atomic_store_n(ptr<uint32_t>(addr), rd32(n + 4), __ATOMIC_RELEASE);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmDisplayQueueAddEntry) {
    g_present_any++;
    // (oldBuffer, newBuffer, const void *callbackData)
    if (dumping()) dump_write(arg(ctx, 1));
    g_submitted++;
    // F9: captura o próximo quadro em capturas/quadro_N (desenhos, texturas, memória e os alvos que o renderizador
    // conhece), para achar defeito de imagem fora do jogo
    if (gvk::win::take_capture() && !dumping()) {
        g_dump_frame = g_submitted.load() + 1;
        g_dump_dir = "capturas/quadro_" + std::to_string(g_dump_frame);
        g_dump_textures.clear();
        std::filesystem::create_directories(g_dump_dir);
        if (FILE *f = fopen((g_dump_dir + "/alvos.txt").c_str(), "w")) {
            for (uint32_t t : gvk::targets()) fprintf(f, "%08x\n", t);
            fclose(f);
        }
        logf("vitart: F9: capturando o quadro %u em %s", g_dump_frame, g_dump_dir.c_str());
    }
    DisplayEntry e;
    e.pular = quadro_pulado(g_submitted.load());
    if (arg(ctx, 2) && g_display_data_size)
        e.data.assign(ptr<uint8_t>(arg(ctx, 2)), ptr<uint8_t>(arg(ctx, 2)) + g_display_data_size);
    std::unique_lock<std::mutex> lock(g_dq_mutex);
    g_dq_cv.wait(lock, [] { return g_dq.size() < g_display_max_pending; });
    g_dq.push_back(std::move(e));
    lock.unlock();
    g_dq_cv.notify_all();
    ret(ctx, SCE_OK);
}

VT_HLE(sceGxmSetVertexProgram) { if (auto c = context_of(arg(ctx, 0))) c->vprog = arg(ctx, 1); }
VT_HLE(sceGxmSetFragmentProgram) { if (auto c = context_of(arg(ctx, 0))) c->fprog = arg(ctx, 1); }
VT_HLE(sceGxmSetVertexStream) {
    auto c = context_of(arg(ctx, 0));
    if (c && arg(ctx, 1) < 16) c->streams[arg(ctx, 1)] = arg(ctx, 2);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmSetFragmentTexture) {
    auto c = context_of(arg(ctx, 0));
    const uint32_t slot = arg(ctx, 1), tp = arg(ctx, 2);
    if (c && slot < 16) {
        c->textures[slot] = tp;
        uint32_t rs = 0, rsz = 0;
        if (tp && region_of(tp, &rs, &rsz, nullptr) && (uint64_t)tp + 16 <= (uint64_t)rs + rsz) {
            std::memcpy(c->tex_data[slot], ptr<uint32_t>(tp), 16);
            c->tex_snap[slot] = true;
        } else {
            c->tex_snap[slot] = false;
        }
    }
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmDraw) {
    // (context, primType, indexType, indexData, indexCount)
    auto c = context_of(arg(ctx, 0));
    if (!c) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    g_draws++;
    if (dumping()) {
        for (uint32_t t : c->textures) dump_texture(t);
        dump_draw(*c, arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), arg(ctx, 4));
    }
    if (vk_on()) vk_draw(*c, arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), arg(ctx, 4));
    if (c->in_scene && c->scene.draws.size() < 100000)
        c->scene.draws.push_back(DrawCall{ arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), arg(ctx, 4), c->vprog, c->fprog });
        g_draw_count.fetch_add(1, std::memory_order_relaxed);
        // VITART_UNIFORM_LOG=nome1,nome2 (diagnóstico): valor, no desenho, de uniforms do buffer padrão (o jogo escreve os
        // dos shaders 3D direto no buffer reservado, sem sceGxmSetUniformDataF)
        if (static const char *ul = getenv("VITART_UNIFORM_LOG"); ul && ul[0] != '*') {
            for (int lado = 0; lado < 2; lado++) {
                const uint32_t h = lado ? c->fprog : c->vprog, ub = lado ? c->funiform : c->vuniform;
                if (!h || !ub) continue;
                const uint32_t prog = rd32(h);
                if (rd32(prog) != 0x00505847u) continue;
                const uint32_t np = rd32(prog + 0x24);
                for (uint32_t i = 0; i < np && i < 256; i++) {
                    const uint32_t pa = prog + 0x28 + rd32(prog + 0x28) + 16 * i;
                    if ((ptr<uint8_t>(pa)[4] & 0xF) != 1) continue; // só uniforms
                    const char *nome = ptr<char>(pa + rd32(pa));
                    const size_t ln = std::strlen(nome);
                    bool quer = false;
                    for (const char *q = std::strstr(ul, nome); q && !quer; q = std::strstr(q + 1, nome))
                        quer = (q == ul || q[-1] == ',') && (q[ln] == 0 || q[ln] == ',');
                    if (!quer) continue;
                    const uint32_t comps = std::max<uint32_t>(1, ptr<uint8_t>(pa)[5] & 0xF), res = rd32(pa + 12);
                    std::string v = std::string(nome) + " (GXP " + std::to_string(prog) + "):";
                    for (uint32_t k = 0; k < comps && k < 4; k++) {
                        float f;
                        const uint32_t w = rd32(ub + 4 * (res + k));
                        std::memcpy(&f, &w, 4);
                        char b2[24];
                        std::snprintf(b2, sizeof b2, " %g", f);
                        v += b2;
                    }
                    static std::mutex m;
                    static std::set<std::string> vistos;
                    std::lock_guard<std::mutex> lk(m);
                    if (vistos.size() < 300 && vistos.insert(v).second) logf("vitart: uniform no desenho %s", v.c_str());
                }
            }
        }
        if (static const bool gn = getenv("VITART_GXP_NOMES") != nullptr; gn) {
            std::lock_guard<std::mutex> lp(g_gxp_pos_m);
            static uint64_t total = 0, com_gxp = 0;
            total++;
            for (uint32_t h : {c->vprog, c->fprog}) {
                if (h && rd32(rd32(h)) == 0x00505847u) com_gxp++; // controle: o handle aponta para um GXP?
                if (h && g_gxp_pos.count(rd32(h))) g_gxp_pos_desenhos[rd32(h)]++;
            }
            if ((total & 0xFFFFF) == 1) logf("vitart: pós-efeitos (controle): %zu programas marcados; %llu de %llu handles apontam para GXP",
                                             g_gxp_pos.size(), (unsigned long long)com_gxp, (unsigned long long)(2 * total));
            static uint32_t ultimo = 0;
            const uint32_t q = present_count();
            if (q / 600 != ultimo / 600) {
                ultimo = q;
                std::string t;
                for (auto &[pg, n] : g_gxp_pos_desenhos) t += " " + std::to_string(n) + "x[" + g_gxp_pos[pg] + "]";
                logf("vitart: pós-efeitos desenhados até o quadro %u:%s", q, t.empty() ? " nenhum" : t.c_str());
            }
        }
    ret(ctx, SCE_OK);
}

// Reserva no anel do contexto o default uniform buffer do programa ativo.
static uint32_t reserve_uniforms(uint32_t &ring, uint32_t &size, uint32_t &pos, uint32_t prog_handle) {
    const uint32_t prog = prog_handle ? rd32(prog_handle) : 0;
    const uint32_t bytes = prog ? rd32(prog + 0x64) * 4 : 0;
    const uint32_t need = (bytes + 15) & ~15u;
    if (!ring || !size) return 0;
    if (pos + need > size) pos = 0;
    const uint32_t a = ring + pos;
    pos += need ? need : 16;
    return a;
}
VT_HLE(sceGxmReserveVertexDefaultUniformBuffer) {
    auto c = context_of(arg(ctx, 0));
    if (!c || !arg(ctx, 1)) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    c->vuniform = reserve_uniforms(c->vertex_ring, c->vertex_ring_size, c->vertex_ring_pos, c->vprog);
    wr32(arg(ctx, 1), c->vuniform);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmReserveFragmentDefaultUniformBuffer) {
    auto c = context_of(arg(ctx, 0));
    if (!c || !arg(ctx, 1)) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    c->funiform = reserve_uniforms(c->fragment_ring, c->fragment_ring_size, c->fragment_ring_pos, c->fprog);
    wr32(arg(ctx, 1), c->funiform);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmSetUniformDataF) {
    // (uniformBuffer, parameter, componentOffset, componentCount, const float *sourceData)
    const uint32_t buf = arg(ctx, 0), param = arg(ctx, 1), off = arg(ctx, 2), n = arg(ctx, 3), src = arg(ctx, 4);
    if (!buf || !param || !src) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    const uint32_t comps = *ptr<uint8_t>(param + 5) & 15, type = *ptr<uint8_t>(param + 4) >> 4, array = rd32(param + 8);
    // VITART_UNIFORM_LOG=nome1,nome2 (diagnóstico): valores distintos que o jogo grava nesses parâmetros
    if (static const char *ul = getenv("VITART_UNIFORM_LOG"); ul) {
        const char *nome = ptr<char>(param + rd32(param));
        const size_t ln = std::strlen(nome);
        if (ul[0] == '*') { // todos os nomes (uma vez cada)
            static std::mutex mn;
            static std::set<std::string> nomes;
            std::lock_guard<std::mutex> lk(mn);
            if (nomes.size() < 400 && nomes.insert(nome).second)
                logf("vitart: uniform (nome) '%s' param 0x%08x off %u n %u", nome, param, off, n);
        }
        for (const char *q = std::strstr(ul, nome); q; q = std::strstr(q + 1, nome))
            if ((q == ul || q[-1] == ',') && (q[ln] == 0 || q[ln] == ',')) {
                static std::mutex m;
                static std::set<std::string> vistos;
                std::string v = std::string(nome) + " off " + std::to_string(off) + ":";
                for (uint32_t k = 0; k < n && k < 8; k++) {
                    float f;
                    const uint32_t w = rd32(src + 4 * k);
                    std::memcpy(&f, &w, 4);
                    char b2[24];
                    std::snprintf(b2, sizeof b2, " %g", f);
                    v += b2;
                }
                std::lock_guard<std::mutex> lk(m);
                if (vistos.size() < 200 && vistos.insert(v).second) logf("vitart: uniform %s", v.c_str());
                break;
            }
    }
    if (type == 0 && array > 1 && comps > 1) {
        // Array de vetores float: cada elemento ocupa comps*4 bytes alinhados a 8 (float3 -> 16), e o
        // deslocamento conta componentes dentro desses elementos. Copiar contíguo punha o 2º vec3 de
        // g_LightDir uma palavra antes e o shader lia sobra do anel (manchas no rosto do Kratos).
        const uint32_t stride = (comps * 4 + 7) & ~7u;
        for (uint32_t k = 0; k < n; k++) {
            const uint32_t c = off + k;
            wr32(buf + 4 * rd32(param + 12) + (c / comps) * stride + (c % comps) * 4, rd32(src + 4 * k));
        }
    } else {
        const uint32_t base = buf + 4 * (rd32(param + 12) + off);
        std::memcpy(ptr<uint8_t>(base), ptr<uint8_t>(src), 4 * n);
    }
    static const bool trace_uniforms = std::getenv("VITART_TRACE_UNIFORMS") != nullptr; // getenv é caro: 1x
    if (trace_uniforms) {
        // Diagnóstico: quem envia cada uniform (uma linha por par chamador/nome).
        static std::mutex mu;
        static std::set<std::pair<uint32_t, std::string>> seen;
        const std::string name = gstr(param + rd32(param));
        const std::lock_guard<std::mutex> lock(mu);
        if (seen.insert({ ctx->r[14], name }).second) {
            const float *f = ptr<float>(src);
            logf("vitart: uniform %s n=%u off=%u src=0x%08x lr=0x%08x primeiros: %g %g %g %g | %g %g %g %g", name.c_str(), n, off,
                src, ctx->r[14], f[0], f[1], f[2], f[3], n > 15 ? f[12] : 0, n > 15 ? f[13] : 0, n > 15 ? f[14] : 0, n > 15 ? f[15] : 0);
        }
    }
    ret(ctx, SCE_OK);
}

// Desenho pré-computado: o estado vive na memória que o jogo fornece.
VT_HLE(sceGxmGetPrecomputedDrawSize) { ret(ctx, 0x40); }
VT_HLE(sceGxmPrecomputedDrawInit) {
    // (state, vertexProgram, memory)
    std::memset(ptr<uint8_t>(arg(ctx, 0)), 0, 0x14);
    wr32(arg(ctx, 0) + 0, arg(ctx, 1));
    wr32(arg(ctx, 0) + 4, arg(ctx, 2));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmPrecomputedDrawSetParams) {
    // (state, primType, indexType, indexData, indexCount): guardado na memória do estado
    const uint32_t mem = rd32(arg(ctx, 0) + 4);
    if (mem) {
        wr32(mem + 0, arg(ctx, 1));
        wr32(mem + 4, arg(ctx, 2));
        wr32(mem + 8, arg(ctx, 3));
        wr32(mem + 12, arg(ctx, 4));
    }
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmPrecomputedDrawSetVertexStream) {
    const uint32_t mem = rd32(arg(ctx, 0) + 4);
    if (mem && arg(ctx, 1) < 8) wr32(mem + 16 + 4 * arg(ctx, 1), arg(ctx, 2));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmDrawPrecomputed) {
    // (context, const SceGxmPrecomputedDraw *state): programa de vértice e streams vêm do estado.
    g_draws++;
    const uint32_t st = arg(ctx, 1);
    if (st && vk_on())
        if (auto c = context_of(arg(ctx, 0))) {
            Context tmp = *c;
            tmp.vprog = rd32(st);
            const uint32_t mem = rd32(st + 4);
            for (int i = 0; i < 8; i++) tmp.streams[i] = rd32(mem + 16 + 4 * i);
            vk_draw(tmp, rd32(mem), rd32(mem + 4), rd32(mem + 8), rd32(mem + 12));
        }
    if (st && dumping())
        if (auto c = context_of(arg(ctx, 0))) {
            Context tmp = *c;
            tmp.vprog = rd32(st);
            const uint32_t mem = rd32(st + 4);
            for (int i = 0; i < 8; i++) tmp.streams[i] = rd32(mem + 16 + 4 * i);
            for (uint32_t t : tmp.textures) dump_texture(t);
            dump_draw(tmp, rd32(mem), rd32(mem + 4), rd32(mem + 8), rd32(mem + 12));
        }
    ret(ctx, SCE_OK);
}

// Estado fixo: só registrado quando o renderizador existir; por ora aceito.
VT_HLE(sceGxmSetVertexUniformBuffer) {
    auto c = context_of(arg(ctx, 0));
    uint32_t idx = arg(ctx, 1), buf = arg(ctx, 2);
    if (c && idx < 16) {
        c->vub[idx] = buf;
        if (idx == 0) c->vuniform = buf;
    }
    ret(ctx, 0);
}
VT_HLE(sceGxmSetFragmentUniformBuffer) {
    auto c = context_of(arg(ctx, 0));
    uint32_t idx = arg(ctx, 1), buf = arg(ctx, 2);
    if (c && idx < 16) {
        c->fub[idx] = buf;
        if (idx == 0) c->funiform = buf;
    }
    ret(ctx, 0);
}
VT_HLE(sceGxmGetPrecomputedVertexStateSize) { ret(ctx, 0x80); }
VT_HLE(sceGxmGetPrecomputedFragmentStateSize) { ret(ctx, 0x80); }
VT_HLE(sceGxmPrecomputedVertexStateInit) {
    std::memset(ptr<uint8_t>(arg(ctx, 0)), 0, 0x10);
    wr32(arg(ctx, 0) + 0, arg(ctx, 1));
    wr32(arg(ctx, 0) + 4, arg(ctx, 2));
    if (arg(ctx, 2)) std::memset(ptr<uint8_t>(arg(ctx, 2)), 0, 0x80);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmPrecomputedVertexStateSetUniformBuffer) {
    const uint32_t mem = rd32(arg(ctx, 0) + 4);
    if (mem && arg(ctx, 1) < 16) wr32(mem + 4 * arg(ctx, 1), arg(ctx, 2));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmPrecomputedVertexStateSetAllUniformBuffers) {
    const uint32_t mem = rd32(arg(ctx, 0) + 4);
    if (mem && arg(ctx, 1)) std::memcpy(ptr<uint8_t>(mem), ptr<uint8_t>(arg(ctx, 1)), 64);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmSetPrecomputedVertexState) {
    struct SavedVub { uint32_t vub[16]; uint32_t vuniform; bool active; };
    static std::map<const void *, SavedVub> s_saved_vub;
    const uint32_t st = arg(ctx, 1);
    if (auto c = context_of(arg(ctx, 0))) {
        SavedVub &sv = s_saved_vub[c.get()];
        if (!st) {
            if (sv.active) {
                std::memcpy(c->vub, sv.vub, sizeof sv.vub);
                c->vuniform = sv.vuniform;
                sv.active = false;
            }
        } else {
            if (!sv.active) {
                std::memcpy(sv.vub, c->vub, sizeof sv.vub);
                sv.vuniform = c->vuniform;
                sv.active = true;
            }
            c->vprog = rd32(st);
            const uint32_t mem = rd32(st + 4);
            if (mem && ptr<uint8_t>(mem + 63)) {
                for (uint32_t i = 0; i < 16; i++) {
                    c->vub[i] = rd32(mem + 4 * i);
                }
                c->vuniform = c->vub[0];
                static int logged = 0;
                if (logged < 3) {
                    logged++;
                    logf("ngsp prevs: v0=%08x v1=%08x v2=%08x v3=%08x",
                         c->vub[0], c->vub[1], c->vub[2], c->vub[3]);
                }
            }
        }
    }
    ret(ctx, SCE_OK);
}
struct PfTexState {
    uint8_t desc[16][16] = {};
    bool valid[16] = {};
};
static std::unordered_map<uint32_t, PfTexState> g_pf_tex;
VT_HLE(sceGxmPrecomputedFragmentStateInit) {
    std::memset(ptr<uint8_t>(arg(ctx, 0)), 0, 0x10);
    wr32(arg(ctx, 0) + 0, arg(ctx, 1));
    wr32(arg(ctx, 0) + 4, arg(ctx, 2));
    if (arg(ctx, 2)) {
        std::memset(ptr<uint8_t>(arg(ctx, 2)), 0, 0x80);
        g_pf_tex.erase(arg(ctx, 2));
    }
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmPrecomputedFragmentStateSetUniformBuffer) {
    const uint32_t mem = rd32(arg(ctx, 0) + 4);
    if (mem && arg(ctx, 1) < 16) wr32(mem + 4 * arg(ctx, 1), arg(ctx, 2));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmPrecomputedFragmentStateSetAllUniformBuffers) {
    const uint32_t mem = rd32(arg(ctx, 0) + 4);
    if (mem && arg(ctx, 1)) std::memcpy(ptr<uint8_t>(mem), ptr<uint8_t>(arg(ctx, 1)), 64);
    ret(ctx, SCE_OK);
}
static void pf_copy_texture_host(uint32_t mem, uint32_t slot, uint32_t tp) {
    PfTexState &st = g_pf_tex[mem];
    uint32_t rs = 0, rsz = 0;
    if (tp && region_of(tp, &rs, &rsz, nullptr) && (uint64_t)tp + 16 <= (uint64_t)rs + rsz) {
        std::memcpy(st.desc[slot], ptr<uint8_t>(tp), 16);
        st.valid[slot] = true;
    } else {
        std::memset(st.desc[slot], 0, 16);
        st.valid[slot] = false;
    }
}
VT_HLE(sceGxmPrecomputedFragmentStateSetAllTextures) {
    const uint32_t mem = rd32(arg(ctx, 0) + 4), tp = arg(ctx, 1);
    if (mem) {
        wr32(mem + 64, tp);
        if (tp) {
            for (uint32_t i = 0; i < 16; i++) pf_copy_texture_host(mem, i, tp + 16 * i);
        } else {
            g_pf_tex.erase(mem);
        }
    }
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmPrecomputedFragmentStateSetTexture) {
    const uint32_t mem = rd32(arg(ctx, 0) + 4), slot = arg(ctx, 1);
    if (mem && slot < 16) pf_copy_texture_host(mem, slot, arg(ctx, 2));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmPrecomputedFragmentStateSetDefaultUniformBuffer) {
    const uint32_t mem = rd32(arg(ctx, 0) + 4);
    if (mem) wr32(mem + 68, arg(ctx, 1));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmSetPrecomputedFragmentState) {
    const uint32_t st = arg(ctx, 1);
    if (st) {
        if (auto c = context_of(arg(ctx, 0))) {
            c->fprog = rd32(st);
            const uint32_t mem = rd32(st + 4);
            if (mem) {
                for (int i = 0; i < 16; i++)
                    if (uint32_t u = rd32(mem + 4 * i)) c->fub[i] = u;
                if (rd32(mem + 68)) c->funiform = rd32(mem + 68);
                else if (rd32(mem)) c->funiform = rd32(mem);
                auto it = g_pf_tex.find(mem);
                if (it != g_pf_tex.end()) {
                    for (int i = 0; i < 16; i++) {
                        if (it->second.valid[i]) {
                            c->textures[i] = mem;
                            std::memcpy(c->tex_data[i], it->second.desc[i], 16);
                            c->tex_snap[i] = true;
                        } else {
                            c->textures[i] = 0;
                            c->tex_snap[i] = false;
                        }
                    }
                }
            }
        }
    }
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmSetViewport) {
    // (context, xOffset, xScale, yOffset, yScale, zOffset, zScale): guarda r1..r3+pilha e s0..s5
    if (auto c = context_of(arg(ctx, 0)))
        for (int i = 0; i < 6; i++) {
            c->viewport_r[i] = arg(ctx, 1 + i);
            c->viewport_s[i] = (uint32_t)(ctx->d[i / 2] >> (32 * (i & 1)));
        }
}
VT_HLE(sceGxmSetCullMode) { if (auto c = context_of(arg(ctx, 0))) c->cull = arg(ctx, 1); }
VT_HLE(sceGxmSetTwoSidedEnable) { if (auto c = context_of(arg(ctx, 0))) c->two_sided = arg(ctx, 1); }
VT_HLE(sceGxmSetFrontDepthFunc) { if (auto c = context_of(arg(ctx, 0))) c->depth_func = arg(ctx, 1); }
VT_HLE(sceGxmSetBackDepthFunc) { if (auto c = context_of(arg(ctx, 0))) c->back_depth_func = arg(ctx, 1); }
VT_HLE(sceGxmSetFrontDepthWriteEnable) { if (auto c = context_of(arg(ctx, 0))) c->depth_write = arg(ctx, 1); }
VT_HLE(sceGxmSetBackDepthWriteEnable) { if (auto c = context_of(arg(ctx, 0))) c->back_depth_write = arg(ctx, 1); }
// (context, func, stencilFail, depthFail, depthPass, compareMask, writeMask): func em bits 25..27, as
// operações e as funções na mesma ordem do Vulkan.
static void set_stencil(arc_ctx *ctx, bool front) {
    auto c = context_of(arg(ctx, 0));
    if (!c) return;
    gvk::Stencil &st = front ? c->stencil_front : c->stencil_back;
    st.func = (uint8_t)((arg(ctx, 1) >> 25) & 7);
    st.fail = (uint8_t)(arg(ctx, 2) & 7);
    st.zfail = (uint8_t)(arg(ctx, 3) & 7);
    st.zpass = (uint8_t)(arg(ctx, 4) & 7);
    st.cmask = (uint8_t)arg(ctx, 5);
    st.wmask = (uint8_t)arg(ctx, 6);
}
VT_HLE(sceGxmSetFrontStencilFunc) { set_stencil(ctx, true); }
VT_HLE(sceGxmSetBackStencilFunc) { set_stencil(ctx, false); }
VT_HLE(sceGxmSetFrontStencilRef) { if (auto c = context_of(arg(ctx, 0))) c->stencil_front.ref = (uint8_t)arg(ctx, 1); }
VT_HLE(sceGxmSetBackStencilRef) { if (auto c = context_of(arg(ctx, 0))) c->stencil_back.ref = (uint8_t)arg(ctx, 1); }
VT_HLE(sceGxmSetFrontPolygonMode) {}

// ---- o que o SFxT usa a mais que o GoW
// Superfície (layout nosso, sceGxmColorSurfaceInit): +0 formato, +20 dados. Profundidade: +0 formato.
VT_HLE(sceGxmColorSurfaceGetStrideInPixels) { ret(ctx, arg(ctx, 0) ? rd32(arg(ctx, 0) + 16) : 0); }
VT_HLE(sceGxmColorSurfaceInitDisabled) {
    if (arg(ctx, 0)) std::memset(ptr<uint8_t>(arg(ctx, 0)), 0, 0x30);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmDepthStencilSurfaceInitDisabled) {
    if (arg(ctx, 0)) std::memset(ptr<uint8_t>(arg(ctx, 0)), 0, 0x20);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmColorSurfaceGetFormat) { ret(ctx, arg(ctx, 0) ? rd32(arg(ctx, 0)) : 0); }
VT_HLE(sceGxmColorSurfaceGetData) { ret(ctx, arg(ctx, 0) ? rd32(arg(ctx, 0) + 20) : 0); }
VT_HLE(sceGxmDepthStencilSurfaceGetFormat) { ret(ctx, arg(ctx, 0) ? rd32(arg(ctx, 0)) : 0); }
VT_HLE(sceGxmTextureSetData) {
    const uint32_t t = arg(ctx, 0), data = arg(ctx, 1);
    if (!t) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    tex::w(t, 2) = (data & ~3u) | (tex::w(t, 2) & 3u);
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmTextureGetMipmapCountUnsafe) {
    const uint32_t t = arg(ctx, 0);
    ret(ctx, (t && tex::type(t) != 0xC0000000u) ? tex::get(tex::w(t, 0), 17, 4) + 1 : 0);
}
VT_HLE(sceGxmTextureGetUAddrModeSafe) {
    const uint32_t t = arg(ctx, 0);
    ret(ctx, t ? tex::get(tex::w(t, 0), 6, 3) : 0);
}
VT_HLE(sceGxmTextureGetVAddrModeSafe) {
    const uint32_t t = arg(ctx, 0);
    ret(ctx, t ? tex::get(tex::w(t, 0), 3, 3) : 0);
}
VT_HLE(sceGxmTextureGetMagFilter) {
    const uint32_t t = arg(ctx, 0);
    ret(ctx, t ? tex::get(tex::w(t, 0), 12, 2) : 0);
}
VT_HLE(sceGxmTextureGetMinFilter) {
    const uint32_t t = arg(ctx, 0);
    ret(ctx, (t && tex::type(t) != 0xC0000000u) ? tex::get(tex::w(t, 0), 10, 2) : 0);
}
VT_HLE(sceGxmTextureGetMipFilter) {
    const uint32_t t = arg(ctx, 0);
    ret(ctx, (t && tex::type(t) != 0xC0000000u) ? tex::get(tex::w(t, 0), 9, 1) : 0);
}
VT_HLE(sceGxmTextureGetLodMin) {
    const uint32_t t = arg(ctx, 0);
    ret(ctx, (t && tex::type(t) != 0xC0000000u) ? (tex::get(tex::w(t, 2), 0, 2) | (tex::get(tex::w(t, 3), 26, 2) << 2)) : 0);
}
VT_HLE(sceGxmTextureGetGammaMode) {
    const uint32_t t = arg(ctx, 0);
    ret(ctx, t ? (tex::get(tex::w(t, 0), 27, 2) << 27) : 0);
}
VT_HLE(sceGxmTextureSetGammaMode) {
    const uint32_t t = arg(ctx, 0);
    if (!t) return ret(ctx, GXM_ERROR_INVALID_POINTER);
    tex::set(tex::w(t, 0), 27, 2, arg(ctx, 1) >> 27);
    ret(ctx, SCE_OK);
}

VT_HLE(sceGxmTextureGetData) { ret(ctx, arg(ctx, 0) ? (tex::w(arg(ctx, 0), 2) & ~3u) : 0); }
// "Safe": a mesma coisa, só que o SDK confere se o modo vale para o tipo da textura
VT_HLE(sceGxmTextureSetUAddrModeSafe) {
    tex::set(tex::w(arg(ctx, 0), 0), 6, 3, arg(ctx, 1));
    ret(ctx, SCE_OK);
}
VT_HLE(sceGxmTextureSetVAddrModeSafe) {
    tex::set(tex::w(arg(ctx, 0), 0), 3, 3, arg(ctx, 1));
    ret(ctx, SCE_OK);
}
// Estados que o renderizador ainda não usa: aceitos sem efeito
VT_HLE(sceGxmSetFrontVisibilityTestEnable) {}
VT_HLE(sceGxmSetBackVisibilityTestEnable) {}
VT_HLE(sceGxmSetFrontDepthBias) {}
VT_HLE(sceGxmSetBackDepthBias) {}
VT_HLE(sceGxmSetFrontFragmentProgramEnable) {
    if (auto c = context_of(arg(ctx, 0))) {
        const uint32_t mode = arg(ctx, 1);
        c->front_frag_enable = (mode == 0);
        static int n = 0;
        if (n < 10) { n++; logf("ngsp SetFrontFragEnable: 0x%x", mode); }
    }
}
VT_HLE(sceGxmSetViewportEnable) {
    if (auto c = context_of(arg(ctx, 0))) {
        const uint32_t mode = arg(ctx, 1);
        c->viewport_enable = (mode != 0);
        static int n = 0;
        if (n < 12) { n++; logf("ngsp SetViewportEnable: 0x%x", mode); }
    }
}
VT_HLE(sceGxmSetBackFragmentProgramEnable) {}
VT_HLE(sceGxmMidSceneFlush) { ret(ctx, SCE_OK); }
// (renderTarget, SceUID *): o bloco de memória do driver; não existe aqui
VT_HLE(sceGxmRenderTargetGetDriverMemBlock) {
    if (arg(ctx, 1)) wr32(arg(ctx, 1), 0xFFFFFFFFu);
    ret(ctx, SCE_OK);
}

VT_HLE(sceGxmSetUserMarker) { ret(ctx, SCE_OK); }
VT_HLE(sceGxmPushUserMarker) { ret(ctx, SCE_OK); }
VT_HLE(sceGxmPopUserMarker) { ret(ctx, SCE_OK); }
VT_HLE(sceGxmPadHeartbeat) { ret(ctx, SCE_OK); }
VT_HLE(sceGxmSetRegionClip) {
    if (auto c = context_of(arg(ctx, 0))) {
        c->clip_mode = arg(ctx, 1);
        c->clip[0] = arg(ctx, 2);
        c->clip[1] = arg(ctx, 3);
        c->clip[2] = arg(ctx, 4);
        c->clip[3] = arg(ctx, 5);
        static int n = 0;
        if (n < 20) {
            n++;
            logf("ngsp RegionClip: mode=%u (%u,%u)-(%u,%u)", c->clip_mode, c->clip[0], c->clip[1], c->clip[2], c->clip[3]);
        }
    }
}
VT_HLE(sceGxmSetFrontPointLineWidth) {}
VT_HLE(sceGxmFinish) { ret(ctx, SCE_OK); }
VT_HLE(sceGxmGetNotificationRegion) {
    // Região de notificações (palavras que a GPU escreve ao terminar): memória do guest zerada.
    static const uint32_t region = new_object(0x1000, "gxm:notification-region");
    ret(ctx, region);
}
VT_HLE(sceGxmProgramParameterGetIndex) {
    const uint32_t prog = arg(ctx, 0), param = arg(ctx, 1);
    ret(ctx, prog && param ? (param - gxp_param(prog, 0)) / 16 : 0);
}
// Transferências 2D: o resultado não é desenhado (os alvos vivem na GPU); a notificação é escrita para
// o jogo não esperar para sempre. Registro do uso para saber se fazem falta.
static void transfer_notify(uint32_t note, const char *what) {
    static std::atomic<int> n{0};
    if (n++ < 4) logf("vitart: %s (sem efeito; notificação 0x%08x)", what, note);
    if (note && rd32(note)) wr32(rd32(note), rd32(note + 4)); // SceGxmNotification {address, value}
}
VT_HLE(sceGxmTransferCopy) { transfer_notify(arg(ctx, 19), "sceGxmTransferCopy"); ret(ctx, SCE_OK); }
VT_HLE(sceGxmTransferDownscale) { transfer_notify(arg(ctx, 14), "sceGxmTransferDownscale"); ret(ctx, SCE_OK); }

} // namespace vt

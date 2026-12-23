// Renderizador Vulkan dos desenhos do GXM (ver gxm_vk.h).
//
// Os desenhos de um quadro vão para um único command buffer, com vértices, índices, uniforms e texturas
// num anel de upload mapeado e um pool de descritores por quadro. O render pass fica aberto enquanto o
// alvo não muda. Ler um alvo como textura no mesmo quadro grava uma cópia para uma imagem amostrável no
// próprio fluxo (sem laço de realimentação e sem esperar a GPU). A espera só acontece ao apresentar, ao
// ler um alvo ou quando o anel enche.
#include "gxm_vk.h"
#include "game.h"
#include "gxm_overlay.h"
#include "gxm_window.h"
#include "pbr.h"
#include "trophy_banner.h"
#include "post_shaders.h"
#include "post_upscale.h"
#include "present_shaders.h"
#include "menu_opcoes.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#ifdef __ANDROID__
#define VK_USE_PLATFORM_ANDROID_KHR
#include <android/native_window.h>
#include "android/droid.h"
#include <thread>
#endif
#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <unordered_set>
#include <tuple>
#include <unordered_map>
namespace vt { extern uint8_t *g_guest; } // no PC o plat.h não declara
#ifdef __ANDROID__
#include <dlfcn.h>
#endif

namespace vt {
void logf(const char *fmt, ...); // core.cpp
std::string ini_str(const char *key, const char *def);
}

namespace gvk::vkb {
bool vertex_format_ok(uint32_t fmt, uint32_t comps); // mais abaixo (fora do namespace anônimo)
namespace {

std::string g_err;
VkInstance g_inst = VK_NULL_HANDLE;
VkPhysicalDevice g_phys = VK_NULL_HANDLE;
VkDevice g_dev = VK_NULL_HANDLE;
VkQueue g_queue = VK_NULL_HANDLE;
uint32_t g_qfam = 0;
VkCommandPool g_pool = VK_NULL_HANDLE;
VkCommandBuffer g_cmd = VK_NULL_HANDLE;
VkCommandBuffer g_cur = VK_NULL_HANDLE;  // onde barrier() grava (g_cmd, ou g_pcmd durante a apresentação)
VkCommandBuffer g_pcmd = VK_NULL_HANDLE; // apresentação: buffer e fence próprios, sem esperar a GPU
VkFence g_pfence = VK_NULL_HANDLE;
VkFence g_fence = VK_NULL_HANDLE;
VkPhysicalDeviceMemoryProperties g_memprops{};
VkRenderPass g_rp = VK_NULL_HANDLE;
VkRenderPass g_rp_clear = VK_NULL_HANDLE; // o mesmo, com a profundidade e o stencil limpos no começo (compatível)
VkRenderPass g_rp_clear_dc = VK_NULL_HANDLE; // cor DONT_CARE + depth/stencil CLEAR (tile-based / Mali-G57)
VkPipeline g_last_pipe = VK_NULL_HANDLE;
VkViewport g_last_vp{};
bool g_last_vp_ok = false;
VkDescriptorSetLayout g_dsl[5] = {}; // 3: mapas do PBR, 4: parâmetros do PBR
VkPipelineLayout g_layout = VK_NULL_HANDLE;
VkSampler g_sampler = VK_NULL_HANDLE, g_sampler_nearest = VK_NULL_HANDLE;
constexpr uint32_t kTexBindings = 16;
std::recursive_mutex g_lock; // desenhos vêm da thread de render do jogo, a apresentação da de vídeo

// Swapchain na janela comum (gxm_window.cpp), só com init(..., true).
#ifdef _WIN32
HWND g_hwnd = nullptr;
#else
// a janela do SurfaceView some quando o app vai pro fundo e volta outra: gen diz qual a swapchain usa
ANativeWindow *g_anw = nullptr;
uint32_t g_win_gen = 0;
#endif
VkFormat g_swap_fmt = VK_FORMAT_R8G8B8A8_UNORM;
VkFormat g_ovl_fmt = VK_FORMAT_R8G8B8A8_UNORM; // formato da imagem em que os overlays são gravados (a da tela ou a g_rp_img)
VkSurfaceKHR g_surface = VK_NULL_HANDLE;
VkSwapchainKHR g_swap = VK_NULL_HANDLE;
std::vector<VkImage> g_swap_images;
VkExtent2D g_swap_extent{};
VkSemaphore g_acquired = VK_NULL_HANDLE, g_rendered = VK_NULL_HANDLE;
// um "renderizado" por imagem da swapchain: o único era sinalizado de novo enquanto a apresentação anterior ainda
// esperava por ele (a validação acusava; em driver de celular é espera escondida). Só cresce: um antigo pode estar
// preso numa apresentação da swapchain anterior.
std::vector<VkSemaphore> g_rendered_img;
// Profundidade com stencil (o GXM usa DF32 + S8): a vista de amostragem só tem a profundidade, a de
// anexo tem os dois aspectos.
constexpr VkFormat kColor = VK_FORMAT_R8G8B8A8_UNORM;
// D32S8 no PC; a GPU do celular pode só ter D24S8 (init escolhe)
VkFormat kDepth = VK_FORMAT_D32_SFLOAT_S8_UINT;
constexpr VkImageAspectFlags kDepthAspects = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

Stats g_stats;
// a imagem do jogo na última apresentação (largura, altura) e o tamanho em que ela foi para a tela: monitor do Android
std::atomic<uint32_t> g_res_mostrada[4]{};
// Resolução interna: os alvos do jogo são renderizados em escala x (VITART_VK_SCALE, padrão 2).
// Viewport, scissor e o deslocamento de meio pixel escalam junto; texturas lidas de alvos usam
// coordenadas normalizadas e não mudam.
// Sem VITART_VK_SCALE, a escala acompanha o monitor: a altura nativa do GoW (408) vezes a escala cobre a
// altura da tela (1080p -> 3, 1440p -> 4), e a apresentação reduz com filtro (supersampling).
uint32_t g_scale_override = 0; // escolhida no menu do jogo (set_render_scale)
uint32_t scale_auto() {
    static const uint32_t s = [] {
        const char *e = getenv("VITART_VK_SCALE");
        int v = e ? std::atoi(e) : 0;
        if (!v) {
#ifdef _WIN32
            const int mh = GetSystemMetrics(SM_CYSCREEN);
            v = (mh + 407) / 408;
            v = v < 2 ? 2 : v > 4 ? 4 : v;
#else
            v = 2; // celular: 1440x816 já é bastante pra GPU e pra bateria (o menu de opções sobe)
#endif
        }
        return (uint32_t)(v < 1 ? 1 : v > 8 ? 8 : v);
    }();
    return s;
}
uint32_t scale_now() { return g_scale_override ? g_scale_override : scale_auto(); }
// Ultrawide: os alvos com cara de tela (720x408, as metades e quartos usados nos passes de tela cheia) ficam g_widen
// vezes mais largos no host; o jogo desenha com a proporção maior (game_options.cpp escreve o aspecto da câmera) e
// os 720 pixels do guest se espalham pela largura nova. Sombras e alvos quadrados ficam como estão.
float g_widen = 1.f;
bool alvo_de_tela(uint32_t gw, uint32_t gh) { return gh && gw * 100 >= gh * 170 && gw * 100 <= gh * 182; }
uint32_t host_w(uint32_t gw, uint32_t gh, uint32_t s, float widen) {
    return alvo_de_tela(gw, gh) && widen != 1.f ? ((uint32_t)(gw * s * widen + 1.f) & ~1u) : gw * s;
}
float g_aniso = 1.f;                         // anisotropia máxima dos samplers (1 = desligada)
VkPipelineCache g_pcache = VK_NULL_HANDLE;   // persistido em vk_pipeline_cache.bin
bool g_pcache_dirty = false;
bool g_pbr_ok = true; // o driver tem descritores para a variante PBR (init)
VkQueryPool g_qpool = VK_NULL_HANDLE;
double g_ts_period = 1.0; // ns por tique de timestamp
uint64_t now_ns() {
#if defined(__aarch64__)
    return vt_now_ns();
#endif
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
struct Timer {
    uint64_t &acc, t0 = now_ns();
    explicit Timer(uint64_t &a) : acc(a) {}
    ~Timer() { acc += now_ns() - t0; }
};

// "_2" desde a v0.3.2: a v0.3.1 criava os pipelines em 3 threads no mesmo cache, e driver antigo (Adreno 512.5xx,
// Mali) pode gravar um cache estragado assim (tela preta a cada abertura); o nome novo descarta o cache daquela versão.
constexpr const char *kPcacheFile = "vk_pipeline_cache_2.bin";
// Marca de "compilando": criada antes de criar os pipelines conhecidos e apagada depois. Se a abertura anterior caiu
// no meio (driver que não aguenta algum pipeline da lista), ela ainda está lá: o cache do driver começa vazio e a lista
// do APK fica de fora; na 2ª queda seguida, a lista deste aparelho também.
constexpr const char *kMarcaCompilando = "vk_compilando.marca";
int g_quedas_compilando = 0; // quantas aberturas seguidas caíram compilando (lido da marca no init)
// depois de uma queda seguida de abertura boa sem a lista do APK, ela fica de fora de vez neste aparelho
constexpr const char *kSemSemente = "vk_sem_lista_do_apk.marca";
void save_pcache() {
    if (!g_pcache || !g_pcache_dirty) return;
    size_t n = 0;
    if (vkGetPipelineCacheData(g_dev, g_pcache, &n, nullptr) != VK_SUCCESS || !n) return;
    std::vector<char> data(n);
    if (vkGetPipelineCacheData(g_dev, g_pcache, &n, data.data()) != VK_SUCCESS) return;
    if (FILE *f = std::fopen(kPcacheFile, "wb")) {
        std::fwrite(data.data(), 1, n, f);
        std::fclose(f);
        g_pcache_dirty = false;
    }
}

bool fail(const char *what, VkResult r) {
    char b[160];
    std::snprintf(b, sizeof b, "%s falhou (VkResult %d)", what, (int)r);
    g_err = b;
    return false;
}
#define VKC(call)                                   \
    do {                                            \
        VkResult r_ = (call);                       \
        if (r_ != VK_SUCCESS) return fail(#call, r_); \
    } while (0)

uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g_memprops.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (g_memprops.memoryTypes[i].propertyFlags & want) == want)
            return i;
    return UINT32_MAX;
}

struct Buffer {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
};

bool make_buffer(Buffer &b, VkDeviceSize size, VkBufferUsageFlags usage, const void *data) {
    b.size = size ? size : 16;
    VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = b.size;
    ci.usage = usage;
    VKC(vkCreateBuffer(g_dev, &ci, nullptr, &b.buf));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(g_dev, b.buf, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VKC(vkAllocateMemory(g_dev, &ai, nullptr, &b.mem));
    VKC(vkBindBufferMemory(g_dev, b.buf, b.mem, 0));
    void *p;
    VKC(vkMapMemory(g_dev, b.mem, 0, b.size, 0, &p));
    if (data && size)
        std::memcpy(p, data, size);
    else
        std::memset(p, 0, b.size);
    vkUnmapMemory(g_dev, b.mem);
    return true;
}

void destroy(Buffer &b) {
    if (b.buf) vkDestroyBuffer(g_dev, b.buf, nullptr);
    if (b.mem) vkFreeMemory(g_dev, b.mem, nullptr);
    b = {};
}

struct Image {
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkImageView att_view = VK_NULL_HANDLE; // profundidade: vista de anexo (profundidade + stencil)
    VkImageView cube_view = VK_NULL_HANDLE; // textura cúbica: vista CUBE (view é a face 0 em 2D)
    uint32_t w = 0, h = 0, mips = 1, layers = 1;
    VkFormat fmt = kColor;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    // memória num bloco compartilhado (texturas): bloco, posição e tamanho; ~0u = alocação própria em mem
    uint32_t bloco = ~0u;
    VkDeviceSize bloco_off = 0, bloco_tam = 0;
};

// Texturas comuns (só amostradas, até 8 MB) em blocos de 32 MB reservados uma vez: no Android cada vkAllocateMemory
// passa pelo kernel, que zera as páginas, e cada textura nova parava o jogo 10-24 ms na Mali-G52 (log "travada:
// texturas novas 1 (N ms)"). Alvos de render, profundidade e imagens de armazenamento continuam com alocação própria.
namespace texmem {
constexpr VkDeviceSize kBloco = 32ull << 20, kMaior = 8ull << 20;
struct Bloco {
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint32_t tipo = 0;
    std::map<VkDeviceSize, VkDeviceSize> livre; // posição -> tamanho (trechos livres, sem vizinhos colados)
};
std::vector<Bloco> g_blocos;
std::mutex g_m;
// primeiro trecho que cabe (com o alinhamento); cria um bloco novo se nenhum couber
bool pega(uint32_t tipo, VkDeviceSize tam, VkDeviceSize alin, uint32_t &bloco, VkDeviceSize &off) {
    std::lock_guard<std::mutex> lk(g_m);
    for (int vez = 0; vez < 2; vez++) {
        for (uint32_t b = 0; b < g_blocos.size(); b++) {
            Bloco &B = g_blocos[b];
            if (B.tipo != tipo) continue;
            for (auto it = B.livre.begin(); it != B.livre.end(); ++it) {
                const VkDeviceSize ini = it->first, fim = it->first + it->second;
                const VkDeviceSize a = (ini + alin - 1) / alin * alin;
                if (a + tam > fim) continue;
                B.livre.erase(it);
                if (a > ini) B.livre[ini] = a - ini;
                if (a + tam < fim) B.livre[a + tam] = fim - (a + tam);
                bloco = b, off = a;
                return true;
            }
        }
        if (vez) break;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = kBloco;
        ai.memoryTypeIndex = tipo;
        Bloco B;
        B.tipo = tipo;
        if (vkAllocateMemory(g_dev, &ai, nullptr, &B.mem) != VK_SUCCESS) return false;
        B.livre[0] = kBloco;
        g_blocos.push_back(std::move(B));
        vt::logf("vitart: memória de texturas: bloco %zu de %llu MB", g_blocos.size(), (unsigned long long)(kBloco >> 20));
    }
    return false;
}
void devolve(uint32_t bloco, VkDeviceSize off, VkDeviceSize tam) {
    std::lock_guard<std::mutex> lk(g_m);
    if (bloco >= g_blocos.size()) return;
    auto &L = g_blocos[bloco].livre;
    auto it = L.emplace(off, tam).first;
    if (auto nx = std::next(it); nx != L.end() && it->first + it->second == nx->first) it->second += nx->second, L.erase(nx);
    if (it != L.begin()) {
        auto pv = std::prev(it);
        if (pv->first + pv->second == it->first) pv->second += it->second, L.erase(it);
    }
}
} // namespace texmem

void destroy(Image &im);
// Faltou memória de vídeo numa imagem: o próximo frame_begin solta as texturas paradas há mais de 3 quadros, não 128.
bool g_oom = false;
bool make_image_raw(Image &im, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage, uint32_t mips, uint32_t layers);
// Uma falha no meio (vkAllocateMemory sem memória) deixava a imagem criada sem memória ligada: im.img valia e a textura
// reaproveitada (Texture::slot) era reenviada por cima dela a cada quadro. Agora a imagem pela metade é desfeita e a
// próxima tentativa cria do zero.
bool make_image(Image &im, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage, uint32_t mips = 1,
                uint32_t layers = 1) {
    if (make_image_raw(im, w, h, fmt, usage, mips, layers)) return true;
    const std::string err = g_err;
    destroy(im);
    g_err = err;
    g_oom = true;
    static int avisos = 0;
    if (avisos++ < 8) vt::logf("vitart: imagem %ux%u não criada (%s): texturas paradas saem da memória", w, h, err.c_str());
    return false;
}
bool make_image_raw(Image &im, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage, uint32_t mips, uint32_t layers) {
    Timer tm(g_stats.alloc_ns);
    im = {};
    im.w = w, im.h = h, im.fmt = fmt, im.mips = mips, im.layers = layers;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    // cúbica só quadrada (a validação recusa CUBE_COMPATIBLE com 129x9: 6 camadas sem ser cubo)
    const bool cubo = layers == 6 && w == h;
    if (cubo) ci.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = fmt;
    ci.extent = {w, h, 1};
    ci.mipLevels = mips;
    ci.arrayLayers = layers;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    VKC(vkCreateImage(g_dev, &ci, nullptr, &im.img));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(g_dev, im.img, &req);
    const uint32_t tipo = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    const bool textura = !(usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                    VK_IMAGE_USAGE_STORAGE_BIT)) && req.size <= texmem::kMaior;
    uint32_t bloco = 0;
    VkDeviceSize off = 0;
    if (textura && texmem::pega(tipo, req.size, std::max<VkDeviceSize>(req.alignment, 256), bloco, off)) {
        VKC(vkBindImageMemory(g_dev, im.img, texmem::g_blocos[bloco].mem, off));
        im.bloco = bloco, im.bloco_off = off, im.bloco_tam = req.size;
    } else {
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = tipo;
        VKC(vkAllocateMemory(g_dev, &ai, nullptr, &im.mem));
        VKC(vkBindImageMemory(g_dev, im.img, im.mem, 0));
    }
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = im.img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange = {(VkImageAspectFlags)(fmt == kDepth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, mips, 0, 1};
    VKC(vkCreateImageView(g_dev, &vi, nullptr, &im.view));
    if (cubo) {
        VkImageViewCreateInfo cv = vi;
        cv.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
        cv.subresourceRange.layerCount = 6;
        VKC(vkCreateImageView(g_dev, &cv, nullptr, &im.cube_view));
    }
    if (fmt == kDepth) {
        vi.subresourceRange.aspectMask = kDepthAspects;
        VKC(vkCreateImageView(g_dev, &vi, nullptr, &im.att_view));
    }
    return true;
}

void destroy(Image &im) {
    if (im.view) vkDestroyImageView(g_dev, im.view, nullptr);
    if (im.att_view) vkDestroyImageView(g_dev, im.att_view, nullptr);
    if (im.cube_view) vkDestroyImageView(g_dev, im.cube_view, nullptr);
    if (im.img) vkDestroyImage(g_dev, im.img, nullptr);
    if (im.mem) vkFreeMemory(g_dev, im.mem, nullptr);
    if (im.bloco != ~0u) texmem::devolve(im.bloco, im.bloco_off, im.bloco_tam);
    im = {};
}

// estágio e acesso de quem usa a imagem num layout (os poucos que o renderizador usa); o resto fica no conservador
static void layout_use(VkImageLayout l, VkPipelineStageFlags &st, VkAccessFlags &ac) {
    switch (l) {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        st = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        ac = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        return;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        st = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        ac = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        return;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL: // profundidade do alvo lida pelo pós
        st = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        ac = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        return;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        st = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        ac = VK_ACCESS_SHADER_READ_BIT;
        return;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        st = VK_PIPELINE_STAGE_TRANSFER_BIT;
        ac = VK_ACCESS_TRANSFER_READ_BIT;
        return;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        st = VK_PIPELINE_STAGE_TRANSFER_BIT;
        ac = VK_ACCESS_TRANSFER_WRITE_BIT;
        return;
    default: // UNDEFINED, GENERAL (compute do pós), PRESENT_SRC (espera o semáforo da swapchain)
        st = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        ac = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    }
}

void barrier(Image &im, VkImageLayout to) {
    if (im.layout == to) return;
    g_stats.barriers++;
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    static const bool total = getenv("VITART_VK_BARREIRA_TOTAL") && *getenv("VITART_VK_BARREIRA_TOTAL") == '1';
    VkPipelineStageFlags src_st = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, dst_st = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    if (!total) {
        layout_use(im.layout, src_st, b.srcAccessMask);
        layout_use(to, dst_st, b.dstAccessMask);
        // UNDEFINED (a imagem da swapchain a cada quadro): a origem continua ALL_COMMANDS para a transição esperar o
        // semáforo de aquisição (que libera no estágio de transferência); só não há escrita a tornar visível
        if (im.layout == VK_IMAGE_LAYOUT_UNDEFINED) b.srcAccessMask = 0;
        // só leitura antes: nada a tornar visível, basta a ordem
        if (im.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || im.layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
            im.layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL)
            b.srcAccessMask = 0;
    }
    b.oldLayout = im.layout;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im.img;
    b.subresourceRange = {(VkImageAspectFlags)(im.fmt == kDepth ? kDepthAspects : VK_IMAGE_ASPECT_COLOR_BIT), 0, im.mips, 0, im.layers};
    vkCmdPipelineBarrier(g_cur, src_st, dst_st, 0, 0, nullptr, 0, nullptr, 1, &b);
    im.layout = to;
}

// Dois quadros em voo: cada vaga tem command buffer, fence, pool de descritores, metade do anel de
// upload e um par de timestamps. A CPU grava uma vaga enquanto a GPU executa a outra.
constexpr uint32_t kSlots = 2;
VkCommandBuffer g_cmds[kSlots] = {};
// Envios de textura do quadro num comando à parte, executado antes do quadro na mesma submissão:
// evita fechar e reabrir a passada de render no meio em GPUs tile-based (Mali, Adreno).
// VITART_VK_UPLOAD_INLINE=1 volta ao envio dentro do quadro.
VkCommandBuffer g_upcmds[kSlots] = {};
bool g_up_open = false;
VkFence g_fences[kSlots] = {};
VkDescriptorPool g_dpools[kSlots] = {};
bool g_pend[kSlots] = {}, g_tsopen[kSlots] = {};
// consultas de tempo por vaga: [0] começo, [1] fim, [2..3] o pós; as duas depois de kQ * kSlots são da apresentação
constexpr uint32_t kQ = 4;
bool g_postmark[kSlots] = {}, g_pres_ts = false;
// VITART_POST_TEMPOS=1 (medição): tempo de GPU de cada passe do pós, num pool à parte (até 12 marcas por vaga)
constexpr uint32_t kPT = 12;
extern uint32_t g_fi;
VkQueryPool g_pt_pool = VK_NULL_HANDLE;
uint32_t g_pt_n[kSlots] = {};
uint8_t g_pt_seq[kSlots][kPT] = {};
uint64_t g_pt_ns[8] = {}, g_pt_vezes = 0;
const char *const kPtNome[8] = {"prep", "desfoque", "foco", "raios", "final", "cópias e barreiras", "?", "?"};
void pt_marca(int rotulo) {
    if (!g_pt_pool || g_pt_n[g_fi] >= kPT) return;
    const uint32_t k = g_pt_n[g_fi]++;
    g_pt_seq[g_fi][k] = (uint8_t)rotulo;
    vkCmdWriteTimestamp(g_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_pt_pool, kPT * g_fi + k);
}
void pt_ler(uint32_t i) {
    const uint32_t n = g_pt_n[i];
    g_pt_n[i] = 0;
    if (n < 2) return;
    uint64_t ts[kPT] = {};
    if (vkGetQueryPoolResults(g_dev, g_pt_pool, kPT * i, n, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
    for (uint32_t k = 1; k < n; k++)
        if (ts[k] >= ts[k - 1]) g_pt_ns[g_pt_seq[i][k] & 7] += (uint64_t)((ts[k] - ts[k - 1]) * g_ts_period);
    if (++g_pt_vezes % 600 == 0) {
        std::string s;
        for (int r = 0; r < 6; r++) {
            char b[64];
            std::snprintf(b, sizeof b, "%s%s %.2f ms", r ? ", " : "", kPtNome[r], g_pt_ns[r] / 600e6);
            s += b;
            g_pt_ns[r] = 0;
        }
        vt::logf("vitart: pós por passe (média de 600): %s", s.c_str());
    }
}
uint32_t g_fi = 0; // vaga atual
// Descritores: uniforms (sets 0 e 2) num conjunto por vaga com STORAGE_BUFFER_DYNAMIC (cada desenho só
// passa os deslocamentos); texturas (set 1) num cache por combinação de imagens e samplers, num pool
// persistente que é esvaziado quando enche ou quando imagens são destruídas.
constexpr VkDeviceSize kUBWindow = 1u << 20; // janela de cada descritor dinâmico (uniforms + depuração)
VkDescriptorSet g_ubsets[kSlots][2] = {};
VkDescriptorSet g_pbrsets[kSlots] = {}; // set 4 (parâmetros do PBR por desenho, deslocamento dinâmico)
VkDescriptorPool g_tex_pool = VK_NULL_HANDLE;
constexpr uint32_t kTexSets = 4096;
std::unordered_map<uint64_t, VkDescriptorSet> g_tex_sets;
bool g_tex_sets_stale = false;
uint64_t g_last_tex_key = 0;
VkDescriptorSet g_last_tex_set = VK_NULL_HANDLE;

bool begin_cmd() {
    VKC(vkResetCommandBuffer(g_cmd, 0));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VKC(vkBeginCommandBuffer(g_cmd, &bi));
    if (g_qpool) {
        vkCmdResetQueryPool(g_cmd, g_qpool, kQ * g_fi, kQ);
        if (g_pt_pool) vkCmdResetQueryPool(g_cmd, g_pt_pool, kPT * g_fi, kPT), g_pt_n[g_fi] = 0;
        vkCmdWriteTimestamp(g_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_qpool, kQ * g_fi);
        g_postmark[g_fi] = false;
    }
    return true;
}

bool submit_wait() {
    VKC(vkEndCommandBuffer(g_cmd));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &g_cmd;
    VKC(vkResetFences(g_dev, 1, &g_fence));
    VKC(vkQueueSubmit(g_queue, 1, &si, g_fence));
    VKC(vkWaitForFences(g_dev, 1, &g_fence, VK_TRUE, UINT64_MAX));
    return true;
}

struct Target {
    Image color, depth;
    uint32_t gw = 0, gh = 0; // tamanho no guest (o do host sai de host_w e da escala)
    VkFramebuffer fb = VK_NULL_HANDLE;
    uint64_t cver = 1, dver = 1; // sobem a cada escrita na cor / na profundidade
    uint64_t cena = 0;           // sobe a cada sceGxmBeginScene neste alvo (leitura do próprio alvo, ver Snap)
    bool le_a_si = false;        // algum desenho já leu este alvo enquanto desenhava nele: copiar no começo da cena
    // sceGxmBeginScene limpa a profundidade: fica pendente e vira o CLEAR da próxima passada deste alvo (na GPU por
    // blocos limpar no começo da passada é de graça); quem ler a profundidade antes faz a limpeza na hora
    bool clear_pending = false;
    uint8_t clear_stencil = 0;
};
std::map<uint32_t, Target> g_targets;

// ------------------------------------------------------------- quadro em gravação
bool g_recording = false;
Target *g_open = nullptr; // alvo com render pass aberto
Buffer g_ring;
uint8_t *g_ring_ptr = nullptr;
VkDeviceSize g_ring_off = 0, g_ring_base = 0, g_ssbo_align = 256;
uint32_t g_reuso_gen = 1; // sobe a cada frame_begin: as entradas antigas ficam inválidas sem limpar
constexpr VkDeviceSize kRingSize = 256ull << 20, kRingHalf = kRingSize / kSlots;
VkDescriptorPool g_dpool = VK_NULL_HANDLE;
uint32_t g_draws_in_frame = 0;
constexpr uint32_t kMaxDrawsPerFrame = 2048;
std::vector<Image> g_transient;
std::unordered_map<uint64_t, Image> g_textures;
std::unordered_map<uint64_t, uint64_t> g_tex_used; // textura -> último quadro de gravação que a usou
// Texturas que trocam de conteúdo no mesmo endereço (Texture::slot, o vídeo): uma imagem por endereço, reenviada por
// cima, em vez de uma imagem nova a cada quadro (que só saía 128 quadros depois). Mesmo esquema do porte do GoW.
struct DynTex {
    Image im;
    uint64_t key = 0, usada = 0;
};
std::unordered_map<uint64_t, DynTex> g_dyn;
uint64_t g_frame_no = 0;                            // quadros de gravação (frame_begin) desde o início
std::vector<float> g_debug_vs; // cópias de alvos lidas como textura: vivem até o fim do quadro

// VITART_PASS_DIAG=1 (medição): a cada 600 quadros, as passadas de um quadro (alvo, tamanho, limpeza) e quem fechou
// cada uma (linha deste arquivo)
bool g_pass_limpa = false;
void end_pass_(int linha) {
    if (!g_open) return;
    vkCmdEndRenderPass(g_cmd);
    static const bool pdiag = getenv("VITART_PASS_DIAG") != nullptr;
    if (pdiag) {
        static std::string txt;
        static uint64_t quadro = 0;
        if (quadro != g_frame_no) {
            if (!txt.empty() && g_frame_no % 600 == 1) vt::logf("vitart: passadas do quadro %llu:%s", (unsigned long long)quadro, txt.c_str());
            txt.clear(), quadro = g_frame_no;
        }
        uint32_t addr = 0;
        for (auto &[a, tt] : g_targets)
            if (&tt == g_open) addr = a;
        char b[112];
        std::snprintf(b, sizeof b, " [%08x %ux%u%s fechou:%d d%u]", addr, g_open->color.w, g_open->color.h,
                      g_pass_limpa ? " limpa" : "", linha, g_draws_in_frame);
        txt += b;
    }
    (void)linha;
    g_open = nullptr;
    g_last_pipe = VK_NULL_HANDLE;
    g_last_vp_ok = false;
}
#define end_pass() end_pass_(__LINE__)

bool slot_wait(uint32_t i) {
    if (!g_pend[i]) return true;
    {
        Timer tm(g_stats.wait_ns);
        VKC(vkWaitForFences(g_dev, 1, &g_fences[i], VK_TRUE, UINT64_MAX));
    }
    if (g_tsopen[i]) {
        uint64_t ts[2] = {};
        if (vkGetQueryPoolResults(g_dev, g_qpool, kQ * i, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
            ts[1] > ts[0])
            g_stats.gpu_ns += (uint64_t)((ts[1] - ts[0]) * g_ts_period);
        if (g_postmark[i] &&
            vkGetQueryPoolResults(g_dev, g_qpool, kQ * i + 2, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
            ts[1] > ts[0])
            g_stats.post_gpu_ns += (uint64_t)((ts[1] - ts[0]) * g_ts_period);
        g_postmark[i] = false;
        if (g_pt_pool) pt_ler(i);
        g_tsopen[i] = false;
    }
    g_pend[i] = false;
    return true;
}

void select_slot(uint32_t i) {
    g_fi = i;
    g_cmd = g_cur = g_cmds[i];
    g_fence = g_fences[i];
    g_dpool = g_dpools[i];
    g_ring_base = (VkDeviceSize)i * kRingHalf;
}

// Espera as duas vagas (leitura de alvo, depuração, encerramento).
// Texturas grandes (HD) não passam pelo anel: cada uma tem o seu buffer de envio, solto quando a GPU termina o quadro
// que o usou (a mesma vaga volta). Antes o desenho exigia tudo dentro de meio anel (128 MB) e um HD de 8192 em 4x falhava
// em todo quadro ("upload maior que o anel").
constexpr VkDeviceSize kTexturaGrande = 8ull << 20;
std::vector<Buffer> g_staging[kSlots];
bool frame_wait() {
    for (uint32_t i = 0; i < kSlots; i++)
        if (!slot_wait(i)) return false;
    for (auto &v : g_staging)
        for (Buffer &b : v) destroy(b);
    for (auto &v : g_staging) v.clear();
    for (auto &im : g_transient) destroy(im);
    g_transient.clear();
    return true;
}

bool frame_begin() {
    if (g_recording) return true;
    // Próxima vaga: só espera o quadro que a usou por último (o de dois quadros atrás).
    const uint32_t next = (g_fi + 1) % kSlots;
    if (!slot_wait(next)) return false;
    for (Buffer &b : g_staging[next]) destroy(b); // a GPU já usou (o quadro daquela vaga terminou)
    g_staging[next].clear();
    select_slot(next);
    // A GPU terminou tudo: texturas sem uso há muitos quadros saem (o vídeo gera uma por quadro).
    // Depois de faltar memória (g_oom), saem já as paradas há mais de 3 quadros (a outra vaga em voo só usa as do quadro
    // anterior).
    const bool aperto = g_oom;
    g_oom = false;
    const uint64_t limite = aperto ? 3 : 128;
    if (aperto) {
        static int avisos = 0;
        if (avisos++ < 8) vt::logf("vitart: memória de vídeo cheia: soltando texturas sem uso há mais de 3 quadros (%zu)", g_textures.size());
    }
    if (++g_frame_no % 64 == 0 || aperto)
        for (auto it = g_textures.begin(); it != g_textures.end();) {
            auto u = g_tex_used.find(it->first);
            if (u == g_tex_used.end() || g_frame_no - u->second > limite) {
                g_tex_sets_stale = true;
                destroy(it->second);
                g_tex_used.erase(it->first);
                it = g_textures.erase(it);
            } else {
                ++it;
            }
        }
    if (g_frame_no % 64 == 0 || aperto)
        for (auto it = g_dyn.begin(); it != g_dyn.end();) {
            if (g_frame_no - it->second.usada > limite) {
                g_tex_sets_stale = true;
                destroy(it->second.im);
                it = g_dyn.erase(it);
            } else {
                ++it;
            }
        }
    g_ring_off = 0;
    g_reuso_gen++; // anel zerado: nada copiado antes vale mais
    g_draws_in_frame = 0;
    VKC(vkResetDescriptorPool(g_dev, g_dpool, 0));
    {
        // Conjuntos de uniforms da vaga: o anel inteiro, deslocamento dinâmico por desenho.
        VkDescriptorSetLayout ls[3] = {g_dsl[0], g_dsl[2], g_dsl[4]};
        VkDescriptorSet got[3];
        VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dai.descriptorPool = g_dpool;
        dai.descriptorSetCount = 3;
        dai.pSetLayouts = ls;
        VKC(vkAllocateDescriptorSets(g_dev, &dai, got));
        g_ubsets[g_fi][0] = got[0], g_ubsets[g_fi][1] = got[1], g_pbrsets[g_fi] = got[2];
        VkDescriptorBufferInfo bi{g_ring.buf, 0, kUBWindow};
        VkWriteDescriptorSet w[5]{};
        for (int i = 0; i < 5; i++) {
            w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w[i].dstSet = i < 4 ? g_ubsets[g_fi][i / 2] : g_pbrsets[g_fi];
            w[i].dstBinding = i < 4 ? i & 1 : 0;
            w[i].descriptorCount = 1;
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
            w[i].pBufferInfo = &bi;
        }
        vkUpdateDescriptorSets(g_dev, 5, w, 0, nullptr);
    }
    // Cache de conjuntos de textura: esvaziado com a outra vaga parada (ela pode usar um deles).
    if (g_tex_sets_stale || g_tex_sets.size() >= kTexSets) {
        for (uint32_t i = 0; i < kSlots; i++)
            if (!slot_wait(i)) return false;
        VKC(vkResetDescriptorPool(g_dev, g_tex_pool, 0));
        g_tex_sets.clear();
        g_last_tex_set = VK_NULL_HANDLE;
        g_last_tex_key = 0;
        g_tex_sets_stale = false;
    }
    if (!begin_cmd()) return false;
    g_recording = true;
    return true;
}

bool frame_flush(bool wait) {
    if (g_recording) {
        end_pass();
        if (g_qpool) vkCmdWriteTimestamp(g_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_qpool, kQ * g_fi + 1);
        g_tsopen[g_fi] = g_qpool != VK_NULL_HANDLE;
        VKC(vkEndCommandBuffer(g_cmd));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        VkCommandBuffer cbs[2] = {g_upcmds[g_fi], g_cmd};
        if (g_up_open) {
            VKC(vkEndCommandBuffer(g_upcmds[g_fi]));
            g_up_open = false;
            si.commandBufferCount = 2;
            si.pCommandBuffers = cbs;
        } else {
            si.commandBufferCount = 1;
            si.pCommandBuffers = &g_cmd;
        }
        VKC(vkResetFences(g_dev, 1, &g_fence));
        VKC(vkQueueSubmit(g_queue, 1, &si, g_fence));
        g_stats.submits++;
        g_pend[g_fi] = true;
        g_recording = false;
    }
    return !wait || frame_wait();
}

// Garante espaço no anel e no pool para um desenho; se faltar, fecha o quadro e começa outro.
bool frame_reserve(VkDeviceSize bytes) {
    if (bytes > kRingHalf) {
        g_err = "upload maior que o anel";
        return false;
    }
    if (!frame_begin()) return false;
    if (g_ring_off + bytes <= kRingHalf && g_draws_in_frame < kMaxDrawsPerFrame) return true;
    return frame_flush(false) && frame_begin();
}

VkDeviceSize ring_put(const void *data, VkDeviceSize n, VkDeviceSize align) {
    Timer tm(g_stats.ring_ns);
    g_ring_off = (g_ring_off + align - 1) & ~(align - 1);
    const VkDeviceSize at = g_ring_base + g_ring_off, len = n ? n : 16;
    if (data && n)
        std::memcpy(g_ring_ptr + at, data, n);
    else
        std::memset(g_ring_ptr + at, 0, len);
    g_ring_off += len;
    g_stats.ring_bytes += len;
    return at;
}

// Cópia única por gravação: a mesma faixa da memória do jogo (vértices e índices) pedida de novo antes do
// anel zerar volta o deslocamento já copiado. Seguro porque o GXM lê esses dados mais tarde, na GPU: o jogo não
// pode reescrevê-los enquanto o quadro está em voo. Só ponteiros do guest (buffers temporários do runtime, como o
// texto estreitado, reusam endereços com outro conteúdo). Uniforms NÃO: o anel deles no HLE dá a volta dentro do
// quadro e o jogo escreve no buffer atual entre desenhos. VITART_VK_SEM_REUSO=1 desliga (comparação).
struct Reuso {
    const void *p;
    VkDeviceSize n, at;
    uint32_t gen;
};
constexpr uint32_t kReuso = 4096; // potência de 2
Reuso g_reuso[kReuso];
VkDeviceSize ring_put_guest(const void *data, VkDeviceSize n, VkDeviceSize align) {
    static const bool off = getenv("VITART_VK_SEM_REUSO") != nullptr;
    const uint8_t *b = static_cast<const uint8_t *>(data);
    if (off || !b || n < 64 || !::vt::g_guest || b < ::vt::g_guest || b >= ::vt::g_guest + (1ull << 32))
        return ring_put(data, n, align);
    const uint64_t k = (uint64_t)(uintptr_t)b ^ (n * 0x9E3779B97F4A7C15ull);
    uint32_t h = (uint32_t)((k * 0xFF51AFD7ED558CCDull) >> 40) & (kReuso - 1);
    for (uint32_t i = 0; i < 4; i++) {
        const Reuso &e = g_reuso[(h + i) & (kReuso - 1)];
        if (e.gen == g_reuso_gen && e.p == data && e.n == n && (e.at & (align - 1)) == 0) {
            g_stats.reused_bytes += n;
            return e.at;
        }
    }
    const VkDeviceSize at = ring_put(data, n, align);
    uint32_t slot = h;
    for (uint32_t i = 0; i < 4; i++)
        if (g_reuso[(h + i) & (kReuso - 1)].gen != g_reuso_gen) {
            slot = (h + i) & (kReuso - 1);
            break;
        }
    g_reuso[slot] = {data, n, at, g_reuso_gen};
    return at;
}

// Reuso de uniform buffers por conteúdo dentro do mesmo quadro (inspirado no Vita3K):
// evita re-copiar 8KB-32KB+ idênticos centenas de vezes no anel durante o combate.
// NUNCA lê de g_ring_ptr (memória write-combined/não-cacheada da GPU, 10-50x mais lenta no ARM64):
// usa hash duplo de 128 bits sobre a RAM normal da CPU (data).
struct ReusoUB {
    uint64_t h1, h2;
    VkDeviceSize n, at;
    uint32_t gen;
};
constexpr uint32_t kReusoUB = 1024; // potência de 2
ReusoUB g_reuso_ub[kReusoUB];
VkDeviceSize ring_put_ub(const void *data, VkDeviceSize n, VkDeviceSize align) {
    if (!data || n == 0 || n > (512u << 10))
        return ring_put(data, n, align);
    // Atalho: mesmo ponteiro e tamanho já no cache deste quadro (sem nem calcular hash).
    {
        const uint32_t hp = (uint32_t)(((uintptr_t)data >> 4) * 2654435761u) & (kReuso - 1);
        for (uint32_t i = 0; i < 4; i++) {
            const Reuso &e = g_reuso[(hp + i) & (kReuso - 1)];
            if (e.gen == g_reuso_gen && e.ptr == data && e.n == n && (e.at & (align - 1)) == 0) {
                g_stats.reused_bytes += n;
                return e.at;
            }
        }
    }
    const uint8_t *b = static_cast<const uint8_t *>(data);
    // Hash duplo de 128 bits (blocos de 8 bytes em RAM cacheada da CPU; zero leitura do anel GPU).
    uint64_t h1 = 0x9e3779b97f4a7c15ull ^ n;
    uint64_t h2 = 0xcbf29ce484222325ull ^ (n * 0x100000001b3ull);
    VkDeviceSize i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        std::memcpy(&w, b + i, 8);
        h1 ^= w;
        h1 *= 0xbf58476d1ce4e5b9ull;
        h1 ^= h1 >> 31;
        h2 = (h2 ^ w) * 0x100000001b3ull;
        h2 ^= (h2 >> 29);
    }
    if (i < n) {
        uint64_t tail = 0;
        std::memcpy(&tail, b + i, (size_t)(n - i));
        h1 = (h1 ^ tail) * 0x94d049bb133111ebull;
        h2 = (h2 ^ tail) * 0x100000001b3ull;
    }
    h1 ^= h1 >> 32;
    h2 ^= h2 >> 30;
    const uint32_t base = (uint32_t)((h1 ^ h2) & (kReusoUB - 1));
    for (uint32_t k = 0; k < 4; k++) {
        const ReusoUB &e = g_reuso_ub[(base + k) & (kReusoUB - 1)];
        if (e.gen == g_reuso_gen && e.h1 == h1 && e.h2 == h2 && e.n == n && (e.at & (align - 1)) == 0) {
            g_stats.reused_bytes += n;
            return e.at;
        }
    }
    const VkDeviceSize at = ring_put(data, n, align);
    uint32_t slot = base;
    for (uint32_t k = 0; k < 4; k++) {
        if (g_reuso_ub[(base + k) & (kReusoUB - 1)].gen != g_reuso_gen) {
            slot = (base + k) & (kReusoUB - 1);
            break;
        }
    }
    g_reuso_ub[slot] = {h1, h2, n, at, g_reuso_gen};
    return at;
}

bool get_target(uint32_t addr, uint32_t w, uint32_t h, Target *&out) {
    auto it = g_targets.find(addr);
    if (it != g_targets.end()) {
        if (it->second.gw == w && it->second.gh == h) {
            out = &it->second;
            return true;
        }
        frame_flush(true);
        for (uint32_t i = 0; i < kSlots; i++) slot_wait(i);
        VKC(vkResetDescriptorPool(g_dev, g_tex_pool, 0));
        g_tex_sets.clear();
        g_last_tex_set = VK_NULL_HANDLE;
        g_last_tex_key = 0;
        g_tex_sets_stale = false;
        vkDestroyFramebuffer(g_dev, it->second.fb, nullptr);
        destroy(it->second.color), destroy(it->second.depth);
        g_targets.erase(it);
    }
    Target t;
    t.gw = w, t.gh = h;
    w = host_w(w, h, scale_now(), g_widen), h *= scale_now();
    if (!make_image(t.color, w, h, kColor,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))
        return false;
    if (!make_image(t.depth, w, h, kDepth,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                        VK_IMAGE_USAGE_SAMPLED_BIT))
        return false;
    VkImageView views[2] = {t.color.view, t.depth.att_view};
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = g_rp;
    fi.attachmentCount = 2;
    fi.pAttachments = views;
    fi.width = w;
    fi.height = h;
    fi.layers = 1;
    VKC(vkCreateFramebuffer(g_dev, &fi, nullptr, &t.fb));
    // Estado inicial: cor 0 e profundidade 1 (o jogo limpa com desenhos próprios).
    if (!frame_begin()) return false;
    end_pass();
    barrier(t.color, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    barrier(t.depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue cc{};
    VkImageSubresourceRange cr{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(g_cmd, t.color.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cc, 1, &cr);
    VkClearDepthStencilValue dc{1.0f, 0};
    VkImageSubresourceRange dr{kDepthAspects, 0, 1, 0, 1};
    vkCmdClearDepthStencilImage(g_cmd, t.depth.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dc, 1, &dr);
    barrier(t.color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    barrier(t.depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    out = &(g_targets[addr] = t);
    return true;
}

uint64_t fnv(const void *p, size_t n, uint64_t h = 1469598103934665603ull) {
    const uint8_t *b = static_cast<const uint8_t *>(p);
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

std::map<uint32_t, uint32_t> g_depth_owner; // superfície de profundidade -> alvo de cor que a usa
// Cópia amostrável de um alvo (cor ou profundidade), refeita só quando o alvo mudou desde a última cópia:
// o passe de névoa é lido por quase todos os desenhos da cena sem mudar entre eles. Chave: alvo e o que se lê
// (0 cor, 1 profundidade, 2 a cor do próprio alvo em que se desenha: efeitos como o da água distorcem a cena;
// no Vita a textura lê a memória, o que a cena anterior gravou, então a cópia vale até a próxima cena).
struct Snap {
    Image im;
    uint64_t ver = 0;
};
std::map<std::pair<uint32_t, int>, Snap> g_snaps;
Image g_white;
// Versão da cópia do próprio alvo: a cena. No Vita (por ladrilhos) o que a cena desenha só chega à memória no fim
// dela; a textura que aponta para o alvo vê o que havia quando a cena começou. Copiar no primeiro desenho que lê
// pegava também o que a cena já tinha pintado: o efeito de debaixo d'água, o do Amuleto das Moiras e o do submundo
// do GoW2 limpam o alvo com uma cor e depois distorcem a cena por cima -> tela toda azul ou preta.
uint64_t ver_proprio(const Target &t) { return 1ull << 63 | t.cena; }
// Copia src para a cópia sn (cria na primeira vez). Fora de render pass.
static uint32_t find_target_owner(uint32_t addr) {
    if (g_targets.count(addr)) return addr;
    auto it = g_targets.upper_bound(addr);
    if (it != g_targets.begin()) {
        --it;
        const Target &tg = it->second;
        const uint64_t bytes = (uint64_t)tg.gw * tg.gh * 4ull;
        if (addr >= it->first && (uint64_t)addr < (uint64_t)it->first + bytes && ((addr - it->first) & 3u) == 0)
            return it->first;
    }
    return 0;
}

static bool copiar_snap_rect(Snap &sn, Image &src, uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh, uint64_t ver) {
    if (!sw || !sh || sx >= src.w || sy >= src.h) return false;
    if (sx + sw > src.w) sw = src.w - sx;
    if (sy + sh > src.h) sh = src.h - sy;
    Image &snap = sn.im;
    if (snap.img && (snap.w != sw || snap.h != sh)) destroy(snap);
    if (!snap.img && !make_image(snap, sw, sh, src.fmt, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return false;
    sn.ver = ver;
    end_pass();
    barrier(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    barrier(snap, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy c{};
    c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.srcOffset = {(int32_t)sx, (int32_t)sy, 0};
    c.extent = {sw, sh, 1};
    vkCmdCopyImage(g_cmd, src.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, snap.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    barrier(src, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    barrier(snap, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    g_stats.snapshots++;
    return true;
}

bool copiar_snap(Snap &sn, Image &src, bool depth, uint64_t ver) {
    Image &snap = sn.im;
    if (snap.img && (snap.w != src.w || snap.h != src.h)) destroy(snap);
    if (!snap.img && !make_image(snap, src.w, src.h, src.fmt, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
        return false;
    sn.ver = ver;
    end_pass();
    const VkImageLayout back = depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    barrier(snap, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy c{};
    c.srcSubresource = c.dstSubresource = {(VkImageAspectFlags)(depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 0, 1};
    c.extent = {src.w, src.h, 1};
    vkCmdCopyImage(g_cmd, src.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, snap.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    barrier(src, back);
    barrier(snap, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    g_stats.snapshots++;
    return true;
}
// Mapas neutros do PBR (mapa ausente no desenho): normal reta e ORM com peso 0 (fica a cor original).
Image g_pbr_flat, g_pbr_none;
bool g_qcom_blob = false; // driver da Qualcomm (não o Turnip): ver so0 em draw()
Image g_zero;             // 1x1 (0, 0, 0, 0): o que os bindings além do 0 liam no driver da Qualcomm antes da correção

// Samplers por combinação de filtro e endereçamento do jogo (são poucas).
std::map<uint32_t, VkSampler> g_samplers;
VkSamplerAddressMode addr_mode(uint32_t m) {
    switch (m) {
    case 0: case 4: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case 1: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 5: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; // clamp, mirror clamp e as bordas
    }
}
VkSampler sampler_for(const Texture &t) {
    const bool mipped = t.mip_count != 0 && t.rgba;
    const uint32_t key = (t.mag & 1) | (t.min & 1) << 1 | (t.addr_u & 7) << 2 | (t.addr_v & 7) << 5 |
                         (mipped ? 1u : 0u) << 8 | (t.mip_filter & 1) << 9 | (uint32_t)(t.lod_bias & 63) << 10;
    auto it = g_samplers.find(key);
    if (it != g_samplers.end()) return it->second;
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = (t.mag & 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.minFilter = (t.min & 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.addressModeU = addr_mode(t.addr_u);
    sci.addressModeV = addr_mode(t.addr_v);
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    sci.maxLod = mipped ? VK_LOD_CLAMP_NONE : 0.25f;
    sci.mipmapMode = (t.mip_filter & 1) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.mipLodBias = mipped ? ((float)(t.lod_bias & 63) - 31.f) / 8.f : 0.f;
    if (mipped && g_aniso > 1.f && (t.min & 1)) {
        sci.anisotropyEnable = VK_TRUE;
        sci.maxAnisotropy = g_aniso;
    }
    VkSampler smp = VK_NULL_HANDLE;
    if (vkCreateSampler(g_dev, &sci, nullptr, &smp) != VK_SUCCESS) smp = g_sampler;
    return g_samplers[key] = smp;
}

// Grava o envio no quadro atual (o chamador já reservou os bytes no anel).
// Barreira de um único nível (geração de mipmaps).
void level_barrier(Image &im, uint32_t level, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im.img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, 1};
    vkCmdPipelineBarrier(g_cur, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}

uint32_t mip_levels(uint32_t w, uint32_t h) {
    uint32_t n = 1;
    while ((w | h) >> n) n++;
    return n;
}

// reusar: a imagem já existe com o mesmo tamanho e níveis; o conteúdo novo vai por cima (as barreiras esperam quem
// ainda a lê nos quadros anteriores, que vêm antes na mesma fila)
bool upload_texture(Image &im, uint32_t w, uint32_t h, const uint8_t *rgba, bool mipmapped = false, bool reusar = false) {
    const uint32_t mips = mipmapped ? mip_levels(w, h) : 1;
    if (!(reusar && im.img && im.w == w && im.h == h && im.mips == mips) &&
        !make_image(im, w, h, kColor,
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, mips))
        return false;
    g_stats.uploads++;
    // Linha da cópia em múltiplos de 16 texels (64 bytes) e início alinhado a 64: o driver da Qualcomm (Adreno 6xx)
    // copiava errado as linhas de largura fora disso. A sobra de cada linha não entra na imagem.
    const uint32_t linha = (w + 15) & ~15u;
    const VkDeviceSize bytes = (VkDeviceSize)linha * h * 4;
    VkBuffer origem = g_ring.buf;
    VkDeviceSize at = 0;
    if (bytes > kTexturaGrande) { // fora do anel (ver kTexturaGrande)
        std::vector<uint8_t> alargada;
        const uint8_t *src = rgba;
        if (linha != w) {
            alargada.assign((size_t)bytes, 0);
            for (uint32_t y = 0; y < h; y++) std::memcpy(alargada.data() + (size_t)y * linha * 4, rgba + (size_t)y * w * 4, (size_t)w * 4);
            src = alargada.data();
        }
        Buffer b;
        if (!make_buffer(b, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, src)) return false;
        origem = b.buf;
        g_staging[g_fi].push_back(b);
    } else if (linha == w) {
        at = ring_put(rgba, bytes, 64);
    } else {
        at = ring_put(nullptr, bytes, 64);
        for (uint32_t y = 0; y < h; y++) std::memcpy(g_ring_ptr + at + (size_t)y * linha * 4, rgba + (size_t)y * w * 4, (size_t)w * 4);
    }
    static const bool inline_up = getenv("VITART_VK_UPLOAD_INLINE") != nullptr;
    const bool separado = !inline_up && g_recording && g_cur == g_cmd && g_upcmds[g_fi];
    VkCommandBuffer cb = g_cmd;
    if (separado) {
        if (!g_up_open) {
            VKC(vkResetCommandBuffer(g_upcmds[g_fi], 0));
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            VKC(vkBeginCommandBuffer(g_upcmds[g_fi], &bi));
            g_up_open = true;
        }
        cb = g_cur = g_upcmds[g_fi];
    } else {
        end_pass();
    }
    barrier(im, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy c{};
    c.bufferOffset = at;
    c.bufferRowLength = linha;
    c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.imageExtent = {w, h, 1};
    vkCmdCopyBufferToImage(cb, origem, im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    // Níveis seguintes por redução linear do anterior; ao fim todos ficam TRANSFER_SRC.
    for (uint32_t l = 1; l < mips; l++) {
        level_barrier(im, l - 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkImageBlit bl{};
        bl.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l - 1, 0, 1};
        bl.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
        bl.srcOffsets[1] = {(int32_t)std::max(1u, w >> (l - 1)), (int32_t)std::max(1u, h >> (l - 1)), 1};
        bl.dstOffsets[1] = {(int32_t)std::max(1u, w >> l), (int32_t)std::max(1u, h >> l), 1};
        vkCmdBlitImage(cb, im.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl,
                       VK_FILTER_LINEAR);
    }
    if (mips > 1) {
        level_barrier(im, mips - 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        im.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }
    barrier(im, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (separado) g_cur = g_cmd;
    return true;
}

// Textura cúbica: rgba traz as 6 faces seguidas (+X -X +Y -Y +Z -Z), cada uma w x h; um nível só.
bool upload_cube(Image &im, uint32_t w, uint32_t h, const uint8_t *rgba) {
    if (!make_image(im, w, h, kColor, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 1, 6)) return false;
    g_stats.uploads++;
    const VkDeviceSize face = (VkDeviceSize)w * h * 4;
    const VkDeviceSize at = ring_put(rgba, face * 6, 16);
    end_pass();
    barrier(im, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy c[6]{};
    for (uint32_t k = 0; k < 6; k++) {
        c[k].bufferOffset = at + face * k;
        c[k].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, k, 1};
        c[k].imageExtent = {w, h, 1};
    }
    vkCmdCopyBufferToImage(g_cmd, g_ring.buf, im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 6, c);
    barrier(im, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return true;
}
Image g_white_cube; // para binding de cubo sem textura cúbica

std::unordered_map<uint64_t, VkShaderModule> g_modules;

// O chamador mantém o SPIR-V vivo e no mesmo endereço (cache por programa): o ponteiro basta como
// chave rápida; o hash do conteúdo (caro: KB por desenho) só na primeira vez.
std::unordered_map<const void *, VkShaderModule> g_modules_by_ptr;
VkShaderModule module_by_content(const uint32_t *code, uint32_t size);

VkShaderModule module(const uint32_t *code, uint32_t size) {
    auto pit = g_modules_by_ptr.find(code);
    if (pit != g_modules_by_ptr.end()) return pit->second;
    return g_modules_by_ptr[code] = module_by_content(code, size);
}

std::unordered_map<VkShaderModule, uint64_t> g_mod_hash; // módulo -> hash do SPIR-V (chave dos pipelines)
namespace pre { void grava_shader(uint64_t h, const uint32_t *code, uint32_t size); }
VkShaderModule module_by_content(const uint32_t *code, uint32_t size) {
    const uint64_t h = fnv(code, size);
    auto it = g_modules.find(h);
    if (it != g_modules.end()) return it->second;
    Timer tm(g_stats.pipe_ns);
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = size;
    ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(g_dev, &ci, nullptr, &m) != VK_SUCCESS) m = VK_NULL_HANDLE;
    if (m) g_mod_hash[m] = h, pre::grava_shader(h, code, size);
    return g_modules[h] = m;
}
uint64_t hash_do_modulo(VkShaderModule m) {
    auto it = g_mod_hash.find(m);
    return it != g_mod_hash.end() ? it->second : 0x8000000000000000ull ^ (uint64_t)(uintptr_t)m;
}

VkBlendFactor factor(uint32_t f) {
    static const VkBlendFactor t[12] = {
        VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
        VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
        VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, VK_BLEND_FACTOR_ONE};
    return f < 12 ? t[f] : VK_BLEND_FACTOR_ONE;
}

VkBlendOp blend_op(uint32_t f) {
    switch (f) {
    case 2: return VK_BLEND_OP_SUBTRACT;
    case 3: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case 4: return VK_BLEND_OP_MIN;
    case 5: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
    }
}

// chave: SPIR-V do vértice e do fragmento (hash), layout dos vértices, blend, profundidade, face e stencil
using PipeKey = std::tuple<uint64_t, uint64_t, uint64_t, uint32_t, uint32_t, uint32_t, uint32_t>;
std::map<PipeKey, VkPipeline> g_pipes;

// Função e operações de uma face em 12 bits (máscaras e referência são estado dinâmico).
uint32_t stencil_bits(const Stencil &st) { return (st.func & 7) | (st.fail & 7) << 3 | (st.zfail & 7) << 6 | (st.zpass & 7) << 9; }
bool stencil_used(const Draw &d) {
    auto idle = [](const Stencil &st) { return st.func == 7 && !st.fail && !st.zfail && !st.zpass; };
    return d.stencil && !(idle(d.front) && idle(d.back));
}
VkStencilOpState stencil_state(const Stencil &st) {
    VkStencilOpState o{};
    o.failOp = (VkStencilOp)(st.fail & 7);
    o.depthFailOp = (VkStencilOp)(st.zfail & 7);
    o.passOp = (VkStencilOp)(st.zpass & 7);
    o.compareOp = (VkCompareOp)(st.func & 7);
    return o;
}

VkFormat vertex_format(uint32_t fmt, uint32_t comps) {
    static const VkFormat t[10][4] = {
        {VK_FORMAT_R8_USCALED, VK_FORMAT_R8G8_USCALED, VK_FORMAT_R8G8B8_USCALED, VK_FORMAT_R8G8B8A8_USCALED},
        {VK_FORMAT_R8_SSCALED, VK_FORMAT_R8G8_SSCALED, VK_FORMAT_R8G8B8_SSCALED, VK_FORMAT_R8G8B8A8_SSCALED},
        {VK_FORMAT_R16_USCALED, VK_FORMAT_R16G16_USCALED, VK_FORMAT_R16G16B16_USCALED, VK_FORMAT_R16G16B16A16_USCALED},
        {VK_FORMAT_R16_SSCALED, VK_FORMAT_R16G16_SSCALED, VK_FORMAT_R16G16B16_SSCALED, VK_FORMAT_R16G16B16A16_SSCALED},
        {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8A8_UNORM},
        {VK_FORMAT_R8_SNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8B8_SNORM, VK_FORMAT_R8G8B8A8_SNORM},
        {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R16G16B16A16_UNORM},
        {VK_FORMAT_R16_SNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16A16_SNORM},
        {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT},
        {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT}};
    if (fmt > 9 || comps < 1 || comps > 4) return VK_FORMAT_UNDEFINED;
    return t[fmt][comps - 1];
}

PipeKey chave_pipeline(const Draw &d, uint64_t vh, uint64_t fh) {
    const uint32_t blend = !d.frag_enable ? 0xFFFFFFFEu : (d.has_blend ? d.blend : 0xFFFFFFFFu);
    const uint32_t depth = d.depth_func | (d.depth_write ? 8u : 0u);
    const uint32_t sten = stencil_used(d) ? (1u << 24 | stencil_bits(d.front) | stencil_bits(d.back) << 12) : 0;
    // Layout dos vértices crus entra na chave (strides, e por atributo location/stream/offset/formato).
    uint64_t layout = (d.raw_attrs.empty() ? d.attr_count : 0x8000000000000000ull) ^ ((uint64_t)(d.topology & 3) << 58);
    for (const VertexStream &st : d.raw_streams) layout = (layout ^ st.stride) * 1099511628211ull;
    for (const VertexAttr &a : d.raw_attrs)
        layout = (layout ^ (a.location | a.stream << 5 | a.offset << 10 | a.fmt << 20 | a.comps << 25)) * 1099511628211ull;
    return std::make_tuple(vh, fh, layout, blend, depth, d.cull | (uint32_t)d.face << 8, sten);
}

// Cria o pipeline do desenho (sem mexer em mapa nem estatística: também roda na thread dos pipelines conhecidos).
VkPipeline criar_pipeline(const Draw &d, VkShaderModule vs, VkShaderModule fs) {
    const uint32_t sten = stencil_used(d) ? 1u : 0u;
    VkPipelineShaderStageCreateInfo st[2]{};
    st[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main"};
    st[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main"};
    std::vector<VkVertexInputBindingDescription> binds;
    std::vector<VkVertexInputAttributeDescription> attrs;
    if (d.raw_attrs.empty()) {
        for (uint32_t k = 0; k < d.attr_count; k++) {
            binds.push_back({k, 16, VK_VERTEX_INPUT_RATE_VERTEX});
            attrs.push_back({k, k, VK_FORMAT_R32G32B32A32_SFLOAT, 0});
        }
    } else {
        for (uint32_t b = 0; b < d.raw_streams.size(); b++) binds.push_back({b, d.raw_streams[b].stride, VK_VERTEX_INPUT_RATE_VERTEX});
        for (const VertexAttr &a : d.raw_attrs) attrs.push_back({a.location, a.stream, vertex_format(a.fmt, a.comps), a.offset});
    }
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = (uint32_t)binds.size();
    vi.pVertexBindingDescriptions = binds.data();
    vi.vertexAttributeDescriptionCount = (uint32_t)attrs.size();
    vi.pVertexAttributeDescriptions = attrs.data();
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = d.topology == 1 ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
                  : d.topology == 2 ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = d.face == 1 ? VK_CULL_MODE_BACK_BIT : d.face == 2 ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE;
    // Frente = horária na tela (com o viewport invertido). Medido nas sombras por volume do GoW (stencil
    // em 128, frente decrementa e verso incrementa na falha de profundidade, escurece onde < 128): com a
    // anti-horária a sombra do Kratos no convés sumia (83 px escurecidos contra 2.710).
    static const bool ccw_front = getenv("VITART_VK_FRONT_CCW") != nullptr; // depuração
    rs.frontFace = ccw_front ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    // VITART_VK_NODEPTH=1 (depuração): sem teste de profundidade, para separar geometria de profundidade.
    static const bool nodepth = getenv("VITART_VK_NODEPTH") != nullptr;
    ds.depthTestEnable = nodepth ? VK_FALSE : VK_TRUE;
    ds.depthWriteEnable = d.depth_write ? VK_TRUE : VK_FALSE;
    ds.depthCompareOp = (VkCompareOp)(d.depth_func & 7);
    if (sten) { // stencil_used(d)
        ds.stencilTestEnable = VK_TRUE;
        ds.front = stencil_state(d.front);
        ds.back = stencil_state(d.back);
    }
    VkPipelineColorBlendAttachmentState ba{};
    // VITART_VK_NOBLEND=1 (depuração): sem blend, para separar triângulo ausente de alfa 0.
    static const bool noblend = getenv("VITART_VK_NOBLEND") != nullptr;
    if (!d.frag_enable) {
        ba.colorWriteMask = 0;
    } else if (d.has_blend && !noblend) {
        const uint32_t b = d.blend;
        const uint32_t mask = b & 0xFF, cfunc = (b >> 8) & 15, afunc = (b >> 12) & 15;
        ba.colorWriteMask = ((mask & 2) ? VK_COLOR_COMPONENT_R_BIT : 0) | ((mask & 4) ? VK_COLOR_COMPONENT_G_BIT : 0) |
                            ((mask & 8) ? VK_COLOR_COMPONENT_B_BIT : 0) | ((mask & 1) ? VK_COLOR_COMPONENT_A_BIT : 0);
        ba.blendEnable = (cfunc || afunc) ? VK_TRUE : VK_FALSE;
        ba.colorBlendOp = blend_op(cfunc);
        ba.alphaBlendOp = blend_op(afunc);
        ba.srcColorBlendFactor = cfunc ? factor((b >> 16) & 15) : VK_BLEND_FACTOR_ONE;
        ba.dstColorBlendFactor = cfunc ? factor((b >> 20) & 15) : VK_BLEND_FACTOR_ZERO;
        ba.srcAlphaBlendFactor = afunc ? factor((b >> 24) & 15) : VK_BLEND_FACTOR_ONE;
        ba.dstAlphaBlendFactor = afunc ? factor((b >> 28) & 15) : VK_BLEND_FACTOR_ZERO;
    } else {
        ba.colorWriteMask = 0xF;
    }
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &ba;
    VkDynamicState dyn[5] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
                             VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 5;
    dy.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pci.stageCount = 2;
    pci.pStages = st;
    pci.pVertexInputState = &vi;
    pci.pInputAssemblyState = &ia;
    pci.pViewportState = &vp;
    pci.pRasterizationState = &rs;
    pci.pMultisampleState = &ms;
    pci.pDepthStencilState = &ds;
    pci.pColorBlendState = &cb;
    pci.pDynamicState = &dy;
    pci.layout = g_layout;
    pci.renderPass = g_rp;
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_dev, g_pcache, 1, &pci, nullptr, &p) != VK_SUCCESS) p = VK_NULL_HANDLE;
    return p;
}

// ---- Pipelines conhecidos. A primeira vez que um pipeline aparece ele custa 40-140 ms na Mali-G52 (log "travada:
// pipelines 1"), no meio da luta. Cada pipeline novo vai para vk_pipelines.bin (e o SPIR-V para vk_shaders.bin); na
// abertura seguinte uma thread cria todos de novo (com o cache do driver), antes de o jogo precisar. O desenho usa o
// pipeline feito por ela exatamente como um feito na hora (a chave é o conteúdo dos shaders e o estado).
namespace pre {
constexpr const char *kShaders = "vk_shaders.bin", *kPipes = "vk_pipelines.bin";
constexpr uint32_t kMagicS = 0x48535456, kMagicP = 0x4C505456; // "VTSH", "VTPL"
struct Rec {
    PipeKey key;
    uint64_t vh = 0, fh = 0;
    Draw d;
};
std::mutex g_m;                                  // g_prontos
std::vector<std::pair<PipeKey, VkPipeline>> g_prontos; // feitos pela thread, à espera do renderizador
std::atomic<bool> g_tem{false}, g_parar{false};
std::set<PipeKey> g_gravados;                    // já no arquivo (só a thread do renderizador mexe depois de comeca)
std::unordered_set<uint64_t> g_shaders_gravados;
std::thread g_th;

void grava_shader(uint64_t h, const uint32_t *code, uint32_t size) {
    if (!g_shaders_gravados.insert(h).second) return;
    if (FILE *f = std::fopen(kShaders, "ab")) {
        std::fwrite(&kMagicS, 4, 1, f), std::fwrite(&h, 8, 1, f), std::fwrite(&size, 4, 1, f), std::fwrite(code, 1, size, f);
        std::fclose(f);
    }
}
void grava_pipeline(const Draw &d, const PipeKey &k) {
    if (!g_gravados.insert(k).second) return;
    std::vector<uint32_t> v = {kMagicP};
    auto u64 = [&](uint64_t x) { v.push_back((uint32_t)x), v.push_back((uint32_t)(x >> 32)); };
    u64(std::get<0>(k)), u64(std::get<1>(k));
    v.push_back(d.topology), v.push_back(d.attr_count), v.push_back((uint32_t)d.raw_streams.size());
    for (const VertexStream &st : d.raw_streams) v.push_back(st.stride);
    v.push_back((uint32_t)d.raw_attrs.size());
    for (const VertexAttr &a : d.raw_attrs) v.insert(v.end(), {a.location, a.stream, a.offset, a.fmt, a.comps});
    v.insert(v.end(), {(uint32_t)d.has_blend, d.blend, d.depth_func, (uint32_t)d.depth_write, d.cull, (uint32_t)d.face, (uint32_t)d.stencil,
                       (uint32_t)d.front.func | d.front.fail << 8 | d.front.zfail << 16 | (uint32_t)d.front.zpass << 24,
                       (uint32_t)d.back.func | d.back.fail << 8 | d.back.zfail << 16 | (uint32_t)d.back.zpass << 24});
    v.insert(v.begin() + 1, (uint32_t)v.size() - 1); // tamanho do resto, em palavras
    if (FILE *f = std::fopen(kPipes, "ab")) {
        std::fwrite(v.data(), 4, v.size(), f);
        std::fclose(f);
    }
}
// o que a thread já fez entra no mapa (um pipeline que o renderizador fez antes dela fica; o dela é destruído)
void recebe() {
    std::vector<std::pair<PipeKey, VkPipeline>> v;
    {
        std::lock_guard<std::mutex> lk(g_m);
        v.swap(g_prontos);
        g_tem = false;
    }
    for (auto &[k, p] : v) {
        if (g_pipes.count(k)) vkDestroyPipeline(g_dev, p, nullptr);
        else g_pipes[k] = p;
    }
    if (!v.empty()) g_pcache_dirty = true;
}
static std::vector<uint8_t> le_arquivo(const char *nome) {
    std::vector<uint8_t> b;
    if (FILE *f = std::fopen(nome, "rb")) {
        std::fseek(f, 0, SEEK_END);
        const long n = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (n > 0) b.resize((size_t)n), b.resize(std::fread(b.data(), 1, b.size(), f));
        std::fclose(f);
    }
    return b;
}
// Lista de pipelines: os registros de shaders (h -> SPIR-V) e de pipelines (estado do desenho) de um par de arquivos.
// semente = a lista que vem no APK (feita em outros aparelhos): um pipeline com formato de vértice que esta GPU não
// tem fica de fora (criá-lo daria erro ou derrubaria o driver).
static void ler_lista(const char *arq_s, const char *arq_p, bool semente, std::unordered_map<uint64_t, std::vector<uint32_t>> &spv,
                      std::vector<Rec> &recs) {
    {
        const std::vector<uint8_t> b = le_arquivo(arq_s);
        size_t i = 0;
        while (i + 16 <= b.size()) {
            uint32_t mg, n;
            uint64_t h;
            std::memcpy(&mg, &b[i], 4), std::memcpy(&h, &b[i + 4], 8), std::memcpy(&n, &b[i + 12], 4);
            if (mg != kMagicS || n % 4 || i + 16 + n > b.size()) break; // gravação cortada: o resto não vale
            if (!spv.count(h)) {
                std::vector<uint32_t> w(n / 4);
                std::memcpy(w.data(), &b[i + 16], n);
                spv[h] = std::move(w);
            }
            if (!semente) g_shaders_gravados.insert(h);
            i += 16 + n;
        }
    }
    const std::vector<uint8_t> b = le_arquivo(arq_p);
    const size_t nw = b.size() / 4;
    std::vector<uint32_t> w(nw);
    if (nw) std::memcpy(w.data(), b.data(), nw * 4);
    size_t i = 0;
    while (i + 2 <= nw && w[i] == kMagicP) {
        const size_t n = w[i + 1], fim = i + 2 + n;
        if (n < 16 || fim > nw) break;
        size_t j = i + 2;
        auto rd = [&]() { return j < fim ? w[j++] : 0u; };
        Rec r;
        r.vh = rd(), r.vh |= (uint64_t)rd() << 32;
        r.fh = rd(), r.fh |= (uint64_t)rd() << 32;
        Draw &d = r.d;
        d.topology = rd(), d.attr_count = rd();
        const uint32_t ns = rd();
        if (ns > 16) break;
        for (uint32_t k = 0; k < ns; k++) d.raw_streams.push_back(VertexStream{nullptr, rd(), 0});
        const uint32_t na = rd();
        if (na > 32) break;
        bool formatos_ok = true;
        for (uint32_t k = 0; k < na; k++) {
            VertexAttr a;
            a.location = rd(), a.stream = rd(), a.offset = rd(), a.fmt = rd(), a.comps = rd();
            if (semente && (a.fmt >= 10 || a.comps < 1 || a.comps > 4 || a.stream >= ns || !vertex_format_ok(a.fmt, a.comps))) formatos_ok = false;
            d.raw_attrs.push_back(a);
        }
        d.has_blend = rd() != 0, d.blend = rd(), d.depth_func = rd(), d.depth_write = rd() != 0, d.cull = rd();
        d.face = (uint8_t)rd(), d.stencil = rd() != 0;
        const uint32_t fr = rd(), bk = rd();
        d.front.func = (uint8_t)fr, d.front.fail = (uint8_t)(fr >> 8), d.front.zfail = (uint8_t)(fr >> 16), d.front.zpass = (uint8_t)(fr >> 24);
        d.back.func = (uint8_t)bk, d.back.fail = (uint8_t)(bk >> 8), d.back.zfail = (uint8_t)(bk >> 16), d.back.zpass = (uint8_t)(bk >> 24);
        if (j != fim) break; // formato diferente do esperado: para aqui
        r.key = chave_pipeline(d, r.vh, r.fh);
        // a semente não entra em g_gravados: um pipeline dela que o jogo usar de verdade vai para o arquivo local
        static std::set<PipeKey> vistos;
        if (formatos_ok && vistos.insert(r.key).second && spv.count(r.vh) && spv.count(r.fh)) {
            if (!semente) g_gravados.insert(r.key);
            recs.push_back(std::move(r));
        } else if (!semente) {
            g_gravados.insert(r.key);
        }
        i = fim;
    }
}
// Progresso da compilação de antes do jogo (a tela de "Compilando shaders" do Android lê por jni.cpp).
std::atomic<int> g_comp_total{0}, g_comp_feitos{0};
std::atomic<bool> g_comp_ativo{false};
// Lê as listas (a deste aparelho e a semente do APK) e cria todos os pipelines ANTES de o jogo desenhar o primeiro
// quadro, em até 3 threads com o cache do driver: na primeira vez cada um compila (o progresso aparece na tela); nas
// seguintes o driver devolve do vk_pipeline_cache.bin em milissegundos. O cache do driver é gravado logo depois.
void comeca() {
    std::unordered_map<uint64_t, std::vector<uint32_t>> spv;
    std::vector<Rec> recs;
    if (g_quedas_compilando < 2) ler_lista(kShaders, kPipes, false, spv, recs);
    const size_t locais = recs.size();
    FILE *ss = std::fopen(kSemSemente, "rb");
    const bool sem_semente = ss != nullptr;
    if (ss) std::fclose(ss);
    if (g_quedas_compilando < 1 && !sem_semente) ler_lista("vk_semente_shaders.bin", "vk_semente_pipelines.bin", true, spv, recs);
    if (recs.empty()) {
        std::remove(kMarcaCompilando);
        return;
    }
    if (FILE *m = std::fopen(kMarcaCompilando, "wb")) { // apagada no fim; se ficar, a próxima abertura sabe que caiu aqui
        std::fprintf(m, "%d", g_quedas_compilando);
        std::fflush(m);
        std::fclose(m);
    }
    vt::logf("vitart: pipelines conhecidos: %zu deste aparelho + %zu da lista do APK, criando antes do jogo", locais,
             recs.size() - locais);
    g_comp_total = (int)recs.size(), g_comp_feitos = 0, g_comp_ativo = true;
    const uint64_t t0 = now_ns();
    // módulos de shader criados aqui, antes das threads (a criação de pipeline pode ser em paralelo)
    std::unordered_map<uint64_t, VkShaderModule> mods;
    for (const Rec &r : recs)
        for (uint64_t h : {r.vh, r.fh})
            if (!mods.count(h)) {
                const std::vector<uint32_t> &c = spv[h];
                VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
                ci.codeSize = c.size() * 4;
                ci.pCode = c.data();
                VkShaderModule m = VK_NULL_HANDLE;
                if (vkCreateShaderModule(g_dev, &ci, nullptr, &m) != VK_SUCCESS) m = VK_NULL_HANDLE;
                mods[h] = m;
            }
    std::atomic<size_t> prox{0};
    std::atomic<size_t> feitos{0};
    // teste da tela de "Compilando shaders" em aparelho rápido (o Adreno 830 cria 187 em ~0,4 s, abaixo dos 350 ms
    // em que a tela aparece): VITART_VK_COMPILAR_LENTO=ms espera esse tanto a mais por pipeline
    const char *lento_e = getenv("VITART_VK_COMPILAR_LENTO");
    const int lento = lento_e ? std::max(0, std::min(200, std::atoi(lento_e))) : 0;
    // Uma thread no celular: várias criando ao mesmo tempo no mesmo VkPipelineCache derrubam ou estragam o cache em
    // driver antigo (Adreno 512.5xx, Mali), mesmo o Vulkan permitindo. VITART_VK_THREADS=1..3 escolhe (teste).
    const unsigned hw = std::thread::hardware_concurrency();
#ifdef __ANDROID__
    unsigned nt = 1;
#else
    unsigned nt = std::max(1u, std::min(3u, hw > 2 ? hw - 2 : 1u));
#endif
    if (const char *te = getenv("VITART_VK_THREADS")) nt = (unsigned)std::max(1, std::min(3, std::atoi(te)));
    std::vector<std::thread> ths;
    for (unsigned k = 0; k < nt; k++)
        ths.emplace_back([&] {
            for (;;) {
                const size_t i = prox++;
                if (i >= recs.size() || g_parar) break;
                const Rec &r = recs[i];
                const VkShaderModule vs = mods[r.vh], fs = mods[r.fh];
                if (vs && fs)
                    if (VkPipeline p = criar_pipeline(r.d, vs, fs)) {
                        std::lock_guard<std::mutex> lk(g_m);
                        g_prontos.push_back({r.key, p});
                        g_tem = true;
                        feitos++;
                    }
                g_comp_feitos++;
                if (lento) std::this_thread::sleep_for(std::chrono::milliseconds(lento));
            }
        });
    for (std::thread &t : ths) t.join();
    for (auto &[h, m] : mods)
        if (m) vkDestroyShaderModule(g_dev, m, nullptr); // o pipeline não precisa mais deles
    recebe();
    g_pcache_dirty = true;
    save_pcache();
    std::remove(kMarcaCompilando);
    if (g_quedas_compilando > 0)
        if (FILE *f = std::fopen(kSemSemente, "wb")) std::fclose(f); // sem a lista do APK deu certo: fica assim
    g_comp_ativo = false;
    vt::logf("vitart: pipelines conhecidos: %zu de %zu criados em %.0f ms (%u threads), antes do primeiro quadro", feitos.load(),
             recs.size(), (now_ns() - t0) / 1e6, nt);
}
void para() {
    g_parar = true;
    if (g_th.joinable()) g_th.join();
}
} // namespace pre

VkPipeline pipeline(const Draw &d, VkShaderModule vs, VkShaderModule fs) {
    if (pre::g_tem.load(std::memory_order_acquire)) pre::recebe();
    const PipeKey key = chave_pipeline(d, hash_do_modulo(vs), hash_do_modulo(fs));
    auto it = g_pipes.find(key);
    if (it != g_pipes.end()) return it->second;
    Timer tm(g_stats.pipe_ns);
    g_stats.pipes++;
    const VkPipeline p = criar_pipeline(d, vs, fs);
    g_pcache_dirty = true;
    if (p) pre::grava_pipeline(d, key);
    return g_pipes[key] = p;
}

} // namespace

const char *last_error() { return g_err.c_str(); }

bool vertex_format_ok(uint32_t fmt, uint32_t comps) {
    static int cache[10][5] = {};
    const VkFormat f = vertex_format(fmt, comps);
    if (f == VK_FORMAT_UNDEFINED || !g_phys) return false;
    // teste: como o driver da Qualcomm, sem os USCALED/SSCALED (opcionais no Vulkan) e sem os de 3 componentes de 8/16 bits
    static const bool como_adreno = getenv("VITART_VK_COMO_ADRENO") != nullptr;
    if (como_adreno && (fmt <= 3 || (comps == 3 && fmt != 9))) return false;
    int &c = cache[fmt][comps];
    if (!c) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(g_phys, f, &fp);
        c = (fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) ? 1 : -1;
    }
    return c > 0;
}

static std::atomic<bool> g_vsync{true};
static std::atomic<bool> g_fifo{false}; // VSync de verdade: a apresentação espera o vblank do monitor
void set_borderless(bool on) { win::request_borderless(on); }
// Desenhos que gravaram profundidade no último quadro apresentado: o menu principal é 2D (quase nenhum),
// a jogatina e as cenas em tempo real têm centenas. O ritmo sem VSync usa isso (hle_sys.cpp).
static std::atomic<uint32_t> g_dw_frame{0}, g_dw_last{0};
uint32_t last_frame_depth_writes() { return g_dw_last; }
void set_vsync(bool on, bool fifo) {
    const bool a = g_vsync.exchange(on) != on, b = g_fifo.exchange(fifo) != fifo;
    if (a || b) win::mark_resized(); // a swapchain é refeita no próximo present
}
bool is_borderless() { return win::borderless(); }


// Swapchain do tamanho atual da janela (recriada ao redimensionar, entrar/sair da tela cheia, restaurar).
// ------------------------------------------------------------------ apresentação por render pass
// (do porte do GoW, v0.1.3/v0.1.4) O quadro é montado numa imagem nossa (g_rp_img: barras pretas, o jogo, FPS, aviso
// de troféu, menu de gráficos) e vai para a imagem da tela por um desenho comum num render pass:
// - na Mali a imagem da tela (gralloc, comprimida em AFBC) não aguenta clear/blit/cópia de transferência: quadros
//   pretos e a tela piscando (relatado também em Xclipse/A55-A56 e PowerVR/Motorola). É a piscada do Redmi sem o FSR,
//   quando o jogo ia por blit direto na imagem da tela;
// - o mesmo desenho faz a pré-rotação: sem ela o compositor gira cada quadro (o jogo é paisagem, a tela é retrato),
//   por hardware ou com uma passada extra na GPU (1-3 ms e clock de GPU mais alto, segundo o Android).
// A composição do quadro do jogo na g_rp_img também é por desenho (g_cp_*): no driver da Samsung para o Xclipse o
// blit devolve preto mesmo numa imagem comum. Padrão: ligado no celular; no PC só com VITART_PRESENT_RP=1 (teste).
// VITART_PRESENT_RP=0 volta ao blit direto; VITART_COMPOR_BLIT=1 compõe por blit; VITART_SEM_PRE_ROTACAO=1.
static bool g_rp_on = false;
static int g_rp_rot = 0;                     // pré-rotação: 0 nenhuma, 1 = 90, 2 = 180, 3 = 270 graus
static VkExtent2D g_swap_phys{};             // tamanho real das imagens da swapchain (em pé, se pré-girada)
static VkSurfaceTransformFlagBitsKHR g_swap_tr = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
static VkRenderPass g_rp_pass = VK_NULL_HANDLE;
static VkDescriptorSetLayout g_rp_dsl = VK_NULL_HANDLE;
static VkPipelineLayout g_rp_layout = VK_NULL_HANDLE;
static VkPipeline g_rp_pipe = VK_NULL_HANDLE;
static VkDescriptorPool g_rp_pool = VK_NULL_HANDLE;
static VkDescriptorSet g_rp_set = VK_NULL_HANDLE;
static VkSampler g_rp_sampler = VK_NULL_HANDLE; // ponto (mesmo tamanho: pixel a pixel)
static VkFormat g_rp_fmt = VK_FORMAT_UNDEFINED;
static std::vector<VkImageView> g_rp_views;
static std::vector<VkFramebuffer> g_rp_fbs;
static Image g_rp_img;
static VkRenderPass g_cp_pass = VK_NULL_HANDLE;
static VkPipeline g_cp_pipe = VK_NULL_HANDLE;
static VkFramebuffer g_cp_fb = VK_NULL_HANDLE;
static VkDescriptorSet g_cp_set = VK_NULL_HANDLE;
static VkSampler g_cp_sampler = VK_NULL_HANDLE; // linear (a composição amplia o quadro do jogo)
struct RpPush {                                  // present.vert
    int32_t rot;
    int32_t pad[3];
    float uvr[4];
};

static void rp_soltar_imagens() {
    for (VkFramebuffer f : g_rp_fbs) vkDestroyFramebuffer(g_dev, f, nullptr);
    for (VkImageView v : g_rp_views) vkDestroyImageView(g_dev, v, nullptr);
    g_rp_fbs.clear(), g_rp_views.clear();
    if (g_cp_fb) vkDestroyFramebuffer(g_dev, g_cp_fb, nullptr), g_cp_fb = VK_NULL_HANDLE;
    destroy(g_rp_img);
}

static VkShaderModule rp_modulo(const uint32_t *code, size_t words) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = words * 4, ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    vkCreateShaderModule(g_dev, &ci, nullptr, &m);
    return m;
}

// o pipeline do desenho de tela cheia (present.vert/frag) num render pass
static VkPipeline rp_criar_pipe(VkRenderPass pass) {
    VkShaderModule vs = rp_modulo(kPresentVert, sizeof kPresentVert / 4), fs = rp_modulo(kPresentFrag, sizeof kPresentFrag / 4);
    if (!vs || !fs) return VK_NULL_HANDLE;
    VkPipelineShaderStageCreateInfo st[2]{};
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT, st[0].module = vs, st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT, st[1].module = fs, st[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.lineWidth = 1.f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cb{};
    cb.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cbs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cbs.attachmentCount = 1, cbs.pAttachments = &cb;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2, ds.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount = 2, gp.pStages = st, gp.pVertexInputState = &vi, gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vp, gp.pRasterizationState = &rs, gp.pMultisampleState = &ms, gp.pColorBlendState = &cbs;
    gp.pDynamicState = &ds, gp.layout = g_rp_layout, gp.renderPass = pass;
    VkPipeline p = VK_NULL_HANDLE;
    const VkResult r = vkCreateGraphicsPipelines(g_dev, VK_NULL_HANDLE, 1, &gp, nullptr, &p);
    vkDestroyShaderModule(g_dev, vs, nullptr), vkDestroyShaderModule(g_dev, fs, nullptr);
    if (r != VK_SUCCESS) {
        fail("vkCreateGraphicsPipelines(present)", r);
        return VK_NULL_HANDLE;
    }
    return p;
}

// render pass e pipeline no formato da swapchain (refeitos só se o formato mudar)
static bool rp_pipeline(VkFormat fmt) {
    if (g_rp_pipe && g_rp_fmt == fmt) return true;
    if (g_rp_pipe) vkDestroyPipeline(g_dev, g_rp_pipe, nullptr), g_rp_pipe = VK_NULL_HANDLE;
    if (g_rp_pass) vkDestroyRenderPass(g_dev, g_rp_pass, nullptr), g_rp_pass = VK_NULL_HANDLE;
    g_rp_fmt = fmt;
    VkAttachmentDescription at{};
    at.format = fmt;
    at.samples = VK_SAMPLE_COUNT_1_BIT;
    at.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; // o desenho cobre a tela inteira
    at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    at.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, at.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    at.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    at.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp{};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1, sp.pColorAttachments = &ref;
    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL, dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; // a espera do acquire é neste estágio
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.srcAccessMask = 0, dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo rci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rci.attachmentCount = 1, rci.pAttachments = &at, rci.subpassCount = 1, rci.pSubpasses = &sp;
    rci.dependencyCount = 1, rci.pDependencies = &dep;
    if (vkCreateRenderPass(g_dev, &rci, nullptr, &g_rp_pass) != VK_SUCCESS) return false;
    if (!g_rp_dsl) {
        VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 1, li.pBindings = &b;
        VKC(vkCreateDescriptorSetLayout(g_dev, &li, nullptr, &g_rp_dsl));
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1, pli.pSetLayouts = &g_rp_dsl;
        VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(RpPush)}; // rotação e trecho mostrado
        pli.pushConstantRangeCount = 1, pli.pPushConstantRanges = &pcr;
        VKC(vkCreatePipelineLayout(g_dev, &pli, nullptr, &g_rp_layout));
        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2};
        VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pci.maxSets = 2, pci.poolSizeCount = 1, pci.pPoolSizes = &ps;
        VKC(vkCreateDescriptorPool(g_dev, &pci, nullptr, &g_rp_pool));
        VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dai.descriptorPool = g_rp_pool, dai.descriptorSetCount = 1, dai.pSetLayouts = &g_rp_dsl;
        VKC(vkAllocateDescriptorSets(g_dev, &dai, &g_rp_set));
        VKC(vkAllocateDescriptorSets(g_dev, &dai, &g_cp_set));
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.maxLod = 0.f;
        VKC(vkCreateSampler(g_dev, &si, nullptr, &g_rp_sampler));
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.maxLod = 0.25f; // como o sampler linear das texturas do jogo (o que já funciona na Adreno 619)
        VKC(vkCreateSampler(g_dev, &si, nullptr, &g_cp_sampler));
    }
    g_rp_pipe = rp_criar_pipe(g_rp_pass);
    return g_rp_pipe != VK_NULL_HANDLE;
}

// o render pass da composição (na g_rp_img, formato fixo): limpa de preto (as barras) e termina pronto para as cópias
// do FPS, do aviso de troféu e do menu
static bool cp_pipeline() {
    if (g_cp_pipe) return true;
    VkAttachmentDescription at{};
    at.format = kColor;
    at.samples = VK_SAMPLE_COUNT_1_BIT;
    at.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    at.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, at.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    at.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    at.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp{};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1, sp.pColorAttachments = &ref;
    VkSubpassDependency dep[2]{};
    // o desenho anterior que leu a g_rp_img (a apresentação do quadro passado) termina antes de escrever nela
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL, dep[0].dstSubpass = 0;
    dep[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    // as cópias do FPS, do aviso e do menu vêm depois, por cima
    dep[1].srcSubpass = 0, dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    VkRenderPassCreateInfo rci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rci.attachmentCount = 1, rci.pAttachments = &at, rci.subpassCount = 1, rci.pSubpasses = &sp;
    rci.dependencyCount = 2, rci.pDependencies = dep;
    if (vkCreateRenderPass(g_dev, &rci, nullptr, &g_cp_pass) != VK_SUCCESS) return false;
    g_cp_pipe = rp_criar_pipe(g_cp_pass);
    return g_cp_pipe != VK_NULL_HANDLE;
}

// vistas, framebuffers e a imagem de montagem para a swapchain atual; false = segue pelo blit direto
static bool rp_montar() {
    rp_soltar_imagens();
    if (!g_rp_on || g_swap_images.empty()) return false;
    if (!rp_pipeline(g_swap_fmt)) return g_rp_on = false;
    for (VkImage im : g_swap_images) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = im, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = g_swap_fmt;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView v = VK_NULL_HANDLE;
        if (vkCreateImageView(g_dev, &vi, nullptr, &v) != VK_SUCCESS) return g_rp_on = false;
        g_rp_views.push_back(v);
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass = g_rp_pass, fi.attachmentCount = 1, fi.pAttachments = &v;
        fi.width = g_swap_phys.width, fi.height = g_swap_phys.height, fi.layers = 1;
        VkFramebuffer fb = VK_NULL_HANDLE;
        if (vkCreateFramebuffer(g_dev, &fi, nullptr, &fb) != VK_SUCCESS) return g_rp_on = false;
        g_rp_fbs.push_back(fb);
    }
    if (!make_image(g_rp_img, g_swap_extent.width, g_swap_extent.height, kColor,
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
        return g_rp_on = false;
    static const bool so_blit = getenv("VITART_COMPOR_BLIT") && *getenv("VITART_COMPOR_BLIT") == '1';
    if (!so_blit && cp_pipeline()) {
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass = g_cp_pass, fi.attachmentCount = 1, fi.pAttachments = &g_rp_img.view;
        fi.width = g_swap_extent.width, fi.height = g_swap_extent.height, fi.layers = 1;
        if (vkCreateFramebuffer(g_dev, &fi, nullptr, &g_cp_fb) != VK_SUCCESS) g_cp_fb = VK_NULL_HANDLE;
    }
    VkDescriptorImageInfo ii{g_rp_sampler, g_rp_img.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = g_rp_set, w.dstBinding = 0, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    vkUpdateDescriptorSets(g_dev, 1, &w, 0, nullptr);
    static bool avisou = false;
    if (!avisou)
        avisou = true, vt::logf("vitart: apresentação por render pass, quadro do jogo por %s", g_cp_fb ? "desenho" : "blit");
    return true;
}

// o quadro do jogo (src, trecho uvr) no retângulo (dx, dy, dw, dh) da g_rp_img, por desenho; o resto fica preto (clear)
static void cp_compor(Image &src, const float uvr[4], bool ponto, int32_t dx, int32_t dy, int32_t dw, int32_t dh) {
    barrier(src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    VkDescriptorImageInfo ii{ponto ? g_rp_sampler : g_cp_sampler, src.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = g_cp_set, w.dstBinding = 0, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    vkUpdateDescriptorSets(g_dev, 1, &w, 0, nullptr); // a apresentação anterior já terminou (g_pfence)
    VkClearValue cv{};
    VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rb.renderPass = g_cp_pass, rb.framebuffer = g_cp_fb;
    rb.renderArea = {{0, 0}, g_swap_extent};
    rb.clearValueCount = 1, rb.pClearValues = &cv;
    vkCmdBeginRenderPass(g_pcmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(g_pcmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_cp_pipe);
    RpPush pc{};
    for (int i = 0; i < 4; i++) pc.uvr[i] = uvr[i];
    vkCmdPushConstants(g_pcmd, g_rp_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, &pc);
    VkViewport vp{(float)dx, (float)dy, (float)dw, (float)dh, 0.f, 1.f};
    VkRect2D sc{{std::max(dx, 0), std::max(dy, 0)}, {(uint32_t)std::min(dw, (int32_t)g_swap_extent.width), (uint32_t)std::min(dh, (int32_t)g_swap_extent.height)}};
    vkCmdSetViewport(g_pcmd, 0, 1, &vp);
    vkCmdSetScissor(g_pcmd, 0, 1, &sc);
    vkCmdBindDescriptorSets(g_pcmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_rp_layout, 0, 1, &g_cp_set, 0, nullptr);
    vkCmdDraw(g_pcmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(g_pcmd);
    g_rp_img.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; // finalLayout do render pass
}

// a imagem montada vai para a imagem idx da swapchain (o render pass deixa no layout de apresentar), já girada
static void rp_desenhar(uint32_t idx) {
    barrier(g_rp_img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = g_rp_pass, bi.framebuffer = g_rp_fbs[idx];
    bi.renderArea = {{0, 0}, g_swap_phys};
    vkCmdBeginRenderPass(g_pcmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(g_pcmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_rp_pipe);
    VkViewport vp{0.f, 0.f, (float)g_swap_phys.width, (float)g_swap_phys.height, 0.f, 1.f};
    VkRect2D sc{{0, 0}, g_swap_phys};
    RpPush pc{};
    pc.rot = g_rp_rot;
    pc.uvr[2] = pc.uvr[3] = 1.f;
    vkCmdPushConstants(g_pcmd, g_rp_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, &pc);
    vkCmdSetViewport(g_pcmd, 0, 1, &vp);
    vkCmdSetScissor(g_pcmd, 0, 1, &sc);
    vkCmdBindDescriptorSets(g_pcmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_rp_layout, 0, 1, &g_rp_set, 0, nullptr);
    vkCmdDraw(g_pcmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(g_pcmd);
}

static void rp_destruir_tudo() {
    rp_soltar_imagens();
    if (g_rp_pipe) vkDestroyPipeline(g_dev, g_rp_pipe, nullptr), g_rp_pipe = VK_NULL_HANDLE;
    if (g_cp_pipe) vkDestroyPipeline(g_dev, g_cp_pipe, nullptr), g_cp_pipe = VK_NULL_HANDLE;
    if (g_rp_pass) vkDestroyRenderPass(g_dev, g_rp_pass, nullptr), g_rp_pass = VK_NULL_HANDLE;
    if (g_cp_pass) vkDestroyRenderPass(g_dev, g_cp_pass, nullptr), g_cp_pass = VK_NULL_HANDLE;
    if (g_rp_sampler) vkDestroySampler(g_dev, g_rp_sampler, nullptr), g_rp_sampler = VK_NULL_HANDLE;
    if (g_cp_sampler) vkDestroySampler(g_dev, g_cp_sampler, nullptr), g_cp_sampler = VK_NULL_HANDLE;
    if (g_rp_pool) vkDestroyDescriptorPool(g_dev, g_rp_pool, nullptr), g_rp_pool = VK_NULL_HANDLE;
    if (g_rp_layout) vkDestroyPipelineLayout(g_dev, g_rp_layout, nullptr), g_rp_layout = VK_NULL_HANDLE;
    if (g_rp_dsl) vkDestroyDescriptorSetLayout(g_dev, g_rp_dsl, nullptr), g_rp_dsl = VK_NULL_HANDLE;
}

// VITART_VK_DUMP_TELA=N (teste): a cada N apresentações, a imagem montada (g_rp_img: o jogo, as barras, FPS, aviso,
// menu) é copiada para a memória e gravada em vktela_NNNNN.ppm (só com a apresentação por render pass). Serve para
// conferir no PC a composição e os overlays do caminho do celular (VITART_PRESENT_RP=1).
static Buffer g_tela_buf;
static bool g_tela_pend = false;
static uint32_t g_tela_w = 0, g_tela_h = 0, g_tela_n = 0, g_tela_conta = 0;
static void tela_gravar() { // depois do fence da apresentação que copiou
    if (!g_tela_pend) return;
    g_tela_pend = false;
    void *m = nullptr;
    if (vkMapMemory(g_dev, g_tela_buf.mem, 0, (VkDeviceSize)g_tela_w * g_tela_h * 4, 0, &m) != VK_SUCCESS) return;
    char nome[64];
    std::snprintf(nome, sizeof nome, "vktela_%05u.ppm", g_tela_n);
    if (FILE *f = std::fopen(nome, "wb")) {
        std::fprintf(f, "P6\n%u %u\n255\n", g_tela_w, g_tela_h);
        const uint8_t *px = static_cast<const uint8_t *>(m);
        std::vector<uint8_t> linha((size_t)g_tela_w * 3);
        for (uint32_t y = 0; y < g_tela_h; y++) {
            for (uint32_t x = 0; x < g_tela_w; x++)
                for (int c = 0; c < 3; c++) linha[(size_t)x * 3 + c] = px[((size_t)y * g_tela_w + x) * 4 + c]; // kColor = RGBA
            std::fwrite(linha.data(), 1, linha.size(), f);
        }
        std::fclose(f);
    }
    vkUnmapMemory(g_dev, g_tela_buf.mem);
}
static void tela_copiar() { // depois dos overlays, antes do desenho para a tela
    static const int cada = getenv("VITART_VK_DUMP_TELA") ? std::atoi(getenv("VITART_VK_DUMP_TELA")) : 0;
    if (cada <= 0 || !g_rp_img.img || ++g_tela_conta % (uint32_t)cada) return;
    const VkDeviceSize bytes = (VkDeviceSize)g_rp_img.w * g_rp_img.h * 4;
    if (g_tela_buf.size < bytes) {
        if (g_tela_buf.buf) vkDestroyBuffer(g_dev, g_tela_buf.buf, nullptr), vkFreeMemory(g_dev, g_tela_buf.mem, nullptr);
        g_tela_buf = {};
        if (!make_buffer(g_tela_buf, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nullptr)) return;
    }
    barrier(g_rp_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy c{};
    c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.imageExtent = {g_rp_img.w, g_rp_img.h, 1};
    vkCmdCopyImageToBuffer(g_pcmd, g_rp_img.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_tela_buf.buf, 1, &c);
    g_tela_w = g_rp_img.w, g_tela_h = g_rp_img.h, g_tela_n = g_tela_conta, g_tela_pend = true;
}

static bool create_swapchain() {
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_phys, g_surface, &caps);
    uint32_t nf = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_phys, g_surface, &nf, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(nf);
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_phys, g_surface, &nf, fmts.data());
    VkSurfaceFormatKHR fmt = fmts[0];
    for (auto &f : fmts)
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM) fmt = f;
#ifdef __ANDROID__
    // o Android costuma dar só RGBA; o blit converte de qualquer jeito
    for (auto &f : fmts)
        if (f.format == VK_FORMAT_R8G8B8A8_UNORM) fmt = f;
    g_swap_fmt = fmt.format;
    // sem pré-rotação: o compositor gira (o blit não sabe girar 90 graus). Com a transformação identidade o
    // tamanho é o da janela como o app a vê, não o currentExtent (que vem na orientação natural do aparelho)
    g_swap_extent = {(uint32_t)ANativeWindow_getWidth(g_anw), (uint32_t)ANativeWindow_getHeight(g_anw)};
#else
    g_swap_fmt = fmt.format;
    g_swap_extent = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : VkExtent2D{1440, 816};
#endif
    if (!g_swap_extent.width || !g_swap_extent.height) return true; // minimizada: recria quando voltar
    {
        static bool decidiu = false;
        if (!decidiu) {
            decidiu = true;
            const char *e = getenv("VITART_PRESENT_RP");
#ifdef __ANDROID__
            g_rp_on = !(e && *e == '0');
#else
            g_rp_on = e && *e == '1'; // no PC só para testar o caminho do celular
#endif
        }
        g_rp_rot = 0, g_swap_tr = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
#ifdef __ANDROID__
        if (g_rp_on && !getenv("VITART_SEM_PRE_ROTACAO") && (caps.supportedTransforms & caps.currentTransform)) {
            switch (caps.currentTransform) {
            case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR: g_rp_rot = 1; break;
            case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: g_rp_rot = 2; break;
            case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: g_rp_rot = 3; break;
            default: break;
            }
            if (g_rp_rot) g_swap_tr = caps.currentTransform;
        }
#endif
        if (const char *e = getenv("VITART_ROT_SHADER")) g_rp_rot = std::atoi(e) & 3; // depuração do sentido
        const bool deitada = g_swap_tr == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR || g_swap_tr == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
        g_swap_phys = deitada ? VkExtent2D{g_swap_extent.height, g_swap_extent.width} : g_swap_extent;
    }
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = g_surface;
    ci.minImageCount = caps.minImageCount + 1;
    if (caps.maxImageCount && ci.minImageCount > caps.maxImageCount) ci.minImageCount = caps.maxImageCount;
    ci.imageFormat = fmt.format;
    ci.imageColorSpace = fmt.colorSpace;
    ci.imageExtent = g_swap_phys;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
#ifdef __ANDROID__
    // com o render pass a imagem da tela só é anexo de cor: sem TRANSFER_DST o gralloc pode comprimi-la à vontade
    if (g_rp_on) ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.preTransform = g_swap_tr != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR ? g_swap_tr
                      : (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                                                           : caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for (VkCompositeAlphaFlagBitsKHR a : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
                                          VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR})
        if (caps.supportedCompositeAlpha & a) {
            ci.compositeAlpha = a;
            break;
        }
#else
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
#endif
    // Mailbox (sem rasgar a imagem e sem bloquear): quem dita o ritmo é o vblank emulado do vitart (30/60 do
    // jogo). Com FIFO a apresentação esperava o vblank real do monitor (74 Hz aqui) e os dois relógios se
    // desencontravam: em tela cheia sem bordas (sem o compositor no meio) caía para ~50 FPS com engasgos.
    // FIFO fica de reserva. VITART_NOVSYNC=1 (medição) aceita também o imediato.
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    {
        uint32_t nm = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR(g_phys, g_surface, &nm, nullptr);
        std::vector<VkPresentModeKHR> modes(nm);
        vkGetPhysicalDeviceSurfacePresentModesKHR(g_phys, g_surface, &nm, modes.data());
        // VSync desligado (menu de pausa): imediato, sem esperar o vblank (pode rasgar a imagem); sem ele no
        // driver, mailbox.
        // VSync com FPS máximo: FIFO, o monitor dita o ritmo (com o mailbox e o relógio do vitart a 1/taxa os dois
        // relógios se desencontravam e um quadro repetia de tempos em tempos -- engasgo visível sem travada no log).
        std::vector<VkPresentModeKHR> pref = {VK_PRESENT_MODE_MAILBOX_KHR};
        if (g_fifo && g_vsync && !getenv("VITART_NOVSYNC")) pref.clear(); // FIFO, o padrão acima
#ifdef __ANDROID__
        // FIFO no celular (Samsung, Qualcomm e Arm pedem FIFO: o MAILBOX joga quadros fora, gasta bateria e calor, e
        // no porte do GoW mostrou quadros fora de ordem na Mali e na Xclipse), com pelo menos 3 imagens (o +1 do
        // MAILBOX só somava memória e um quadro de atraso). apresentacao=mailbox no vitart_options.ini volta ao antigo.
        if (vt::ini_str("apresentacao", "fifo") != "mailbox") pref.clear(), ci.minImageCount = std::max(caps.minImageCount, 3u);
        if (caps.maxImageCount && ci.minImageCount > caps.maxImageCount) ci.minImageCount = caps.maxImageCount;
#endif
        if (getenv("VITART_NOVSYNC") || !g_vsync) pref.insert(pref.begin(), VK_PRESENT_MODE_IMMEDIATE_KHR);
        for (VkPresentModeKHR m : pref)
            if (std::find(modes.begin(), modes.end(), m) != modes.end()) {
                ci.presentMode = m;
                break;
            }
    }
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = g_swap;
    static uint32_t refeitas = 0;
    if (++refeitas <= 8 || refeitas % 100 == 0)
        vt::logf("vitart: swapchain (vez %u) %ux%u, %u imagens, modo de apresentação %d (0 imediato, 1 mailbox, 2 FIFO)", refeitas, g_swap_extent.width,
             g_swap_extent.height, ci.minImageCount, (int)ci.presentMode);
    VkSwapchainKHR sw = VK_NULL_HANDLE;
    rp_soltar_imagens(); // vistas e framebuffers das imagens velhas saem antes da swapchain velha
    VKC(vkCreateSwapchainKHR(g_dev, &ci, nullptr, &sw));
    if (g_swap) vkDestroySwapchainKHR(g_dev, g_swap, nullptr);
    g_swap = sw;
    uint32_t ni = 0;
    vkGetSwapchainImagesKHR(g_dev, g_swap, &ni, nullptr);
    g_swap_images.resize(ni);
    vkGetSwapchainImagesKHR(g_dev, g_swap, &ni, g_swap_images.data());
    while (g_rendered_img.size() < ni) {
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore sm = VK_NULL_HANDLE;
        VKC(vkCreateSemaphore(g_dev, &sci, nullptr, &sm));
        g_rendered_img.push_back(sm);
    }
    rp_montar();
    // o render pass falhou depois de a swapchain nascer sem TRANSFER_DST (e talvez pré-girada): refaz para o blit
    if (!g_rp_on && !(ci.imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) win::mark_resized();
    {
        static int avisos = 0;
        if (avisos++ < 4)
            vt::logf("vitart: tela %ux%u, imagens %ux%u, %s, pré-rotação %d", g_swap_extent.width, g_swap_extent.height,
                     g_swap_phys.width, g_swap_phys.height, g_rp_on ? "render pass" : "blit", g_rp_rot * 90);
    }
    return true;
}


#ifdef __ANDROID__
// solta a swapchain e a superfície da janela que o Java vai destruir (ou já trocou)
static void drop_window() {
    if (g_dev) vkDeviceWaitIdle(g_dev);
    if (g_dev) rp_soltar_imagens();
    if (g_swap) vkDestroySwapchainKHR(g_dev, g_swap, nullptr);
    if (g_surface) vkDestroySurfaceKHR(g_inst, g_surface, nullptr);
    g_swap = VK_NULL_HANDLE, g_surface = VK_NULL_HANDLE;
    g_swap_images.clear();
    if (g_anw) ANativeWindow_release(g_anw);
    g_anw = nullptr;
}

// Acompanha a janela do Java. Sem janela (app no fundo) a apresentação espera aqui com o lock preso: os desenhos
// do jogo param junto, que é a pausa que se quer. false só se a superfície nova não deu.
static bool follow_window() {
    static bool saved = false;
    for (;;) {
        uint32_t gen = g_win_gen;
        ANativeWindow *w = vt::droid::window_take(g_win_gen, gen); // já com referência nossa
        if (gen != g_win_gen) {
            drop_window();
            g_win_gen = gen;
            if (w) {
                g_anw = w;
                VkAndroidSurfaceCreateInfoKHR si{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
                si.window = w;
                VKC(vkCreateAndroidSurfaceKHR(g_inst, &si, nullptr, &g_surface));
                VkBool32 ok = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(g_phys, g_qfam, g_surface, &ok);
                if (!ok) {
                    g_err = "a fila não apresenta nesta superfície";
                    return false;
                }
                if (!create_swapchain()) return false;
            }
            vt::droid::window_released(gen); // o Java pode destruir a anterior
        }
        if (g_swap && vt::droid::window_visible()) {
            saved = false;
            return true;
        }
        // no fundo o Android pode matar o processo a qualquer hora: o cache de pipelines vai para o disco já
        if (!saved) save_pcache(), saved = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
}

static bool create_window() {
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (!g_acquired) VKC(vkCreateSemaphore(g_dev, &sci, nullptr, &g_acquired));
    if (!g_rendered) VKC(vkCreateSemaphore(g_dev, &sci, nullptr, &g_rendered));
    return follow_window();
}
#else
static bool create_window() {
    if (!win::create((std::wstring(vt::game_window_title()) + L" (vitart, Vulkan)").c_str())) {
        g_err = "CreateWindowEx falhou";
        return false;
    }
    g_hwnd = static_cast<HWND>(win::hwnd());
    VkWin32SurfaceCreateInfoKHR si{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    si.hinstance = GetModuleHandleW(nullptr);
    si.hwnd = g_hwnd;
    VKC(vkCreateWin32SurfaceKHR(g_inst, &si, nullptr, &g_surface));
    VkBool32 ok = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(g_phys, g_qfam, g_surface, &ok);
    if (!ok) {
        g_err = "a fila não apresenta nesta superfície";
        return false;
    }
    if (!create_swapchain()) return false;
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VKC(vkCreateSemaphore(g_dev, &sci, nullptr, &g_acquired));
    VKC(vkCreateSemaphore(g_dev, &sci, nullptr, &g_rendered));
    return true;
}
#endif

bool window_closed() { return win::closed(); }
bool window_rect(int &x, int &y, int &w, int &h) { return win::rect(x, y, w, h); }

// as imagens por cima do jogo vêm em BGRA (a swapchain do PC); a do Android costuma ser RGBA
static void copy_bgra(void *dst, const uint32_t *src, size_t bytes) {
#if 1 // vale no PC também: com a apresentação por render pass os overlays vão na g_rp_img, que é RGBA
    if (g_ovl_fmt == VK_FORMAT_R8G8B8A8_UNORM) {
        uint32_t *d = static_cast<uint32_t *>(dst);
        for (size_t i = 0; i < bytes / 4; i++) {
            const uint32_t v = src[i];
            d[i] = (v & 0xFF00FF00u) | ((v >> 16) & 0xFFu) | ((v & 0xFFu) << 16);
        }
        return;
    }
#endif
    std::memcpy(dst, src, bytes);
}

// Aviso de troféu na própria imagem (fila e animação em gxm_overlay.cpp): copiado sobre a swapchain.
static Buffer g_banner_buf;
void notify_trophy(const TrophyBanner &t) { ovl::trophy_push(t); }
static void overlay_banner(VkImage img, int32_t area_x, int32_t area_y, int32_t area_w, int32_t area_h) {
    const BannerImage *bip = nullptr;
    int32_t x0 = 0, y0 = 0;
    if (!ovl::trophy_frame(area_x, area_y, area_w, area_h, bip, x0, y0)) return;
    const BannerImage &bi = *bip;
    const int32_t sw = (int32_t)g_swap_extent.width;
    if (x0 >= sw || y0 + (int32_t)bi.h > (int32_t)g_swap_extent.height || x0 < 0) return;
    const VkDeviceSize bytes = (VkDeviceSize)bi.w * bi.h * 4;
    if (g_banner_buf.size < bytes) {
        destroy(g_banner_buf);
        if (!make_buffer(g_banner_buf, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, nullptr)) return;
    }
    void *map = nullptr;
    if (vkMapMemory(g_dev, g_banner_buf.mem, 0, bytes, 0, &map) != VK_SUCCESS) return;
    copy_bgra(map, bi.px.data(), bytes);
    vkUnmapMemory(g_dev, g_banner_buf.mem);
    // uma região por linha dos cantos (só o trecho dentro da faixa) e uma para o meio; cortado na borda da tela
    std::vector<VkBufferImageCopy> regs;
    auto add = [&](uint32_t y, uint32_t rows, uint32_t from, uint32_t to) {
        const int32_t vis = std::min<int32_t>((int32_t)to, sw - x0);
        if (vis <= (int32_t)from) return;
        VkBufferImageCopy c{};
        c.bufferOffset = ((VkDeviceSize)y * bi.w + from) * 4;
        c.bufferRowLength = bi.w, c.bufferImageHeight = bi.h;
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.imageOffset = {x0 + (int32_t)from, y0 + (int32_t)y, 0};
        c.imageExtent = {(uint32_t)vis - from, rows, 1};
        regs.push_back(c);
    };
    const uint32_t r = std::min(bi.radius, bi.h / 2);
    for (uint32_t y = 0; y < r; y++) add(y, 1, bi.row_from[y], bi.row_to[y]);
    add(r, bi.h - 2 * r, 0, bi.w);
    for (uint32_t y = bi.h - r; y < bi.h; y++) add(y, 1, bi.row_from[y], bi.row_to[y]);
    if (regs.empty()) return;
    VkImageMemoryBarrier mb{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    mb.srcAccessMask = mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.oldLayout = mb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    mb.srcQueueFamilyIndex = mb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    mb.image = img;
    mb.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(g_pcmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &mb);
    vkCmdCopyBufferToImage(g_pcmd, g_banner_buf.buf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)regs.size(), regs.data());
}

// Menu de opções gráficas (menu_opcoes.h) por cima da imagem do jogo, centralizado; a imagem do painel só é
// refeita quando o conteúdo muda.
Buffer g_menu_buf;
static std::atomic<float> g_menu_ret[4]; // painel na tela, em frações da swapchain (x, y, largura, altura)
static std::atomic<bool> g_menu_visivel{false};
bool menu_retangulo(float r[4]) {
    if (!vt::menu::aberto() || !g_menu_visivel) return false;
    for (int i = 0; i < 4; i++) r[i] = g_menu_ret[i];
    return true;
}
static void overlay_menu(VkImage img, int32_t area_x, int32_t area_y, int32_t area_w, int32_t area_h) {
    if (!vt::menu::aberto()) return void(g_menu_visivel = false);
    static BannerImage bi;
    static uint32_t versao = 0, altura = 0;
    const vt::menu::Painel p = vt::menu::painel();
    const uint32_t sh = (uint32_t)area_h;
    if (p.versao != versao || sh != altura || bi.px.empty()) {
        if (!render_menu_panel(p, sh, bi)) return;
        versao = p.versao, altura = sh;
    }
    const int32_t sw = (int32_t)g_swap_extent.width, shh = (int32_t)g_swap_extent.height;
    if ((int32_t)bi.w > sw || (int32_t)bi.h > shh) { // não cabe: avisa uma vez (antes só não aparecia)
        static bool avisou = false;
        if (!avisou) avisou = true, vt::logf("vitart: menu de gráficos %ux%u não cabe na tela %dx%d", bi.w, bi.h, sw, shh);
        return void(g_menu_visivel = false);
    }
    const int32_t x0 = area_x + (area_w - (int32_t)bi.w) / 2, y0 = area_y + (area_h - (int32_t)bi.h) / 2;
    g_menu_ret[0] = (float)std::max(0, x0) / sw, g_menu_ret[1] = (float)std::max(0, y0) / shh;
    g_menu_ret[2] = (float)bi.w / sw, g_menu_ret[3] = (float)bi.h / shh;
    g_menu_visivel = true;
    const VkDeviceSize bytes = (VkDeviceSize)bi.w * bi.h * 4;
    if (g_menu_buf.size < bytes) {
        destroy(g_menu_buf);
        if (!make_buffer(g_menu_buf, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, nullptr)) return;
    }
    void *map = nullptr;
    if (vkMapMemory(g_dev, g_menu_buf.mem, 0, bytes, 0, &map) != VK_SUCCESS) return;
    copy_bgra(map, bi.px.data(), bytes);
    vkUnmapMemory(g_dev, g_menu_buf.mem);
    std::vector<VkBufferImageCopy> regs;
    auto add = [&](uint32_t y, uint32_t rows, uint32_t from, uint32_t to) {
        if (to <= from) return;
        VkBufferImageCopy c{};
        c.bufferOffset = ((VkDeviceSize)y * bi.w + from) * 4;
        c.bufferRowLength = bi.w, c.bufferImageHeight = bi.h;
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.imageOffset = {std::max(0, x0) + (int32_t)from, std::max(0, y0) + (int32_t)y, 0};
        c.imageExtent = {to - from, rows, 1};
        regs.push_back(c);
    };
    const uint32_t r = std::min(bi.radius, bi.h / 2);
    for (uint32_t y = 0; y < r; y++) add(y, 1, bi.row_from[y], bi.row_to[y]);
    add(r, bi.h - 2 * r, 0, bi.w);
    for (uint32_t y = bi.h - r; y < bi.h; y++) add(y, 1, bi.row_from[y], bi.row_to[y]);
    VkImageMemoryBarrier mb{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    mb.srcAccessMask = mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.oldLayout = mb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    mb.srcQueueFamilyIndex = mb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    mb.image = img;
    mb.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(g_pcmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &mb);
    vkCmdCopyBufferToImage(g_pcmd, g_menu_buf.buf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)regs.size(), regs.data());
}

void notify(const std::string &text) { win::notify(text); }
bool has_focus() { return win::focused(); }
bool pointer(float &nx, float &ny) { return win::pointer(nx, ny); }

bool is_target(uint32_t addr) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    return find_target_owner(addr) != 0;
}

bool is_depth(uint32_t addr) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    return g_depth_owner.count(addr) != 0;
}

void post_save_depth(uint32_t addr, Image &dep); // iluminação de tela (mais abaixo)


// a limpeza pendente da profundidade, feita agora (alguém vai ler a profundidade fora de uma passada)
void flush_clear(Target &t) {
    if (!t.clear_pending) return;
    t.clear_pending = false;
    end_pass();
    barrier(t.depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearDepthStencilValue dc{1.0f, t.clear_stencil};
    VkImageSubresourceRange dr{kDepthAspects, 0, 1, 0, 1};
    vkCmdClearDepthStencilImage(g_cmd, t.depth.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dc, 1, &dr);
    barrier(t.depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
}

void begin_scene(uint32_t color_addr, uint8_t stencil) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    auto it = g_targets.find(color_addr);
    if (!g_dev || it == g_targets.end() || !frame_begin()) return;
    static const bool imediata = getenv("VITART_VK_LIMPA_JA") && *getenv("VITART_VK_LIMPA_JA") == '1';
    if (!imediata && g_rp_clear) {
        if (g_open == &it->second) end_pass(); // a próxima passada deste alvo começa limpando
        flush_clear(it->second);                // duas cenas seguidas sem desenho: a anterior vale
        post_save_depth(color_addr, it->second.depth);
        it->second.clear_pending = true;
        it->second.clear_stencil = stencil;
        it->second.dver++;
        it->second.cena++;
        return;
    }
    end_pass();
    Image &dep = it->second.depth;
    post_save_depth(color_addr, dep);
    barrier(dep, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearDepthStencilValue dc{1.0f, stencil};
    VkImageSubresourceRange dr{kDepthAspects, 0, 1, 0, 1};
    vkCmdClearDepthStencilImage(g_cmd, dep.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dc, 1, &dr);
    barrier(dep, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    it->second.dver++;
    it->second.cena++;
    if (it->second.le_a_si) copiar_snap(g_snaps[{color_addr, 2}], it->second.color, false, ver_proprio(it->second));
}


// Barras de vida dos inimigos (enemy_hp.cpp), no estilo do GoW3: moldura escura, fundo vermelho-escuro e o
// preenchimento vermelho em degradê com um brilho em cima. Copiadas para o alvo de cor antes do present (a captura de
// teste também as vê), pelo anel de upload do quadro.
void draw_enemy_bars(uint32_t color_addr, const EnemyBar *bars, uint32_t n) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    auto it = g_targets.find(color_addr);
    if (!g_dev || !n || it == g_targets.end()) return;
    Image &im = it->second.color;
    if (!frame_reserve(n * ((VkDeviceSize)im.h * im.h / 64 * 4 + 64 * 1024))) return;
    end_pass();
    std::vector<uint32_t> px;
    std::vector<Span> spans;
    std::vector<VkBufferImageCopy> regs;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t bw, bh;
        int32_t x0, y0;
        if (!ovl::enemy_bar(im.w, im.h, bars[i], px, bw, bh, x0, y0, spans)) continue;
        const VkDeviceSize base = ring_put(px.data(), (VkDeviceSize)bw * bh * 4, 16);
        for (const Span &s : spans) { // só os pedaços opacos
            VkBufferImageCopy c{};
            c.bufferOffset = base + ((VkDeviceSize)s.y * bw + s.x) * 4;
            c.bufferRowLength = bw;
            c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            c.imageOffset = {x0 + (int32_t)s.x, y0 + (int32_t)s.y, 0};
            c.imageExtent = {s.w, 1, 1};
            regs.push_back(c);
        }
    }
    if (regs.empty()) return;
    barrier(im, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(g_cmd, g_ring.buf, im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)regs.size(), regs.data());
    barrier(im, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    it->second.cver++;
}

// Contador de FPS (opção "FPS Counter" do menu de pausa): quadros apresentados por segundo, medidos a cada
// meio segundo, escritos no canto da imagem do jogo depois do blit para a swapchain. O texto é um bitmap
// 5x7 ampliado (sem pipeline gráfico: cópia de buffer para a imagem, que já é destino de transferência).
void set_fps_counter(bool on) { ovl::set_fps_counter(on); }
uint32_t measured_fps() { return ovl::measured_fps(); }
static Buffer g_ovl;
static void overlay_fps(VkImage img, int32_t x0, int32_t y0) {
    static std::vector<uint32_t> text;
    uint32_t w, h;
    if (!ovl::fps_frame(g_swap_extent.height, text, w, h)) return;
    if (x0 + (int32_t)w > (int32_t)g_swap_extent.width || y0 + (int32_t)h > (int32_t)g_swap_extent.height) return;
    if (!g_ovl.buf && !make_buffer(g_ovl, 512 * 1024, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, nullptr)) return;
    if ((VkDeviceSize)w * h * 4 > g_ovl.size) return;
    void *map = nullptr;
    if (vkMapMemory(g_dev, g_ovl.mem, 0, g_ovl.size, 0, &map) != VK_SUCCESS) return;
    copy_bgra(map, text.data(), (size_t)w * h * 4);
    vkUnmapMemory(g_dev, g_ovl.mem);
    // o blit escreveu na mesma imagem: ordena as duas escritas de transferência
    VkImageMemoryBarrier mb{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    mb.srcAccessMask = mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.oldLayout = mb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    mb.srcQueueFamilyIndex = mb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    mb.image = img;
    mb.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(g_pcmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &mb);
    VkBufferImageCopy c{};
    c.bufferRowLength = w, c.bufferImageHeight = h;
    c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.imageOffset = {x0, y0, 0};
    c.imageExtent = {w, h, 1};
    vkCmdCopyBufferToImage(g_pcmd, g_ovl.buf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
}

void post_at_present(uint32_t addr); // iluminação de tela (mais abaixo)
// Cena remasterizada (video_hd.cpp): imagem do próximo present no lugar do alvo do jogo.
static const uint8_t *g_vid_px = nullptr;
static uint32_t g_vid_w = 0, g_vid_h = 0;
static Image g_vid_img;
static Buffer g_vid_buf;
void set_video_frame(const uint8_t *rgba, uint32_t w, uint32_t h) { g_vid_px = rgba, g_vid_w = w, g_vid_h = h; }
void set_post_bypass(bool on);

// ------------------------------------------------------------------ ampliação na apresentação (opções gráficas)
// vitart_options.ini: ampliacao=fsr|desativada|pixel (padrão fsr; "bilinear", o nome antigo, = desativada), nitidez=0..100 (padrão 50). "fsr" = ampliação
// adaptativa às bordas + nitidez por contraste (post/up_*.comp), em compute, do alvo do jogo direto para o tamanho
// do retângulo na tela; só quando os tamanhos diferem.
namespace up {
enum Modo { kBilinear = 0, kPixel = 1, kFsr = 2 };
int g_modo = -1;
float g_nitidez = 0.5f;
bool g_falhou = false;
VkDescriptorSetLayout g_dsl[2] = {};
VkPipelineLayout g_layout[2] = {};
VkPipeline g_pipe[2] = {};
VkDescriptorPool g_pool = VK_NULL_HANDLE;
VkDescriptorSet g_set[2] = {};
Image g_a, g_b;
struct Push {
    float in_w, in_h, out_w, out_h, nitidez;
};
int modo_de(const std::string &m) { return m == "bilinear" || m == "desativada" ? kBilinear : m == "pixel" ? kPixel : kFsr; }
void ler_opcoes() {
    if (g_modo >= 0) return;
    g_modo = modo_de(vt::ini_str("ampliacao", "fsr"));
    const int n = std::atoi(vt::ini_str("nitidez", "50").c_str());
    g_nitidez = (n < 0 ? 0 : n > 100 ? 100 : n) / 100.f;
    if (const char *e = getenv("VITART_AMPLIACAO")) g_modo = modo_de(e);
}
bool init() {
    if (g_pipe[1]) return true;
    if (g_falhou) return false;
    g_falhou = true;
    for (int i = 0; i < 2; i++) {
        VkDescriptorSetLayoutBinding b[2]{};
        for (int k = 0; k < 2; k++) {
            b[k].binding = k;
            b[k].descriptorCount = 1;
            b[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            b[k].descriptorType = (i == 0 && k == 0) ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        }
        VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dl.bindingCount = 2;
        dl.pBindings = b;
        if (vkCreateDescriptorSetLayout(g_dev, &dl, nullptr, &g_dsl[i]) != VK_SUCCESS) return false;
        VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &g_dsl[i];
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &pr;
        if (vkCreatePipelineLayout(g_dev, &pl, nullptr, &g_layout[i]) != VK_SUCCESS) return false;
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = i ? sizeof kUp_nitidez : sizeof kUp_escala;
        mi.pCode = i ? kUp_nitidez : kUp_escala;
        VkShaderModule m;
        if (vkCreateShaderModule(g_dev, &mi, nullptr, &m) != VK_SUCCESS) return false;
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = m;
        ci.stage.pName = "main";
        ci.layout = g_layout[i];
        const VkResult r = vkCreateComputePipelines(g_dev, g_pcache, 1, &ci, nullptr, &g_pipe[i]);
        vkDestroyShaderModule(g_dev, m, nullptr);
        if (r != VK_SUCCESS) return false;
    }
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 2;
    dp.poolSizeCount = 2;
    dp.pPoolSizes = ps;
    if (vkCreateDescriptorPool(g_dev, &dp, nullptr, &g_pool) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = g_pool;
    da.descriptorSetCount = 2;
    da.pSetLayouts = g_dsl;
    if (vkAllocateDescriptorSets(g_dev, &da, g_set) != VK_SUCCESS) return false;
    g_falhou = false;
    vt::logf("vitart: ampliação FSR pronta (nitidez %.2f)", g_nitidez);
    return true;
}
// Grava no command buffer atual: src (alvo do jogo) -> g_b no tamanho w x h, pronta para o blit 1:1; nulo se falhou.
Image *aplicar(Image &src, uint32_t w, uint32_t h) {
    if (!init()) return nullptr;
    if (g_a.w != w || g_a.h != h) {
        vkDeviceWaitIdle(g_dev);
        destroy(g_a), destroy(g_b);
        // SAMPLED: a composição por render pass lê a g_b como textura (sem o bit é inválido; a Adreno 830 desenhava
        // mesmo assim, a 619 dava preto)
        const VkImageUsageFlags u = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!make_image(g_a, w, h, kColor, u) || !make_image(g_b, w, h, kColor, u)) {
            destroy(g_a), destroy(g_b);
            g_falhou = true;
            return nullptr;
        }
    }
    barrier(src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier(g_a, VK_IMAGE_LAYOUT_GENERAL);
    barrier(g_b, VK_IMAGE_LAYOUT_GENERAL);
    VkDescriptorImageInfo ii[4] = {{g_sampler_nearest, src.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                   {VK_NULL_HANDLE, g_a.view, VK_IMAGE_LAYOUT_GENERAL},
                                   {VK_NULL_HANDLE, g_a.view, VK_IMAGE_LAYOUT_GENERAL},
                                   {VK_NULL_HANDLE, g_b.view, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet wr[4]{};
    for (int k = 0; k < 4; k++) {
        wr[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wr[k].dstSet = g_set[k / 2];
        wr[k].dstBinding = k % 2;
        wr[k].descriptorCount = 1;
        wr[k].descriptorType = k == 0 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        wr[k].pImageInfo = &ii[k];
    }
    vkUpdateDescriptorSets(g_dev, 4, wr, 0, nullptr);
    const Push p{(float)src.w, (float)src.h, (float)w, (float)h, g_nitidez};
    for (int i = 0; i < 2; i++) {
        vkCmdBindPipeline(g_cur, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipe[i]);
        vkCmdBindDescriptorSets(g_cur, VK_PIPELINE_BIND_POINT_COMPUTE, g_layout[i], 0, 1, &g_set[i], 0, nullptr);
        vkCmdPushConstants(g_cur, g_layout[i], VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
        vkCmdDispatch(g_cur, (w + 7) / 8, (h + 7) / 8, 1);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(g_cur, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0,
                             nullptr);
    }
    barrier(g_b, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    return &g_b;
}
} // namespace up
// para as opções do jogo (games/<jogo>/game.cpp): modo 0 bilinear, 1 pixel, 2 FSR; nitidez 0..1
int upscale_mode() { up::ler_opcoes(); return up::g_modo; }
float upscale_sharpness() { up::ler_opcoes(); return up::g_nitidez; }
void set_upscale(int modo, float nitidez) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    up::ler_opcoes();
    up::g_modo = modo < 0 ? 0 : modo > 2 ? 2 : modo;
    up::g_nitidez = nitidez < 0 ? 0 : nitidez > 1 ? 1 : nitidez;
}

bool present(uint32_t addr) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!g_dev) return false;
    post_at_present(addr);
    g_dw_last = g_dw_frame.exchange(0);
    // O quadro vai para a fila sem esperar; o blit vem depois na mesma fila, que garante a ordem.
    if (!frame_flush(false)) return false;
#ifdef __ANDROID__
    if (!create_window()) return false; // espera aqui enquanto o app está no fundo
#else
    if (!g_swap && !g_hwnd && !create_window()) return false;
#endif
    if (!g_swap) return false;
    win::pump();
    auto it = g_targets.find(addr);
    if (it == g_targets.end()) return false;
    if (win::take_resized()) {
        vkDeviceWaitIdle(g_dev);
        if (!create_swapchain()) return false;
    }
    if (!g_swap_extent.width || !g_swap_extent.height) return true; // minimizada
    {
        // antes da aquisição: o semáforo de aquisição só pode ser sinalizado de novo depois que a apresentação
        // anterior (que esperava por ele) foi executada
        Timer tm(g_stats.pfence_ns);
        VKC(vkWaitForFences(g_dev, 1, &g_pfence, VK_TRUE, UINT64_MAX)); // apresentação anterior concluída
    }
    tela_gravar();
    uint32_t idx = 0;
    const uint64_t t_acq = now_ns();
#ifdef __ANDROID__
    // Espera com prazo (do Black-Android): uma janela que o Android está levando embora pode nunca devolver
    // imagem, e sem prazo o jogo travava aqui com o lock preso. Sem imagem, o quadro só não aparece.
    VkResult r = vkAcquireNextImageKHR(g_dev, g_swap, 500'000'000ull, g_acquired, VK_NULL_HANDLE, &idx);
    g_stats.acquire_ns += now_ns() - t_acq;
    if (r == VK_TIMEOUT || r == VK_NOT_READY) return true;
    if (r == VK_ERROR_SURFACE_LOST_KHR) { // superfície morta: refaz da janela atual no próximo quadro
        drop_window();
        g_win_gen = ~0u;
        return true;
    }
#else
    VkResult r = vkAcquireNextImageKHR(g_dev, g_swap, UINT64_MAX, g_acquired, VK_NULL_HANDLE, &idx);
    g_stats.acquire_ns += now_ns() - t_acq;
#endif
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        win::mark_resized();
        return true;
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return fail("vkAcquireNextImageKHR", r);
    if (g_pres_ts) {
        uint64_t ts[2] = {};
        if (vkGetQueryPoolResults(g_dev, g_qpool, kQ * kSlots, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
            ts[1] > ts[0])
            g_stats.pres_gpu_ns += (uint64_t)((ts[1] - ts[0]) * g_ts_period);
        g_pres_ts = false;
    }
    VKC(vkResetCommandBuffer(g_pcmd, 0));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VKC(vkBeginCommandBuffer(g_pcmd, &bi));
    if (g_qpool) {
        vkCmdResetQueryPool(g_pcmd, g_qpool, kQ * kSlots, 2);
        vkCmdWriteTimestamp(g_pcmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_qpool, kQ * kSlots);
    }
    g_cur = g_pcmd;
    Image *srcp = &it->second.color;
    if (g_vid_px) {
        const VkDeviceSize bytes = (VkDeviceSize)g_vid_w * g_vid_h * 4;
        bool ok = true;
        if (g_vid_img.w != g_vid_w || g_vid_img.h != g_vid_h) {
            destroy(g_vid_img);
            ok = make_image(g_vid_img, g_vid_w, g_vid_h, kColor, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        }
        if (ok && g_vid_buf.size < bytes) {
            destroy(g_vid_buf);
            ok = make_buffer(g_vid_buf, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, nullptr);
        }
        void *map = nullptr;
        if (ok && vkMapMemory(g_dev, g_vid_buf.mem, 0, bytes, 0, &map) == VK_SUCCESS) {
            std::memcpy(map, g_vid_px, bytes);
            vkUnmapMemory(g_dev, g_vid_buf.mem);
            barrier(g_vid_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy c{};
            c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            c.imageExtent = {g_vid_w, g_vid_h, 1};
            vkCmdCopyBufferToImage(g_pcmd, g_vid_buf.buf, g_vid_img.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
            srcp = &g_vid_img;
        }
        g_vid_px = nullptr;
    }
    Image &src = *srcp;
    Image dst;
    dst.img = g_swap_images[idx];
    dst.fmt = g_swap_fmt;
    // com o render pass, o quadro é montado na g_rp_img (e por desenho, se o render pass da composição existe)
    const bool rp = g_rp_on && g_rp_img.img && idx < g_rp_fbs.size();
    Image &alvo = rp ? g_rp_img : dst;
    g_ovl_fmt = alvo.fmt;
    // A imagem no retângulo da proporção escolhida (gvk::area_de_apresentacao: original, 16:9, 4:3, esticada ou
    // preenchendo com corte); o resto fica preto (por desenho, o clear do render pass da composição).
    int32_t ar[4];
    float corte[4];
    area_de_apresentacao(g_swap_extent.width, g_swap_extent.height, src.w, src.h, ar, corte);
    const int32_t dx = ar[0], dy = ar[1], dw = ar[2], dh = ar[3];
    g_res_mostrada[0] = src.w, g_res_mostrada[1] = src.h, g_res_mostrada[2] = dw, g_res_mostrada[3] = dh;
    VkImageBlit b{};
    b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    auto recorte = [&](uint32_t w, uint32_t h) {
        b.srcOffsets[0] = {(int32_t)std::lround(corte[0] * w), (int32_t)std::lround(corte[1] * h), 0};
        b.srcOffsets[1] = {(int32_t)std::lround(corte[2] * w), (int32_t)std::lround(corte[3] * h), 1};
    };
    recorte(src.w, src.h);
    b.dstOffsets[0] = {dx, dy, 0};
    b.dstOffsets[1] = {dx + dw, dy + dh, 1};
    up::ler_opcoes();
    Image *amp = nullptr;
    // FSR no tamanho em que o trecho mostrado fica 1:1 com a tela (com corte, a imagem inteira é maior que o destino)
    const uint32_t aw = (uint32_t)std::lround(dw / std::max(1e-3f, corte[2] - corte[0])),
                   ah = (uint32_t)std::lround(dh / std::max(1e-3f, corte[3] - corte[1]));
    if (up::g_modo == up::kFsr && srcp == &it->second.color && aw > src.w && ah > src.h) // só ampliando
        amp = up::aplicar(src, aw, ah);
    // Filtro linear (Desativada, ou FSR que não amplia porque a imagem já é maior) vai por blit, não por amostragem
    // no shader: o driver antigo da Adreno 650 (512.502) dava tela preta ao amostrar com filtro linear o alvo
    // alargado da luta (widescreen nativo, 2328 de largura em 2x), e só lá; ponto (Pixel, a saída do FSR) segue por
    // desenho. VITART_COMPOR=desenho força o desenho também no linear (teste).
    static const bool linear_blit = getenv("VITART_COMPOR") && !std::strcmp(getenv("VITART_COMPOR"), "blit");
    const bool ponto = amp || up::g_modo == up::kPixel;
    const bool por_desenho = rp && g_cp_fb && (ponto || !linear_blit);
    {
        static int ultimo = -1;
        const int caminho = por_desenho ? (ponto ? 0 : 1) : 2;
        if (caminho != ultimo)
            ultimo = caminho, vt::logf("vitart: apresentação: %ux%u -> %dx%d (%s) por %s", src.w, src.h, dw, dh,
                                       amp ? "FSR" : ponto ? "pixel" : "linear", por_desenho ? "desenho" : "blit");
    }
    if (!por_desenho) {
        barrier(alvo, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkClearColorValue black{};
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(g_pcmd, alvo.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
    }
    if (por_desenho) {
        // o trecho mostrado (corte) em coordenadas de textura; FSR já no tamanho da tela e o modo pixel: por ponto
        const float uvr[4] = {corte[0], corte[1], corte[2], corte[3]};
        cp_compor(amp ? *amp : src, uvr, ponto, dx, dy, dw, dh);
    } else if (amp) {
        recorte(aw, ah);
        barrier(*amp, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vkCmdBlitImage(g_pcmd, amp->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, alvo.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                       &b, VK_FILTER_NEAREST);
    } else {
        barrier(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vkCmdBlitImage(g_pcmd, src.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, alvo.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b,
                       up::g_modo == up::kPixel ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    }
    const int32_t margin = (int32_t)(g_swap_extent.height / 60);
    overlay_fps(alvo.img, dx + margin, dy + margin);
    overlay_banner(alvo.img, dx, dy, dw, dh);
    overlay_menu(alvo.img, dx, dy, dw, dh);
    if (srcp == &it->second.color) barrier(src, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (rp) tela_copiar(), rp_desenhar(idx); // a imagem montada vai para a tela (já girada, se pré-girada)
    else barrier(dst, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    g_cur = g_cmd;
    if (g_qpool) vkCmdWriteTimestamp(g_pcmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_qpool, kQ * kSlots + 1), g_pres_ts = true;
    VKC(vkEndCommandBuffer(g_pcmd));
    const VkPipelineStageFlags stage = rp ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &g_acquired;
    si.pWaitDstStageMask = &stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &g_pcmd;
    si.signalSemaphoreCount = 1;
    VkSemaphore rendered = idx < g_rendered_img.size() ? g_rendered_img[idx] : g_rendered;
    si.pSignalSemaphores = &rendered;
    VKC(vkResetFences(g_dev, 1, &g_pfence));
    VKC(vkQueueSubmit(g_queue, 1, &si, g_pfence));
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &rendered;
    pi.swapchainCount = 1;
    pi.pSwapchains = &g_swap;
    pi.pImageIndices = &idx;
    const uint64_t t_qp = now_ns();
    const VkResult pr = vkQueuePresentKHR(g_queue, &pi);
    g_stats.qpresent_ns += now_ns() - t_qp;
#ifdef __ANDROID__
    // Sem pré-rotação o Android devolve SUBOPTIMAL em todo quadro (só um aviso: o compositor gira). Refazer a
    // swapchain por isso era um vkDeviceWaitIdle por quadro e prendia o jogo em 30 FPS; o tamanho de verdade
    // chega pelo surfaceChanged do Java.
    if (pr == VK_ERROR_OUT_OF_DATE_KHR) win::mark_resized();
    if (pr == VK_SUBOPTIMAL_KHR && g_rp_on && g_swap_tr != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
        // com pré-rotação o SUBOPTIMAL só vem quando a orientação da tela mudou (girou 180 graus): refaz
        VkSurfaceCapabilitiesKHR c2;
        if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_phys, g_surface, &c2) == VK_SUCCESS && c2.currentTransform != g_swap_tr)
            win::mark_resized();
    }
    if (pr == VK_ERROR_SURFACE_LOST_KHR) {
        drop_window();
        g_win_gen = ~0u;
    }
#else
    if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) win::mark_resized();
#endif
    win::presented();
    static uint32_t presents = 0;
    if (++presents % 300 == 0) save_pcache();
#ifdef __ANDROID__
    if (presents == 600) vt::droid::session_ready(); // ~10 s de jogo: o driver escolhido funciona
#endif
    return true;
}

bool init(bool validation, bool window) {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "vitart";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    const char *layer = "VK_LAYER_KHRONOS_validation";
    if (validation) {
        ici.enabledLayerCount = 1;
        ici.ppEnabledLayerNames = &layer;
    }
#ifdef __ANDROID__
    const char *iext[2] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
#else
    const char *iext[2] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
#endif
    if (window) {
        ici.enabledExtensionCount = 2;
        ici.ppEnabledExtensionNames = iext;
    }
    VKC(vkCreateInstance(&ici, nullptr, &g_inst));
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(g_inst, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(g_inst, &n, devs.data());
    if (!n) {
        g_err = "nenhuma GPU Vulkan";
        return false;
    }
    g_phys = devs[0];
    for (auto d : devs) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) g_phys = d;
    }
    vkGetPhysicalDeviceMemoryProperties(g_phys, &g_memprops);
    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_phys, &qn, nullptr);
    std::vector<VkQueueFamilyProperties> qf(qn);
    vkGetPhysicalDeviceQueueFamilyProperties(g_phys, &qn, qf.data());
    for (uint32_t i = 0; i < qn; i++)
        if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            g_qfam = i;
            break;
        }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = g_qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    VkPhysicalDeviceFeatures feats{};
    {
        // Filtro anisotrópico (VITART_VK_ANISO, padrão 16) nas texturas com mipmap e filtro linear.
        VkPhysicalDeviceFeatures have{};
        vkGetPhysicalDeviceFeatures(g_phys, &have);
        // só usado pelo modo de depuração do vértice; pedir o que a GPU não tem derruba o vkCreateDevice (Mali)
        feats.vertexPipelineStoresAndAtomics = have.vertexPipelineStoresAndAtomics;
        VkPhysicalDeviceProperties pp;
        vkGetPhysicalDeviceProperties(g_phys, &pp);
        const char *e = getenv("VITART_VK_ANISO");
        const float want = e ? (float)std::atof(e) : 16.f;
        if (have.samplerAnisotropy && want > 1.f) {
            feats.samplerAnisotropy = VK_TRUE;
            g_aniso = std::min(want, pp.limits.maxSamplerAnisotropy);
        }
    }
    dci.pEnabledFeatures = &feats;
    const char *dext = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    if (window) {
        dci.enabledExtensionCount = 1;
        dci.ppEnabledExtensionNames = &dext;
    }
    VKC(vkCreateDevice(g_phys, &dci, nullptr, &g_dev));
    vkGetDeviceQueue(g_dev, g_qfam, 0, &g_queue);
    {   // profundidade com stencil que sirva de anexo e de amostra (o GXM lê a profundidade como textura)
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        // D24S8 primeiro na Adreno: o D32S8 ocupa o dobro da GMEM (blocos menores, mais passadas), o stencil dele não
        // é comprimido e o driver da Qualcomm tem erros conhecidos com limpeza de D32F. O Vita usa S8D24, então a
        // precisão é a do original. VITART_DEPTH=32 ou 24 força um dos dois. (mesma regra do porte do GoW)
        VkPhysicalDeviceProperties vp0;
        vkGetPhysicalDeviceProperties(g_phys, &vp0);
        const char *de = getenv("VITART_DEPTH");
        const bool d24 = de && *de ? std::atoi(de) == 24 : vp0.vendorID == 0x5143; // Qualcomm
        const VkFormat ordem[2] = {d24 ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT,
                                   d24 ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_D24_UNORM_S8_UINT};
        for (VkFormat f : ordem) {
            VkFormatProperties fp;
            vkGetPhysicalDeviceFormatProperties(g_phys, f, &fp);
            if ((fp.optimalTilingFeatures & need) == need) {
                kDepth = f;
                break;
            }
        }
        VkPhysicalDeviceProperties pp;
        vkGetPhysicalDeviceProperties(g_phys, &pp);
        const char *carga = "";
#ifdef __ANDROID__
        // o libvulkan.so do APK diz se abriu o driver escolhido (Turnip etc.) ou o do sistema
        if (auto st = (const char *(*)())dlsym(RTLD_DEFAULT, "vitart_vk_driver_status")) carga = st();
#endif
#ifdef __ANDROID__
        // para o lançador (GpuInfo): nome e versão do driver que o Vulkan deu, como o VulkanInfo do DroidDeck
        if (FILE *f = std::fopen("vk_dispositivo.txt", "w")) {
            std::fprintf(f, "device=%s\ndriver_version=%u.%u.%u\nstatus=%s\n", pp.deviceName, VK_VERSION_MAJOR(pp.driverVersion),
                         VK_VERSION_MINOR(pp.driverVersion), VK_VERSION_PATCH(pp.driverVersion), carga);
            std::fclose(f);
        }
#endif
        // o Turnip se apresenta como "Turnip Adreno (TM) ..."; o driver da Qualcomm, só "Adreno (TM) ..."
        g_qcom_blob = pp.vendorID == 0x5143 && std::strncmp(pp.deviceName, "Adreno", 6) == 0;
        vt::logf("vitart: Vulkan em %s (driver 0x%x = %u.%u.%u, API %u.%u.%u), profundidade %s%s%s", pp.deviceName,
                 pp.driverVersion, VK_VERSION_MAJOR(pp.driverVersion), VK_VERSION_MINOR(pp.driverVersion),
                 VK_VERSION_PATCH(pp.driverVersion), VK_VERSION_MAJOR(pp.apiVersion), VK_VERSION_MINOR(pp.apiVersion),
                 VK_VERSION_PATCH(pp.apiVersion), kDepth == VK_FORMAT_D24_UNORM_S8_UINT ? "D24S8" : "D32S8",
                 *carga ? "; " : "", carga);
        { // nome e compilação do driver (Qualcomm "512.530", Turnip "Mesa 25.x"): o que mais ajuda a separar relatos
            uint32_t n = 0;
            vkEnumerateDeviceExtensionProperties(g_phys, nullptr, &n, nullptr);
            std::vector<VkExtensionProperties> ex(n);
            vkEnumerateDeviceExtensionProperties(g_phys, nullptr, &n, ex.data());
            bool tem = pp.apiVersion >= VK_API_VERSION_1_2;
            for (auto &e : ex) tem = tem || !std::strcmp(e.extensionName, "VK_KHR_driver_properties");
            if (tem) {
                VkPhysicalDeviceDriverProperties dp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
                VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
                p2.pNext = &dp;
                vkGetPhysicalDeviceProperties2(g_phys, &p2);
                vt::logf("vitart: driver Vulkan: %s | %s | id %d, conformidade %u.%u.%u.%u, %u extensões", dp.driverName,
                         dp.driverInfo, (int)dp.driverID, dp.conformanceVersion.major, dp.conformanceVersion.minor,
                         dp.conformanceVersion.subminor, dp.conformanceVersion.patch, n);
            } else {
                vt::logf("vitart: driver Vulkan: sem VK_KHR_driver_properties, %u extensões", n);
            }
            VkPhysicalDeviceMemoryProperties mp;
            vkGetPhysicalDeviceMemoryProperties(g_phys, &mp);
            uint64_t local = 0;
            for (uint32_t i = 0; i < mp.memoryHeapCount; i++)
                if (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) local += mp.memoryHeaps[i].size;
            vt::logf("vitart: GPU: %s, id 0x%04x:0x%04x, memória local %llu MB, imagem 2D máx %u, %u heaps",
                     pp.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? "integrada" : "outro tipo", pp.vendorID,
                     pp.deviceID, (unsigned long long)(local >> 20), pp.limits.maxImageDimension2D, mp.memoryHeapCount);
        }
    }
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = g_qfam;
    VKC(vkCreateCommandPool(g_dev, &pci, nullptr, &g_pool));
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = g_pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    for (auto &cb : g_cmds) VKC(vkAllocateCommandBuffers(g_dev, &cai, &cb));
    for (auto &cb : g_upcmds) VKC(vkAllocateCommandBuffers(g_dev, &cai, &cb));
    VKC(vkAllocateCommandBuffers(g_dev, &cai, &g_pcmd));
    g_cur = g_cmd;
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    for (auto &f : g_fences) VKC(vkCreateFence(g_dev, &fci, nullptr, &f));
    VkFenceCreateInfo pfci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    pfci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    VKC(vkCreateFence(g_dev, &pfci, nullptr, &g_pfence));
    {
        VkPhysicalDeviceProperties pp;
        vkGetPhysicalDeviceProperties(g_phys, &pp);
        g_ts_period = pp.limits.timestampPeriod;
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = kQ * kSlots + 2;
        // a fila também tem de ter bits de timestamp (o driver 1.15 da PowerVR do Moto G54 dá timestampValidBits = 0)
        uint32_t nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(g_phys, &nq, nullptr);
        std::vector<VkQueueFamilyProperties> qf(nq);
        vkGetPhysicalDeviceQueueFamilyProperties(g_phys, &nq, qf.data());
        const bool ts_ok = pp.limits.timestampComputeAndGraphics && g_qfam < nq && qf[g_qfam].timestampValidBits > 0;
        if (!ts_ok) vt::logf("vitart: GPU sem timestamps na fila: sem medição de tempo de GPU");
        if (ts_ok && vkCreateQueryPool(g_dev, &qi, nullptr, &g_qpool) != VK_SUCCESS)
            g_qpool = VK_NULL_HANDLE;
        qi.queryCount = kPT * kSlots;
        // no celular sempre (o log de cada sessão já traz o custo de cada passe na GPU do aparelho)
#ifdef __ANDROID__
        const bool tempos_pos = true;
#else
        const bool tempos_pos = getenv("VITART_POST_TEMPOS") != nullptr;
#endif
        if (g_qpool && tempos_pos && vkCreateQueryPool(g_dev, &qi, nullptr, &g_pt_pool) != VK_SUCCESS)
            g_pt_pool = VK_NULL_HANDLE;
    }

    // Passo de render único (cor + profundidade, carregando o conteúdo): serve a todos os alvos.
    VkAttachmentDescription at[2]{};
    at[0].format = kColor;
    at[0].samples = VK_SAMPLE_COUNT_1_BIT;
    at[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    at[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    at[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    at[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    at[0].initialLayout = at[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    at[1] = at[0];
    at[1].format = kDepth;
    at[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    at[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
    at[1].initialLayout = at[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference cref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference dref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp{};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1;
    sp.pColorAttachments = &cref;
    sp.pDepthStencilAttachment = &dref;
    VkRenderPassCreateInfo rci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rci.attachmentCount = 2;
    rci.pAttachments = at;
    rci.subpassCount = 1;
    rci.pSubpasses = &sp;
    VKC(vkCreateRenderPass(g_dev, &rci, nullptr, &g_rp));
    at[1].loadOp = at[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    if (vkCreateRenderPass(g_dev, &rci, nullptr, &g_rp_clear) != VK_SUCCESS) g_rp_clear = VK_NULL_HANDLE;
    at[0].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    if (vkCreateRenderPass(g_dev, &rci, nullptr, &g_rp_clear_dc) != VK_SUCCESS) g_rp_clear_dc = VK_NULL_HANDLE;
    at[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;

    // Layout: set 0 = uniforms do vértice (0) e memória do vldst (1); set 1 = texturas do fragmento;
    // set 2 = uniforms e memória do fragmento.
    VkDescriptorSetLayoutBinding b0[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr}};
    VkDescriptorSetLayoutBinding b1[kTexBindings];
    for (uint32_t i = 0; i < kTexBindings; i++)
        b1[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    VkDescriptorSetLayoutBinding b2[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    // PBR: set 3 = normal map e ORM; set 4 = parâmetros por desenho (vitarecomp/usse/pbr.py).
    VkDescriptorSetLayoutBinding b3[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    VkDescriptorSetLayoutBinding b4[1] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    const VkDescriptorSetLayoutBinding *bs[5] = {b0, b1, b2, b3, b4};
    const uint32_t bn[5] = {2, kTexBindings, 2, 2, 1};
    for (int i = 0; i < 5; i++) {
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = bn[i];
        li.pBindings = bs[i];
        VKC(vkCreateDescriptorSetLayout(g_dev, &li, nullptr, &g_dsl[i]));
    }
    // Limites de descritores: os 5 conjuntos, os 18 samplers do fragmento e os 5 SSBOs dinâmicos são só da
    // variante PBR. Driver Mali antigo dá 4 conjuntos (o Black-Android usa 1 por isso): lá o layout fica com
    // os 3 do jogo e o PBR desliga, em vez de o pipeline layout sair inválido.
    VkPhysicalDeviceProperties lp;
    vkGetPhysicalDeviceProperties(g_phys, &lp);
    const VkPhysicalDeviceLimits &lim = lp.limits;
    g_pbr_ok = lim.maxBoundDescriptorSets >= 5 && lim.maxPerStageDescriptorSamplers >= kTexBindings + 2 &&
               lim.maxPerStageDescriptorSampledImages >= kTexBindings + 2 && lim.maxDescriptorSetStorageBuffersDynamic >= 5;
    vt::logf("vitart: Vulkan: %u conjuntos, %u samplers/estágio, %u SSBOs dinâmicos%s", lim.maxBoundDescriptorSets,
         lim.maxPerStageDescriptorSamplers, lim.maxDescriptorSetStorageBuffersDynamic,
         g_pbr_ok ? "" : " -> sem a variante PBR (o driver não tem descritores para ela)");
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = g_pbr_ok ? 5 : 3;
    pli.pSetLayouts = g_dsl;
    VKC(vkCreatePipelineLayout(g_dev, &pli, nullptr, &g_layout));
    {
        // Cache de pipelines em disco: sem ele cada pipeline compila de novo a cada sessão (engasgos).
        std::vector<char> data;
        // VITART_VK_SEM_CACHE=1 (teste): começa sem o cache do driver, como na primeira abertura depois de instalar
        if (FILE *m = std::fopen(kMarcaCompilando, "rb")) {
            if (std::fscanf(m, "%d", &g_quedas_compilando) != 1) g_quedas_compilando = 0;
            std::fclose(m);
            g_quedas_compilando = std::max(1, g_quedas_compilando + 1);
            vt::logf("vitart: a abertura anterior caiu criando pipelines (%d vez(es) seguidas): cache do driver zerado, %s",
                     g_quedas_compilando, g_quedas_compilando >= 2 ? "sem nenhuma lista" : "sem a lista do APK");
        }
        const bool sem_cache = (getenv("VITART_VK_SEM_CACHE") && *getenv("VITART_VK_SEM_CACHE") == '1') || g_quedas_compilando > 0;
        if (sem_cache && !g_quedas_compilando) vt::logf("vitart: VITART_VK_SEM_CACHE=1: o cache de pipelines do driver é ignorado e regravado");
        if (FILE *f = sem_cache ? nullptr : std::fopen(kPcacheFile, "rb")) {
            std::fseek(f, 0, SEEK_END);
            data.resize((size_t)std::max(0L, std::ftell(f)));
            std::fseek(f, 0, SEEK_SET);
            data.resize(std::fread(data.data(), 1, data.size(), f));
            std::fclose(f);
        }
        VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        ci.initialDataSize = data.size();
        ci.pInitialData = data.empty() ? nullptr : data.data();
        if (vkCreatePipelineCache(g_dev, &ci, nullptr, &g_pcache) != VK_SUCCESS) {
            ci.initialDataSize = 0, ci.pInitialData = nullptr; // arquivo de outro driver: começa vazio
            if (vkCreatePipelineCache(g_dev, &ci, nullptr, &g_pcache) != VK_SUCCESS) g_pcache = VK_NULL_HANDLE;
        }
    }
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sci.maxLod = 0.25f;
    VKC(vkCreateSampler(g_dev, &sci, nullptr, &g_sampler));
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VKC(vkCreateSampler(g_dev, &sci, nullptr, &g_sampler_nearest));
    const uint8_t white[4] = {255, 255, 255, 255};
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(g_phys, &props);
    g_ssbo_align = props.limits.minStorageBufferOffsetAlignment > 16 ? props.limits.minStorageBufferOffsetAlignment : 16;
    {
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        ci.size = kRingSize + kUBWindow; // folga: deslocamento + janela dinâmica cabe no buffer
        ci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                   VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VKC(vkCreateBuffer(g_dev, &ci, nullptr, &g_ring.buf));
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(g_dev, g_ring.buf, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VKC(vkAllocateMemory(g_dev, &ai, nullptr, &g_ring.mem));
        VKC(vkBindBufferMemory(g_dev, g_ring.buf, g_ring.mem, 0));
        g_ring.size = kRingSize + kUBWindow;
        void *p;
        VKC(vkMapMemory(g_dev, g_ring.mem, 0, kRingSize + kUBWindow, 0, &p));
        g_ring_ptr = static_cast<uint8_t *>(p);
    }
    {
        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 5};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 3;
        dpi.poolSizeCount = 1;
        dpi.pPoolSizes = &ps;
        for (auto &dp : g_dpools) VKC(vkCreateDescriptorPool(g_dev, &dpi, nullptr, &dp));
        VkDescriptorPoolSize tps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kTexBindings * kTexSets};
        VkDescriptorPoolCreateInfo tpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        tpi.maxSets = kTexSets;
        tpi.poolSizeCount = 1;
        tpi.pPoolSizes = &tps;
        VKC(vkCreateDescriptorPool(g_dev, &tpi, nullptr, &g_tex_pool));
        select_slot(0);
    }
    // A janela nasce na primeira apresentação: as mensagens só chegam à thread que a criou, e quem
    // apresenta é a thread de vídeo, não a que inicializa.
    const uint8_t flat[4] = {128, 128, 255, 255}, none[4] = {255, 204, 0, 0}, zero[4] = {0, 0, 0, 0};
    static const uint8_t white6[24] = {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
                                       255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
    if (!frame_reserve(128) || !upload_texture(g_white, 1, 1, white) || !upload_cube(g_white_cube, 1, 1, white6) || !upload_texture(g_pbr_flat, 1, 1, flat) ||
        !upload_texture(g_pbr_none, 1, 1, none) || !upload_texture(g_zero, 1, 1, zero))
        return false;
    if (!frame_flush(true)) return false;
    pre::comeca(); // pipelines já vistos (deste aparelho e da lista do APK), criados antes do primeiro quadro
    return true;
}

// ------------------------------------------------------------------ iluminação de tela (runtime/vitart/post)
// Pós-processamento no estilo dos jogos atuais, no alvo que vai para a tela ANTES do HUD: oclusão de
// ambiente em duas escalas, profundidade de campo com foco automático, raios de luz da direção da luz do
// jogo, bloom, curva fílmica, color grading, nitidez, aberração cromática e granulação. Onde o HUD
// começa sai do quadro anterior: o índice logo depois do último desenho 3D (teste ou escrita de
// profundidade) naquele alvo. A ordem dos desenhos do jogo é estável; quadros sem nada 3D (menus,
// vídeos) ficam como estão.
struct PostRes {
    Image col, dep, a, b, c, d, focus; // cópias, meia resolução (bloom/AO, cor do DOF/raios) e o foco 1x1
    uint32_t w = 0, h = 0;
};
PostRes g_post;
constexpr uint32_t kPostBindings = 11, kPostPipes = 5;
VkDescriptorSetLayout g_post_dsl = VK_NULL_HANDLE;
VkPipelineLayout g_post_layout = VK_NULL_HANDLE;
VkPipeline g_post_pipe[kPostPipes] = {};
VkDescriptorPool g_post_pool = VK_NULL_HANDLE;
VkDescriptorSet g_post_sets[kSlots] = {};
bool g_post_failed = false;
bool g_post_bypass = false; // comparação com e sem (VITART_PBR_AB)
uint32_t g_main_addr = 0, g_main_idx = 0, g_hud_at = UINT32_MAX;
int g_last3d = -1;
bool g_post_done = false, g_post_s2v_ok = false;
float g_post_s2v[16];
float g_post_s2v_dep[16]; // a matriz da passada cuja profundidade foi guardada
float g_post_sun[3] = {0, 0, 0}, g_post_sun_col[3] = {0, 0, 0}; // luz do último desenho com PBR (câmera)
bool g_post_sun_ok = false;
uint32_t g_post_frames = 0;
uint32_t g_post_runs = 0, g_post_nomat = 0, g_post_nohud = 0;
// O jogo desenha a cena em várias passadas (cenas do GXM) no mesmo alvo, e cada uma limpa a profundidade:
// quando o pós roda, a profundidade do mundo já foi apagada. Antes de cada limpeza no alvo da cena, a
// profundidade é copiada se aquela passada teve mais desenhos 3D que a cópia guardada.
uint32_t g_scene3d = 0, g_dep_best = 0;
uint32_t g_dbg_saves = 0, g_dbg_cur = 0, g_dbg_saved = 0, g_dbg_none = 0, g_dbg_begin = 0;
bool g_post_dep_ok = false;
Buffer g_focus_rb;          // leitura do foco (diagnóstico)
float g_focus_vals[8] = {}; // foco, alvo, -, -, luz x, y (0..1), peso, brilho do céu
float *g_focus_vals_cpu = nullptr;

struct PostPush {
    float s2v[16];
    float p[12][4];
};
static_assert(sizeof(PostPush) == 256, "push constants do pós");

bool post_init() {
    if (g_post_layout) return true;
    if (g_post_failed) return false;
    g_post_failed = true;
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(g_phys, &props);
    if (props.limits.maxPushConstantsSize < sizeof(PostPush)) {
        g_err = "pós-processamento desligado: a GPU aceita menos de 256 bytes de push constants";
        return false;
    }
    VkDescriptorSetLayoutBinding b[kPostBindings]{};
    const bool sampled[kPostBindings] = {true, true, false, false, true, false, false, false, true, true, false};
    for (uint32_t i = 0; i < kPostBindings; i++) {
        b[i].binding = i;
        b[i].descriptorType = sampled[i] ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = kPostBindings;
    dl.pBindings = b;
    VKC(vkCreateDescriptorSetLayout(g_dev, &dl, nullptr, &g_post_dsl));
    VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PostPush)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &g_post_dsl;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &pr;
    VKC(vkCreatePipelineLayout(g_dev, &pl, nullptr, &g_post_layout));
    const uint32_t *code[kPostPipes] = {kPost_prep, kPost_blur, kPost_focus, kPost_shafts, kPost_final};
    const size_t size[kPostPipes] = {sizeof kPost_prep, sizeof kPost_blur, sizeof kPost_focus, sizeof kPost_shafts,
                                     sizeof kPost_final};
    for (uint32_t i = 0; i < kPostPipes; i++) {
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = size[i];
        mi.pCode = code[i];
        VkShaderModule m;
        VKC(vkCreateShaderModule(g_dev, &mi, nullptr, &m));
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = m;
        ci.stage.pName = "main";
        ci.layout = g_post_layout;
        const VkResult r = vkCreateComputePipelines(g_dev, g_pcache, 1, &ci, nullptr, &g_post_pipe[i]);
        vkDestroyShaderModule(g_dev, m, nullptr);
        if (r != VK_SUCCESS) return fail("pipeline do pós-processamento", r);
    }
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 5 * kSlots},
                                  {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 6 * kSlots}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = kSlots;
    dp.poolSizeCount = 2;
    dp.pPoolSizes = ps;
    VKC(vkCreateDescriptorPool(g_dev, &dp, nullptr, &g_post_pool));
    VkDescriptorSetLayout ls[kSlots];
    for (auto &l : ls) l = g_post_dsl;
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = g_post_pool;
    da.descriptorSetCount = kSlots;
    da.pSetLayouts = ls;
    VKC(vkAllocateDescriptorSets(g_dev, &da, g_post_sets));
    g_post_failed = false;
    return true;
}

bool post_resources(uint32_t w, uint32_t h) {
    if (g_post.w == w && g_post.h == h) return true;
    vkDeviceWaitIdle(g_dev); // as imagens antigas podem estar em uso no outro quadro em voo
    for (Image *im : {&g_post.col, &g_post.dep, &g_post.a, &g_post.b, &g_post.c, &g_post.d, &g_post.focus}) destroy(*im);
    g_post.w = g_post.h = 0;
    const uint32_t hw = (w + 1) / 2, hh = (h + 1) / 2;
    const VkImageUsageFlags half = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const VkFormat f16 = VK_FORMAT_R16G16B16A16_SFLOAT;
    if (!make_image(g_post.col, w, h, kColor, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        !make_image(g_post.dep, w, h, kDepth, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        !make_image(g_post.a, hw, hh, f16, half) || !make_image(g_post.b, hw, hh, f16, half) ||
        !make_image(g_post.c, hw, hh, f16, half) || !make_image(g_post.d, hw, hh, f16, half) ||
        !make_image(g_post.focus, 2, 1, f16, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
        return false;
    // foco começa em 0 (o primeiro quadro pega o valor medido direto)
    barrier(g_post.focus, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue zero{};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(g_cmd, g_post.focus.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
    g_post.w = w, g_post.h = h;
    return true;
}

void compute_barrier() {
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(g_cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0,
                         nullptr, 0, nullptr);
}

void post_save_depth(uint32_t addr, Image &dep) {
    if (addr != g_main_addr) return;
    g_dbg_begin++;
    const uint32_t n = g_scene3d;
    g_scene3d = 0;
    if (!n || n <= g_dep_best || !g_post_s2v_ok) return;
    end_pass();
    if (!post_resources(dep.w, dep.h)) return;
    barrier(dep, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    barrier(g_post.dep, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy c{};
    c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    c.extent = {dep.w, dep.h, 1};
    vkCmdCopyImage(g_cmd, dep.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_post.dep.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &c);
    barrier(dep, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    barrier(g_post.dep, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    std::memcpy(g_post_s2v_dep, g_post_s2v, sizeof g_post_s2v);
    g_dep_best = n, g_post_dep_ok = true;
    g_dbg_saves++;
}

bool invert4x4(const float *m, float *inv) {
    float t[16];
    t[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    t[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    t[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    t[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    t[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    t[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    t[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    t[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    t[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    t[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    t[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    t[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    t[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    t[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    t[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    t[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const float det = m[0] * t[0] + m[1] * t[4] + m[2] * t[8] + m[3] * t[12];
    if (std::fabs(det) < 1e-30f) return false;
    for (int i = 0; i < 16; i++) inv[i] = t[i] / det;
    return true;
}

// Aplica o pós-processamento no alvo (gravado no quadro atual). Marca o quadro como feito mesmo se não
// houver o que fazer, para não tentar de novo.
void run_post(Target &t) {
    g_post_done = true;
    const vt::pbr::Config &cfg = vt::pbr::config();
    static const bool env_off = getenv("VITART_POST") && *getenv("VITART_POST") == '0';
    if (!g_post_s2v_ok) g_post_nomat++;
    static const bool env_on = getenv("VITART_POST") && *getenv("VITART_POST") == '1';
    if (env_off || g_post_bypass || !(cfg.post || env_on) || !g_post_s2v_ok || !post_init()) return;
    g_post_runs++;
    if (!frame_begin()) return;
    const uint32_t w = t.color.w, h = t.color.h;
    end_pass();
    if (!post_resources(w, h)) return;
    const bool marca = g_qpool && !g_postmark[g_fi];
    if (marca) vkCmdWriteTimestamp(g_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_qpool, kQ * g_fi + 2);
    if (marca) pt_marca(6); // começo (o rótulo da primeira marca não conta)
    // Cor e profundidade do alvo, sem cópia quando dá: em GPU de blocos (Mali, Adreno) o que esquenta é a banda, e a
    // 4x com a tela larga cada cópia inteira são ~80 MB por quadro. Sem nitidez nem aberração o passe final só lê o
    // próprio pixel, então lê e grava o alvo no lugar (os passes de antes só leem). A profundidade da passada atual é
    // amostrada no próprio alvo. VITART_POST_COPIA=1 volta às cópias (comparação).
    // (=alterna: um quadro com cópias e o outro sem, para comparar quadros vizinhos de uma cena parada)
    static const char *copia_env = getenv("VITART_POST_COPIA");
    const bool copia = copia_env && (std::strcmp(copia_env, "alterna") || (g_post_frames & 1));
    const bool cor_no_lugar = !copia && cfg.sharpen < 0.001f && cfg.chroma <= 0.f;
    const bool dep_atual = g_scene3d && g_scene3d > g_dep_best, dep_direta = !copia && dep_atual;
    flush_clear(t);
    VkImageCopy c{};
    c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.extent = {w, h, 1};
    if (!cor_no_lugar) {
        barrier(t.color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        barrier(g_post.col, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdCopyImage(g_cmd, t.color.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_post.col.img,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    }
    // profundidade: a da passada atual, se ela teve 3D e é a maior; senão a guardada antes de uma limpeza
    if (dep_atual) {
        g_dbg_cur++;
        if (!dep_direta) {
            barrier(t.depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            barrier(g_post.dep, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            vkCmdCopyImage(g_cmd, t.depth.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_post.dep.img,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        }
    } else if (g_post_dep_ok) {
        g_dbg_saved++;
        std::memcpy(g_post_s2v, g_post_s2v_dep, sizeof g_post_s2v);
    } else {
        g_dbg_none++;
    }
    if (!cor_no_lugar) barrier(g_post.col, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (!dep_direta) barrier(g_post.dep, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier(t.depth, dep_direta ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    barrier(t.color, VK_IMAGE_LAYOUT_GENERAL);
    for (Image *im : {&g_post.a, &g_post.b, &g_post.c, &g_post.d, &g_post.focus}) barrier(*im, VK_IMAGE_LAYOUT_GENERAL);

    VkDescriptorSet set = g_post_sets[g_fi];
    const VkImageLayout G = VK_IMAGE_LAYOUT_GENERAL, R = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorImageInfo ii[kPostBindings] = {
        cor_no_lugar ? VkDescriptorImageInfo{g_sampler, t.color.view, G} : VkDescriptorImageInfo{g_sampler, g_post.col.view, R},
        dep_direta ? VkDescriptorImageInfo{g_sampler_nearest, t.depth.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL}
                   : VkDescriptorImageInfo{g_sampler_nearest, g_post.dep.view, R},
        {VK_NULL_HANDLE, g_post.a.view, G},
        {VK_NULL_HANDLE, g_post.b.view, G},    {g_sampler, g_post.a.view, G},           {VK_NULL_HANDLE, t.color.view, G},
        {VK_NULL_HANDLE, g_post.c.view, G},    {VK_NULL_HANDLE, g_post.d.view, G},      {g_sampler, g_post.c.view, G},
        {g_sampler, g_post.d.view, G},         {VK_NULL_HANDLE, g_post.focus.view, G},
    };
    VkWriteDescriptorSet wr[kPostBindings]{};
    for (uint32_t i = 0; i < kPostBindings; i++) {
        wr[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr[i].dstSet = set;
        wr[i].dstBinding = i;
        wr[i].descriptorCount = 1;
        wr[i].descriptorType = ii[i].sampler ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        wr[i].pImageInfo = &ii[i];
    }
    vkUpdateDescriptorSets(g_dev, kPostBindings, wr, 0, nullptr);

    // foco: pixels por unidade do jogo a 1 unidade de distância, medido na própria matriz
    auto view = [&](float x, float y, float z, float o[3]) {
        float v[4];
        for (int r = 0; r < 4; r++) v[r] = g_post_s2v[r] * x + g_post_s2v[4 + r] * y + g_post_s2v[8 + r] * z + g_post_s2v[12 + r];
        for (int k = 0; k < 3; k++) o[k] = v[k] / (std::fabs(v[3]) > 1e-12f ? v[3] : 1e-12f);
    };
    float q0[3], q1[3];
    view(w * 0.5f, h * 0.5f, 0.5f, q0);
    view(w * 0.5f + 1.f, h * 0.5f, 0.5f, q1);
    const float upp = std::sqrt((q1[0] - q0[0]) * (q1[0] - q0[0]) + (q1[1] - q0[1]) * (q1[1] - q0[1]) + (q1[2] - q0[2]) * (q1[2] - q0[2]));
    const float focal = upp > 1e-9f ? std::fabs(q0[2]) / upp : 0.f;

    // fonte dos raios de luz: a parte mais clara do céu visível (medida na GPU, post_focus.comp, lida com
    // um ou dois quadros de atraso) suavizada aqui; sem céu claro na tela, sem raios
    float sun_px[2] = {0, 0};
    bool sun_vis = false;
    {
        static float sx = 0.5f, sy = 0.3f, sw = 0.f;
        const float wx = g_focus_vals[4], wy = g_focus_vals[5], ww = g_focus_vals[6];
        const bool ok = std::isfinite(wx) && std::isfinite(wy) && ww > 0.02f;
        if (ok) sx += (wx - sx) * 0.1f, sy += (wy - sy) * 0.1f;
        sw += ((ok ? 1.f : 0.f) - sw) * 0.05f; // aparece e some devagar
        sun_px[0] = sx * w, sun_px[1] = sy * h;
        sun_vis = sw > 0.05f;
        g_post_sun_col[0] = sw, g_post_sun_col[1] = sw * 0.96f, g_post_sun_col[2] = sw * 0.88f; // tom quente, com a força do fade
    }
    PostPush pp{};
    std::memcpy(pp.s2v, g_post_s2v, sizeof pp.s2v);
    const float hw = (float)((w + 1) / 2), hh = (float)((h + 1) / 2), rs = (float)scale_now();
    auto set4 = [&](int i, float a, float b, float c2, float d) { pp.p[i][0] = a, pp.p[i][1] = b, pp.p[i][2] = c2, pp.p[i][3] = d; };
    set4(0, focal, cfg.ssao_radius, focal > 0 ? cfg.ssao : 0.f, cfg.bloom_threshold);
    set4(1, cfg.bloom, cfg.exposure, cfg.tonemap, cfg.saturation);
    set4(2, cfg.vignette, (float)w, (float)h, 0.f);
    set4(3, hw, hh, (float)(g_post_frames++ & 63), 1.5f * rs);
    set4(4, focal > 0 ? cfg.dof : 0.f, cfg.dof_range, cfg.dof_near ? 1.f : 0.f, 1.25f * rs);
    set4(5, sun_px[0], sun_px[1], cfg.shafts, 0.965f);
    set4(6, g_post_sun_col[0], g_post_sun_col[1], g_post_sun_col[2], sun_vis ? 1.f : 0.f);
    set4(7, cfg.grain, cfg.chroma, cfg.sharpen, cfg.focus_speed);
    set4(8, cfg.lift[0], cfg.lift[1], cfg.lift[2], cfg.grade);
    set4(9, cfg.gain[0], cfg.gain[1], cfg.gain[2], cfg.contrast);
    // foco suavizado na CPU a partir do alvo medido pela GPU (lido com um ou dois quadros de atraso)
    static float focus_s = 0.f;
    g_focus_vals_cpu = &focus_s;
    {
        const float tgt = g_focus_vals[1];
        if (std::isfinite(tgt) && tgt > 0.f) focus_s = focus_s <= 0.f ? tgt : focus_s + (tgt - focus_s) * std::clamp(cfg.focus_speed, 0.001f, 1.f);
    }
    static const int env_dbg = getenv("VITART_POST_DEBUG") ? std::atoi(getenv("VITART_POST_DEBUG")) : -1;
    // VITART_POST_SEM=contorno|dof (medição): tira um efeito para ver quanto ele custa
    static const char *sem = getenv("VITART_POST_SEM") ? getenv("VITART_POST_SEM") : "";
    set4(10, cfg.post_split ? 1.f : 0.f, (float)(env_dbg >= 0 ? env_dbg : cfg.post_debug), focus_s,
         vt::pbr::contorno() && !std::strstr(sem, "contorno") ? 0.8f : 0.f);
    if (std::strstr(sem, "dof")) pp.p[4][0] = 0.f;
    vkCmdBindDescriptorSets(g_cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_post_layout, 0, 1, &set, 0, nullptr);
    auto run = [&](int pipe, uint32_t gw, uint32_t gh) {
        vkCmdBindPipeline(g_cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_post_pipe[pipe]);
        vkCmdPushConstants(g_cmd, g_post_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pp, &pp);
        vkCmdDispatch(g_cmd, (gw + 7) / 8, (gh + 7) / 8, 1);
        compute_barrier();
        if (marca) pt_marca(pipe);
    };
    // só os passes cujo resultado o final usa (p11): raios de luz, bloom/oclusão, cor desfocada do DOF e o céu
    const bool raios = cfg.shafts > 0 && sun_vis, usaA = cfg.bloom > 0 || pp.p[0][2] > 0, usaC = pp.p[4][0] > 0 || raios;
    set4(11, raios ? 1.f : 0.f, usaA ? 1.f : 0.f, usaC ? 1.f : 0.f, cfg.shafts > 0 ? 1.f : 0.f);
    // Só o DOF (o desfoque do SFxT, sem bloom, oclusão nem raios): a cor desfocada em 1/4 da resolução, com metade do
    // passo em texels (o mesmo raio na tela). É o fundo já borrado, a diferença não aparece, e o prep e os dois
    // desfoques caem para 1/4 dos pixels: no Adreno 650 em 2x eram 2,9 ms dos 18 do quadro. VITART_DOF_MEIO=1 volta
    // à meia resolução (comparação).
    static const bool dof_meio = getenv("VITART_DOF_MEIO") && *getenv("VITART_DOF_MEIO") == '1';
    uint32_t gw2 = (uint32_t)hw, gh2 = (uint32_t)hh;
    if (usaC && !usaA && !raios && !dof_meio) {
        gw2 = (w + 3) / 4, gh2 = (h + 3) / 4;
        pp.p[3][0] = (float)gw2, pp.p[3][1] = (float)gh2;
        pp.p[4][3] = 0.625f * rs;
    }
    if (marca) pt_marca(5); // cópias e barreiras até aqui
    // bloom, AO, cor e céu: o post_prep só grava uA (p11.y) e uC (p11.z) e o final só lê esses (e o uD dos raios);
    // só com o contorno ligado (o SFxT) ele calculava a meia resolução inteira sem gravar nada
    if (usaA || usaC || raios) run(0, gw2, gh2);
    if (usaA || usaC) {
        // post_blur.comp: grupos de 64 pixels seguidos na direção do desfoque (a faixa vai para a memória compartilhada)
        auto blur = [&](bool vert) {
            pp.p[2][3] = vert ? 1.f : 0.f;
            vkCmdBindPipeline(g_cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_post_pipe[1]);
            vkCmdPushConstants(g_cmd, g_post_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pp, &pp);
            const uint32_t w2 = gw2, h2 = gh2;
            vkCmdDispatch(g_cmd, vert ? w2 : (w2 + 63) / 64, vert ? (h2 + 63) / 64 : h2, 1);
            compute_barrier();
            if (marca) pt_marca(1);
        };
        blur(false); // horizontal
        blur(true);  // vertical
    }
    if (cfg.dof > 0 || cfg.shafts > 0) {
        vkCmdBindPipeline(g_cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_post_pipe[2]);
        vkCmdPushConstants(g_cmd, g_post_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pp, &pp);
        vkCmdDispatch(g_cmd, 1, 1, 1); // foco automático
        compute_barrier();
        if (marca) pt_marca(2);
        // valores do quadro anterior (o buffer já foi escrito e a GPU terminou aquele quadro) e cópia nova
        if (g_focus_rb.buf) {
            void *m = nullptr;
            if (vkMapMemory(g_dev, g_focus_rb.mem, 0, 16, 0, &m) == VK_SUCCESS) {
                const uint16_t *hv = static_cast<const uint16_t *>(m);
                for (int i = 0; i < 8; i++) {
                    const uint32_t hb = hv[i], sgn = (hb >> 15) & 1, ex = (hb >> 10) & 31, mt = hb & 1023;
                    float v = ex == 0 ? std::ldexp((float)mt, -24) : ex == 31 ? INFINITY : std::ldexp((float)(mt | 1024), (int)ex - 25);
                    g_focus_vals[i] = sgn ? -v : v;
                }
                vkUnmapMemory(g_dev, g_focus_rb.mem);
            }
        } else {
            make_buffer(g_focus_rb, 64, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nullptr);
        }
        if (g_focus_rb.buf) {
            VkBufferImageCopy bc{};
            bc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            bc.imageExtent = {2, 1, 1};
            vkCmdCopyImageToBuffer(g_cmd, g_post.focus.img, VK_IMAGE_LAYOUT_GENERAL, g_focus_rb.buf, 1, &bc);
            compute_barrier();
        }
    }
    if (raios) run(3, (uint32_t)hw, (uint32_t)hh); // raios de luz (sem eles o final não lê o uD)
    run(4, w, h);                                  // final
    barrier(t.color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (dep_direta) barrier(t.depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    t.cver++;
    if (marca) vkCmdWriteTimestamp(g_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_qpool, kQ * g_fi + 3), g_postmark[g_fi] = true;
}

// O jogo desenha a cena 3D num alvo próprio e depois compõe na tela (com o HUD por cima). O pós vai no
// alvo da CENA (o de mais desenhos 3D no quadro anterior), assim que ela está completa (todos os desenhos
// 3D que ela teve no quadro anterior já passaram): no primeiro desenho 2D nela, no primeiro desenho que a
// lê como textura (a composição) ou no present.
struct TgtCount {
    uint32_t n = 0, n3d = 0, nw = 0; // desenhos, com teste de profundidade, que gravam profundidade
    int last3d = -1;
};
std::unordered_map<uint32_t, TgtCount> g_tgt_count;
uint32_t g_prev_nw = 0;
uint32_t g_present_count_vk = 0; // presents vistos aqui (diagnóstico VITART_POST_SEQ) // desenhos que gravaram profundidade na cena do quadro anterior

void post_before_draw(const Draw &d, Target &t) {
    // pós desligado (o padrão): nada é contado nem copiado, o renderizador fica como o original
    static const bool env_on = getenv("VITART_POST") && *getenv("VITART_POST") == '1';
    if (!vt::pbr::config().post && !env_on) return;
    // o jogo limpa a profundidade com um desenho de tela cheia (teste ALWAYS gravando): guarda antes
    if (d.target_addr == g_main_addr && d.depth_write && d.depth_func == 7) post_save_depth(d.target_addr, t.depth);
    TgtCount &tc = g_tgt_count[d.target_addr];
    const bool is3d = d.depth_func != 7 || d.depth_write;
    const uint32_t idx = tc.n++;
    // VITART_POST_SEQ=<quadro> (diagnóstico): a sequência de desenhos desse quadro (alvo, 3D, projeção, lê o principal)
    if (static const uint32_t sq = getenv("VITART_POST_SEQ") ? (uint32_t)std::atoi(getenv("VITART_POST_SEQ")) : 0; sq && g_present_count_vk == sq) {
        bool le = false;
        for (const Texture &tx : d.textures) le |= tx.target_addr == g_main_addr && g_main_addr;
        vt::logf("vitart: seq %08x #%u 3d %d prof %u grava %d proj %d le_principal %d nw %u/%u feito %d", d.target_addr, idx, (int)is3d,
                 d.depth_func, (int)d.depth_write, (int)d.view_inv_ok, (int)le, tc.nw, g_prev_nw, (int)g_post_done);
    }
    if (is3d) tc.last3d = (int)idx, tc.n3d++;
    if (d.depth_write) tc.nw++;
    if (d.depth_write && d.target_addr == g_main_addr) g_scene3d++;
    if (g_post_done || g_hud_at == UINT32_MAX || !g_main_addr) return;
    if (d.target_addr == g_main_addr) {
        if (!is3d && idx >= g_hud_at) run_post(t);
        // HUD com teste de profundidade (o da luta do SFxT, ortográfico): o primeiro desenho sem projeção em perspectiva
        // depois de a cena ter (quase) todos os desenhos 3D do quadro anterior
        else if (!d.view_inv_ok && g_prev_nw && tc.nw * 10 >= g_prev_nw * 9) run_post(t);
        return;
    }
    // lê a cena como textura depois de ela estar completa: composição
    for (const Texture &tx : d.textures)
        if (tx.target_addr == g_main_addr && !tx.depth) {
            auto s = g_tgt_count.find(g_main_addr);
            auto it = g_targets.find(g_main_addr);
            // a cena já está (quase) completa: o mesmo número de desenhos do quadro anterior, ou 90% dos que gravaram
            // profundidade (no SFxT a contagem varia de um quadro para outro e a composição vinha antes do índice)
            if (s != g_tgt_count.end() && it != g_targets.end() &&
                (s->second.n >= g_hud_at || (g_prev_nw && s->second.nw * 10 >= g_prev_nw * 9)))
                run_post(it->second);
            return;
        }
}

void set_post_bypass(bool on) { g_post_bypass = on; }
void post_focus_values(float out[4]) {
    std::memcpy(out, g_focus_vals, 4 * sizeof(float));
    out[2] = g_focus_vals[4], out[3] = g_focus_vals[6];
    out[0] = g_focus_vals_cpu ? *g_focus_vals_cpu : -1.f; // o foco usado (suavizado na CPU)
}
void post_stats(uint32_t out[6]) {
    out[0] = g_post_runs, out[1] = g_post_nomat, out[2] = g_post_nohud, out[3] = g_main_addr, out[4] = (uint32_t)g_last3d,
    out[5] = g_hud_at;
    out[2] = g_dbg_begin * 1000000u + g_dbg_saves * 10000u + g_dbg_cur * 100u + (g_dbg_saved ? 1 : 0) + (g_dbg_none ? 2 : 0);
    g_dbg_begin = g_dbg_saves = g_dbg_cur = g_dbg_saved = g_dbg_none = 0;
    g_post_runs = g_post_nomat = g_post_nohud = 0;
}

// No present: a cena que não foi lida nem recebeu desenho 2D (apresentada direto) recebe o pós aqui;
// depois escolhe a cena do próximo quadro.
void post_at_present(uint32_t addr) {
    g_present_count_vk++;
    if (static const bool dg = getenv("VITART_POST_DIAG") != nullptr; dg && g_present_count_vk % 120 == 0) {
        auto s = g_tgt_count.find(g_main_addr);
        vt::logf("vitart: pós diag present %u: alvo 0x%08x, principal 0x%08x nw %u, feito %d, s2v %d, alvos %u", g_present_count_vk, addr,
                 g_main_addr, s != g_tgt_count.end() ? s->second.nw : 0, (int)g_post_done, (int)g_post_s2v_ok, (unsigned)g_tgt_count.size());
    }
    // no SFxT a composição (quem lê a cena e recebe o HUD) vem DEPOIS do present, e todo desenho da cena é 3D: o pós roda
    // aqui, na cena principal, sempre que ela recebeu desenhos que gravam profundidade e ele ainda não rodou
    if (!g_post_done && g_main_addr) {
        auto it = g_targets.find(g_main_addr);
        auto s = g_tgt_count.find(g_main_addr);
        if (it != g_targets.end() && s != g_tgt_count.end() && s->second.nw) run_post(it->second);
    }
    uint32_t best = 0, best_n = 0;
    int best_last = -1;
    // a cena é o alvo com mais desenhos que GRAVAM profundidade (o mundo); efeitos 3D (partículas) só
    // testam e podem ir para outro alvo
    for (auto &[a, c] : g_tgt_count)
        if (c.nw > best_n) best = a, best_n = c.nw, best_last = c.last3d;
    if (!best_n) g_post_nohud++;
    g_main_addr = best;
    g_prev_nw = best_n;
    g_hud_at = best_n ? (uint32_t)best_last + 1 : UINT32_MAX;
    g_last3d = best_last;
    g_tgt_count.clear();
    g_post_done = false, g_post_s2v_ok = false, g_post_sun_ok = false;
    g_scene3d = 0, g_dep_best = 0, g_post_dep_ok = false;
}

bool draw(const Draw &d) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!d.vs || !d.fs || !d.index_count || !d.vertex_count || !d.target_w || !d.target_h) return true;
    VkShaderModule vs = module(d.vs, d.vs_size), fs = module(d.fs, d.fs_size);
    if (!vs || !fs) {
        g_err = "módulo de shader recusado";
        return false;
    }
    VkPipeline pipe = pipeline(d, vs, fs);
    if (!pipe) {
        g_err = "pipeline recusado";
        return false;
    }
    const bool raw = !d.raw_attrs.empty();
    const uint32_t na = raw ? (uint32_t)std::min<size_t>(d.raw_streams.size(), 16) : (d.attr_count < 16 ? d.attr_count : 16);
    VkDeviceSize vbytes = 0;
    if (raw)
        for (const VertexStream &st : d.raw_streams) vbytes += st.size + 16;
    else
        vbytes = (VkDeviceSize)na * d.vertex_count * 16;
    VkDeviceSize need = vbytes + (VkDeviceSize)d.index_count * (d.index_data ? d.index_size : 4) + 8 + d.vert_uniforms_size +
                        d.frag_uniforms_size + d.vert_mem_size + d.frag_mem_size + g_ssbo_align * 4 + 64 * 1024;
    std::vector<uint64_t> keys(d.textures.size());
    for (size_t i = 0; i < d.textures.size(); i++) {
        const Texture &t = d.textures[i];
        if (t.target_addr || !t.rgba) continue;
        const size_t faces = t.cube ? 6 : 1;
        keys[i] = t.key ? t.key : fnv(t.rgba, (size_t)t.width * t.height * 4 * faces, fnv(&t.width, 8));
        const VkDeviceSize tb = (VkDeviceSize)(t.cube ? t.width : (t.width + 15) & ~15u) * t.height * 4 * faces;
        if (!g_textures.count(keys[i]) && (t.cube || tb <= kTexturaGrande)) need += tb + 64; // as grandes não usam o anel
    }
    if (d.pbr) {
        need += sizeof d.pbr_params + g_ssbo_align;
        for (const Texture &t : d.pbr_maps)
            if (t.rgba && t.key && !g_textures.count(t.key) && (VkDeviceSize)((t.width + 15) & ~15u) * t.height * 4 <= kTexturaGrande)
                need += (VkDeviceSize)((t.width + 15) & ~15u) * t.height * 4 + 64;
    }
    if (!frame_reserve(need)) return false;
    Target *tgt;
    if (!get_target(d.target_addr, d.target_w, d.target_h, tgt)) return false;
    if (d.depth_addr && d.target_addr && d.depth_write && d.depth_func != 7)
        g_depth_owner[d.depth_addr] = d.target_addr;
    if (d.target_addr == 0xa0978000u && !d.textures.empty() && d.textures[0].depth) {
        static int do_log = 0;
        if (do_log < 4) {
            do_log++;
            auto it_o = g_depth_owner.find(d.textures[0].target_addr);
            vt::logf("ngsp dof_depth t=0x%08x owner=0x%08x d_addr=0x%08x",
                     d.textures[0].target_addr, it_o != g_depth_owner.end() ? it_o->second : 0u, d.depth_addr);
        }
    }
    post_before_draw(d, *tgt);
    if (d.depth_write) g_dw_frame++;

    // Texturas: imagens enviadas (cache por conteúdo) ou cópia de um alvo deste quadro.
    VkDescriptorImageInfo img_info[kTexBindings];
    for (uint32_t k = 0; k < kTexBindings; k++)
        img_info[k] = {g_sampler, (d.fs_cube_mask >> k & 1) ? g_white_cube.cube_view : g_white.view,
                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    for (size_t ti = 0; ti < d.textures.size(); ti++) {
        const Texture &t = d.textures[ti];
        if (t.binding >= kTexBindings) continue;
        // Profundidade sempre por ponto (D32 não garante filtro linear).
        static const char *smp_dbg = getenv("VITART_VK_SAMPLER"); // depuração: "depthlinear" ou "nearest"
        img_info[t.binding].sampler = t.depth ? g_sampler_nearest : sampler_for(t);
        if (smp_dbg && !strcmp(smp_dbg, "depthlinear")) img_info[t.binding].sampler = sampler_for(t);
        if (smp_dbg && !strcmp(smp_dbg, "nearest")) img_info[t.binding].sampler = g_sampler_nearest;
        if (d.fs_cube_mask >> t.binding & 1 && !t.cube) continue; // o shader quer cubo: fica o branco
        if (t.target_addr) {
            uint32_t owner = t.target_addr;
            if (t.depth) {
                auto o = g_depth_owner.find(t.target_addr);
                if (o == g_depth_owner.end()) continue;
                owner = o->second;
            } else {
                owner = find_target_owner(t.target_addr);
                if (!owner) continue;
            }
            auto it = g_targets.find(owner);
            if (it == g_targets.end()) continue;
            Target &tg = it->second;
            const bool sub_rect = !t.depth && (t.target_addr != owner || (t.width && t.width < tg.gw) || (t.height && t.height < tg.gh));
            if (sub_rect) {
                const uint32_t pitch = tg.gw * 4u;
                const uint32_t off = t.target_addr - owner;
                const uint32_t gx = (off % pitch) / 4u;
                const uint32_t gy = off / pitch;
                const uint32_t gw = t.width ? t.width : (tg.gw - gx);
                const uint32_t gh = t.height ? t.height : (tg.gh - gy);
                const uint32_t sx = (uint32_t)((uint64_t)gx * tg.color.w / tg.gw);
                const uint32_t sy = (uint32_t)((uint64_t)gy * tg.color.h / tg.gh);
                const uint32_t sw = (uint32_t)((uint64_t)gw * tg.color.w / tg.gw);
                const uint32_t sh = (uint32_t)((uint64_t)gh * tg.color.h / tg.gh);
                Snap &sn = g_snaps[{t.target_addr, 3}];
                if (sn.im.img && sn.ver == tg.cver && sn.im.w == sw && sn.im.h == sh) {
                    img_info[t.binding].imageView = sn.im.view;
                    continue;
                }
                if (!copiar_snap_rect(sn, tg.color, sx, sy, sw, sh, tg.cver)) continue;
                img_info[t.binding].imageView = sn.im.view;
                continue;
            }
            if (t.depth && !(owner == d.target_addr && !d.depth_addr)) flush_clear(it->second);
            // lendo o alvo em que desenha: cópia de quando a cena (ou o quadro) começou a ler, não a cada desenho
            const bool proprio = !t.depth && it->first == d.target_addr;
            Image &src = t.depth ? it->second.depth : it->second.color;
            // Outro alvo: amostra a própria imagem (só muda o layout). A cópia inteira custava caro na GPU por
            // blocos do celular (4 de 7 cópias por quadro no GoW2 eram isso). Ler o alvo em que se desenha (cor,
            // ou a profundidade presa a ele) continua com a cópia. VITART_VK_COPIAS=1 volta ao jeito antigo.
            static const bool copias = getenv("VITART_VK_COPIAS") && *getenv("VITART_VK_COPIAS") == '1';
            if (!copias && !proprio && !(t.depth && owner == d.target_addr)) {
                if (src.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                    end_pass(); // barreira não pode ficar dentro de uma passada
                    barrier(src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                }
                img_info[t.binding].imageView = src.view;
                g_stats.direct_reads++;
                continue;
            }
            const uint64_t ver = proprio ? ver_proprio(it->second) : t.depth ? it->second.dver : it->second.cver;
            Snap &sn = g_snaps[{owner, proprio ? 2 : t.depth ? 1 : 0}];
            Image &snap = sn.im;
            if (snap.img && sn.ver == ver) {
                img_info[t.binding].imageView = snap.view;
                continue;
            }
            // primeira leitura do próprio alvo: dali em diante a cópia sai no começo de cada cena (begin_scene); a
            // desta cena já perdeu o que havia antes dela, fica a de agora
            if (proprio) it->second.le_a_si = true;
            if (!copiar_snap(sn, src, t.depth, ver)) return false;
            static int snaplog = getenv("VITART_VK_SNAPLOG") ? atoi(getenv("VITART_VK_SNAPLOG")) : 0;
            if (snaplog > 0) {
                snaplog--;
                vt::logf("vk_snap: d=%u b=%u %s 0x%08x (dono 0x%08x %ux%u) -> 0x%08x prof 0x%08x",
                         g_draws_in_frame, t.binding, t.depth ? "prof" : "cor", t.target_addr, owner, src.w, src.h,
                         d.target_addr, d.depth_addr);
            }
            img_info[t.binding].imageView = snap.view;
            continue;
        }
        if (!t.rgba) continue;
        const uint64_t h = keys[ti];
        if (t.slot && !t.cube && !g_textures.count(h)) {
            DynTex &dt = g_dyn[t.slot];
            const bool mm = t.mip_count != 0 && t.width > 1 && t.height > 1;
            if (dt.key != h) {
                const uint32_t mips = mm ? mip_levels(t.width, t.height) : 1;
                if (dt.im.img && (dt.im.w != t.width || dt.im.h != t.height || dt.im.mips != mips)) {
                    // tamanho novo no mesmo endereço: a antiga sai pelo caminho normal (128 quadros sem uso)
                    const uint64_t velha = (uint64_t)(uintptr_t)dt.im.img * 0x9E3779B97F4A7C15ull | 1;
                    g_textures.emplace(velha, dt.im);
                    g_tex_used[velha] = g_frame_no;
                    dt.im = {};
                }
                if (!dt.im.img) {
                    static int avisos = 0;
                    if (avisos++ < 6)
                        {
                        const size_t cidx = ((size_t)(t.height / 2) * t.width + t.width / 2) * 4;
                        const uint8_t *px = (t.rgba && cidx + 3 < (size_t)t.width * t.height * 4) ? t.rgba + cidx : nullptr;
                        vt::logf("vitart: textura %ux%u em 0x%08x troca de conteúdo a cada quadro: imagem reaproveitada (%zu texturas, %zu assim) mid=(%u,%u,%u,%u)",
                                     t.width, t.height, (uint32_t)(t.slot >> 32), g_textures.size(), g_dyn.size(),
                                     px ? px[0] : 0, px ? px[1] : 0, px ? px[2] : 0, px ? px[3] : 0);
                    }
                }
                if (!upload_texture(dt.im, t.width, t.height, t.rgba, mm, true)) return false;
                dt.key = h;
            }
            dt.usada = g_frame_no;
            img_info[t.binding].imageView = dt.im.view;
            continue;
        }
        auto it = g_textures.find(h);
        if (it == g_textures.end()) {
            Image im;
            if (t.cube ? !upload_cube(im, t.width, t.height, t.rgba)
                       : !upload_texture(im, t.width, t.height, t.rgba, t.mip_count != 0 && t.width > 1 && t.height > 1))
                return false;
            it = g_textures.emplace(h, im).first;
        }
        img_info[t.binding].imageView = (d.fs_cube_mask >> t.binding & 1) && it->second.cube_view ? it->second.cube_view : it->second.view;
        g_tex_used[h] = g_frame_no;
    }

    // PBR: normal map e ORM (cache por conteúdo, com mipmaps) no set 3, cacheado como as texturas.
    VkDescriptorSet pbr_set = VK_NULL_HANDLE;
    if (d.pbr) {
        VkDescriptorImageInfo mi[2] = {{g_sampler, g_pbr_flat.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                       {g_sampler, g_pbr_none.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
        for (int k = 0; k < 2; k++) {
            const Texture &t = d.pbr_maps[k];
            if (!t.rgba || !t.key) continue;
            auto it = g_textures.find(t.key);
            if (it == g_textures.end()) {
                Image im;
                if (!upload_texture(im, t.width, t.height, t.rgba, t.width > 1 && t.height > 1)) return false;
                it = g_textures.emplace(t.key, im).first;
            }
            mi[k].imageView = it->second.view;
            mi[k].sampler = sampler_for(t);
            g_tex_used[t.key] = g_frame_no;
        }
        uint64_t key = 0x5042520000000000ull; // "PBR": não colide com os conjuntos do set 1
        for (const VkDescriptorImageInfo &ii : mi) {
            key = (key ^ (uint64_t)(uintptr_t)ii.imageView) * 1099511628211ull;
            key = (key ^ (uint64_t)(uintptr_t)ii.sampler) * 1099511628211ull;
        }
        auto it = g_tex_sets.find(key);
        if (it != g_tex_sets.end()) {
            pbr_set = it->second;
        } else {
            VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            dai.descriptorPool = g_tex_pool;
            dai.descriptorSetCount = 1;
            dai.pSetLayouts = &g_dsl[3];
            VKC(vkAllocateDescriptorSets(g_dev, &dai, &pbr_set));
            VkWriteDescriptorSet w[2]; // uma escrita por binding (ver o set 1, abaixo)
            for (uint32_t b = 0; b < 2; b++) {
                w[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                w[b].dstSet = pbr_set;
                w[b].dstBinding = b;
                w[b].descriptorCount = 1;
                w[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                w[b].pImageInfo = &mi[b];
            }
            vkUpdateDescriptorSets(g_dev, 2, w, 0, nullptr);
            g_tex_sets[key] = pbr_set;
        }
    }

    tgt->cver++;
    if (d.depth_write) tgt->dver++;

    VkDeviceSize voff[16];
    for (uint32_t k = 0; k < na; k++)
        voff[k] = raw ? ring_put_guest(d.raw_streams[k].data, d.raw_streams[k].size, 16)
                      : ring_put(d.attrs + (size_t)k * d.vertex_count * 4, (VkDeviceSize)d.vertex_count * 16, 16);
    const VkDeviceSize ioff = d.index_data ? ring_put_guest(d.index_data, (VkDeviceSize)d.index_count * d.index_size, 4)
                                           : ring_put(d.indices, (VkDeviceSize)d.index_count * 4, 4);
    const VkDeviceSize vuoff = ring_put_ub(d.vert_uniforms, d.vert_uniforms_size, g_ssbo_align);
    const VkDeviceSize vmem_off = d.vert_mem ? ring_put_ub(d.vert_mem, d.vert_mem_size, g_ssbo_align) : vuoff;
    const VkDeviceSize dbgoff = d.debug_vs ? ring_put(nullptr, (VkDeviceSize)d.vertex_count * 16, 4) : 0;
    const VkDeviceSize fuoff = ring_put_ub(d.frag_uniforms, d.frag_uniforms_size, g_ssbo_align);
    const VkDeviceSize fmem_off = d.frag_mem ? ring_put_ub(d.frag_mem, d.frag_mem_size, g_ssbo_align) : fuoff;
    const VkDeviceSize vurange = d.debug_vs ? (dbgoff + (VkDeviceSize)d.vertex_count * 16 - vuoff)
                                            : (d.vert_uniforms_size ? d.vert_uniforms_size : 16);
    const VkDeviceSize furange = d.frag_uniforms_size ? d.frag_uniforms_size : 16;
    g_draws_in_frame++;
    g_stats.draws++;
    Timer tdesc(g_stats.desc_ns);

    // Driver da Qualcomm: fora do vídeo, os bindings além do 0 continuam lendo zero, como sempre leram nele (no GoW,
    // preenchidos, um efeito que lê a profundidade no binding 1 cobria a cena de quadrados nesse driver). O vídeo
    // recebe a cor nos bindings 1 e 2. VITART_SO_BINDING0=1 liga em qualquer driver, =0 desliga.
    static const bool so0 = [] {
        const char *e = getenv("VITART_SO_BINDING0");
        const bool on = e && *e ? *e == '1' : g_qcom_blob;
        if (on) vt::logf("vitart: texturas além da primeira só no vídeo (driver da Qualcomm; VITART_SO_BINDING0=0 desliga)");
        return on;
    }();
    if (so0) {
        bool video = d.video;
        for (const Texture &t : d.textures) video |= t.slot != 0;
        if (!video)
            for (uint32_t b = 1; b < kTexBindings; b++)
                if (img_info[b].imageView != g_zero.view && !(d.fs_cube_mask >> b & 1))
                    img_info[b] = {g_sampler, g_zero.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    }
    (void)vurange, (void)furange;
    VkDescriptorSet sets[3] = {g_ubsets[g_fi][0], VK_NULL_HANDLE, g_ubsets[g_fi][1]};
    {
        uint64_t key = 1469598103934665603ull;
        for (const VkDescriptorImageInfo &ii : img_info) {
            key = (key ^ (uint64_t)(uintptr_t)ii.imageView) * 1099511628211ull;
            key = (key ^ (uint64_t)(uintptr_t)ii.sampler) * 1099511628211ull;
        }
        if (g_last_tex_set != VK_NULL_HANDLE && key == g_last_tex_key) {
            sets[1] = g_last_tex_set;
        } else if (auto it = g_tex_sets.find(key); it != g_tex_sets.end()) {
            sets[1] = it->second;
            g_last_tex_key = key;
            g_last_tex_set = it->second;
        } else {
            VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            dai.descriptorPool = g_tex_pool;
            dai.descriptorSetCount = 1;
            dai.pSetLayouts = &g_dsl[1];
            VKC(vkAllocateDescriptorSets(g_dev, &dai, &sets[1]));
            // Uma escrita por binding. Com uma só (descriptorCount = 16, passando de um binding para o seguinte, o que o
            // Vulkan permite), o driver da Qualcomm (Adreno 6xx) só preenchia o binding 0 e os outros liam zero (no GoW,
            // o vídeo Bink, com a cor nos bindings 1 e 2, saía verde).
            VkWriteDescriptorSet w[kTexBindings];
            for (uint32_t b = 0; b < kTexBindings; b++) {
                w[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                w[b].dstSet = sets[1];
                w[b].dstBinding = b;
                w[b].descriptorCount = 1;
                w[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                w[b].pImageInfo = &img_info[b];
            }
            vkUpdateDescriptorSets(g_dev, kTexBindings, w, 0, nullptr);
            g_tex_sets[key] = sets[1];
            g_last_tex_key = key;
            g_last_tex_set = sets[1];
        }
    }
    const uint32_t dyn[4] = {(uint32_t)vuoff, (uint32_t)vmem_off, (uint32_t)fuoff, (uint32_t)fmem_off};

    if (g_open != tgt) {
        end_pass();
        // podia estar sendo lido como textura por desenhos de outro alvo
        barrier(tgt->color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        barrier(tgt->depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rbi.renderPass = g_rp;
        rbi.framebuffer = tgt->fb;
        rbi.renderArea = {{0, 0}, {tgt->color.w, tgt->color.h}};
        VkClearValue cv[2]{};
        g_pass_limpa = tgt->clear_pending;
        if (tgt->clear_pending) {
            cv[1].depthStencil = {1.0f, tgt->clear_stencil};
            static const bool fast_rp = getenv("VITART_VK_FAST_RP") && *getenv("VITART_VK_FAST_RP") == '1';
            rbi.renderPass = (fast_rp && g_rp_clear_dc) ? g_rp_clear_dc : g_rp_clear;
            rbi.clearValueCount = 2;
            rbi.pClearValues = cv;
            tgt->clear_pending = false;
            g_stats.clears_in_pass++;
        }
        vkCmdBeginRenderPass(g_cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        g_open = tgt;
        g_last_pipe = VK_NULL_HANDLE;
        g_last_vp_ok = false;
        g_stats.passes++;
        g_stats.pass_px += (uint64_t)tgt->color.w * tgt->color.h;
    }
    if (pipe != g_last_pipe) {
        vkCmdBindPipeline(g_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        g_last_pipe = pipe;
    }
    vkCmdBindDescriptorSets(g_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_layout, 0, 3, sets, 4, dyn);
    // Viewport do GXM: tela = deslocamento + escala * ndc. No Vulkan, x = desl - escala, largura = 2 * escala
    // (altura negativa inverte y, como a escala negativa do GXM).
    VkViewport vp{d.vps[0] - d.vps[1], d.vps[2] - d.vps[3], 2 * d.vps[1], 2 * d.vps[3], d.vps[4], d.vps[4] + d.vps[5]};
    if (vp.width == 0.0f || vp.height == 0.0f) {
        const float gw = (float)(tgt->gw ? tgt->gw : tgt->color.w);
        const float gh = (float)(tgt->gh ? tgt->gh : tgt->color.h);
        vp = {0.0f, 0.0f, gw, gh, 0.0f, 1.0f};
    }
    // O jogo conta com o centro do pixel em coordenada inteira (como o D3D9); no Vulkan ele fica em +0,5.
    // Sem compensar, toda passada de tela cheia lê entre texels: o quadro borra e a máscara de névoa
    // vaza 1 px além dos personagens (o contorno escuro). Medido no replay: +0,5 deixa nítido e sem halo.
    static const float halfpix = getenv("VITART_VK_HALFPIX") ? (float)std::atof(getenv("VITART_VK_HALFPIX")) : 0.5f;
    // escala do guest para o host, por eixo: no ultrawide o alvo de tela é mais largo que a escala
    const float rs = (float)scale_now();
    const float rsx = tgt->gw ? (float)tgt->color.w / (float)tgt->gw : rs;
    if (d.centro_original && rsx > rs * 1.001f) { // HUD na faixa central com a largura original
        const float desl = 0.5f * ((float)tgt->color.w - (float)tgt->gw * rs);
        vp.x = desl + (vp.x + halfpix) * rs, vp.y = (vp.y + halfpix) * rs, vp.width *= rs, vp.height *= rs;
    } else
        vp.x = (vp.x + halfpix) * rsx, vp.y = (vp.y + halfpix) * rs, vp.width *= rsx, vp.height *= rs;
    vp.minDepth = vp.minDepth < 0 ? 0 : (vp.minDepth > 1 ? 1 : vp.minDepth);
    vp.maxDepth = vp.maxDepth < 0 ? 0 : (vp.maxDepth > 1 ? 1 : vp.maxDepth);
    if (!g_last_vp_ok || std::memcmp(&g_last_vp, &vp, sizeof(vp)) != 0) {
        vkCmdSetViewport(g_cmd, 0, 1, &vp);
        g_last_vp = vp;
        g_last_vp_ok = true;
    }
    if (static const bool dg = getenv("VITART_POST_DIAG") != nullptr; dg && d.view_inv_ok) {
        static uint64_t n = 0, principal = 0;
        n++;
        if (d.target_addr == g_main_addr) principal++;
        if (n % 5000 == 0)
            vt::logf("vitart: pós diag gvk: %llu com projeção, %llu no alvo principal 0x%08x (este 0x%08x)", (unsigned long long)n,
                     (unsigned long long)principal, g_main_addr, d.target_addr);
    }
    if (d.view_inv_ok && d.target_addr == g_main_addr && (d.depth_func != 7 || d.depth_write)) {
        vt::pbr::screen_to_view(d.view_inv, vp.x, vp.y, vp.width, vp.height, vp.minDepth, vp.maxDepth, g_post_s2v);
        g_post_s2v_ok = true;
    }
    if (d.pbr && d.target_addr == g_main_addr) {
        std::memcpy(g_post_sun, d.pbr_params + 16, 12);
        std::memcpy(g_post_sun_col, d.pbr_params + 20, 12);
        g_post_sun_ok = true;
    }
    if (d.pbr) {
        float prm[kPbrParamFloats];
        std::memcpy(prm, d.pbr_params, sizeof prm);
        // Pixel -> câmera: a inversa de g_Projection vezes a inversa do viewport usado na GPU.
        vt::pbr::screen_to_view(d.pbr_params, vp.x, vp.y, vp.width, vp.height, vp.minDepth, vp.maxDepth, prm);
        const uint32_t poff = (uint32_t)ring_put(prm, sizeof prm, g_ssbo_align);
        VkDescriptorSet s34[2] = {pbr_set, g_pbrsets[g_fi]};
        vkCmdBindDescriptorSets(g_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_layout, 3, 2, s34, 1, &poff);
    }
    VkRect2D sc{{0, 0}, {tgt->color.w, tgt->color.h}};
    if (d.clip_mode == 1 || d.clip_mode == 0x80000000u) {
        const int32_t x0 = std::max(0, (int32_t)(d.clip[0] * rsx));
        const int32_t y0 = std::max(0, (int32_t)(d.clip[1] * rs));
        const int32_t x1 = std::min((int32_t)tgt->color.w, (int32_t)((d.clip[2] + 1) * rsx + 0.5f));
        const int32_t y1 = std::min((int32_t)tgt->color.h, (int32_t)((d.clip[3] + 1) * rs + 0.5f));
        sc.offset = {x0, y0};
        sc.extent = {(uint32_t)std::max(0, x1 - x0), (uint32_t)std::max(0, y1 - y0)};
    }
    vkCmdSetScissor(g_cmd, 0, 1, &sc);
    vkCmdSetStencilCompareMask(g_cmd, VK_STENCIL_FACE_FRONT_BIT, d.front.cmask);
    vkCmdSetStencilCompareMask(g_cmd, VK_STENCIL_FACE_BACK_BIT, d.back.cmask);
    vkCmdSetStencilWriteMask(g_cmd, VK_STENCIL_FACE_FRONT_BIT, d.front.wmask);
    vkCmdSetStencilWriteMask(g_cmd, VK_STENCIL_FACE_BACK_BIT, d.back.wmask);
    vkCmdSetStencilReference(g_cmd, VK_STENCIL_FACE_FRONT_BIT, d.front.ref);
    vkCmdSetStencilReference(g_cmd, VK_STENCIL_FACE_BACK_BIT, d.back.ref);
    VkBuffer bufs[16];
    for (uint32_t k = 0; k < na; k++) bufs[k] = g_ring.buf;
    if (na) vkCmdBindVertexBuffers(g_cmd, 0, na, bufs, voff);
    vkCmdBindIndexBuffer(g_cmd, g_ring.buf, ioff,
                         d.index_data && d.index_size == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(g_cmd, d.index_count, 1, 0, d.index_data ? d.vertex_offset : 0, 0);
    if (d.debug_vs) {
        if (!frame_flush(true)) return false;
        g_debug_vs.assign(reinterpret_cast<const float *>(g_ring_ptr + dbgoff),
                          reinterpret_cast<const float *>(g_ring_ptr + dbgoff) + (size_t)d.vertex_count * 4);
    }
    return true;
}

const std::vector<float> &debug_vs_output() { return g_debug_vs; }

Stats peek_stats() {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    return g_stats;
}

Stats take_stats() {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    Stats s = g_stats;
    g_stats = {};
    return s;
}

void end_frame() {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (g_dev) frame_flush(true);
}

std::vector<uint32_t> targets() {
    std::vector<uint32_t> v;
    for (auto &kv : g_targets) v.push_back(kv.first);
    return v;
}

bool read_target(uint32_t addr, std::vector<uint8_t> &rgba, uint32_t &w, uint32_t &h) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!frame_flush(true)) return false;
    const bool dep = addr & 1; // depuração: endereço ímpar = a profundidade do alvo (float por texel)
    auto it = g_targets.find(addr & ~1u);
    if (it == g_targets.end()) return false;
    Image &im = dep ? it->second.depth : it->second.color;
    w = im.w, h = im.h;
    Buffer b;
    if (!make_buffer(b, (VkDeviceSize)w * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nullptr)) return false;
    if (!begin_cmd()) return false;
    const VkImageLayout antes = im.layout;
    barrier(im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy c{};
    c.imageSubresource = {(VkImageAspectFlags)(dep ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 0, 1};
    c.imageExtent = {w, h, 1};
    vkCmdCopyImageToBuffer(g_cmd, im.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.buf, 1, &c);
    barrier(im, dep ? antes : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (!submit_wait()) return false;
    rgba.resize((size_t)w * h * 4);
    void *p;
    VKC(vkMapMemory(g_dev, b.mem, 0, b.size, 0, &p));
    std::memcpy(rgba.data(), p, rgba.size());
    vkUnmapMemory(g_dev, b.mem);
    destroy(b);
    return true;
}

// Troca a resolução interna com o jogo rodando: cada alvo é recriado na escala nova e recebe a imagem
// atual reduzida/ampliada com filtro (a tela de pausa não pisca); a profundidade volta limpa, as cópias
// amostráveis e os conjuntos de textura que apontavam para as imagens velhas são refeitos sob demanda.
uint32_t render_scale() { return scale_now(); }
uint32_t auto_render_scale() { return scale_auto(); }
bool refazer_alvos(uint32_t s, float widen);
bool set_render_scale(uint32_t s) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    s = s < 1 ? 1 : s > 8 ? 8 : s;
    if (s == scale_now()) return true;
    if (!g_dev || g_targets.empty()) {
        g_scale_override = s;
        return true;
    }
    if (!refazer_alvos(s, g_widen)) return false;
    g_scale_override = s;
    return true;
}
float aspect_widen() { return g_widen; }
bool set_aspect_widen(float w) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    w = w < 0.5f ? 0.5f : w > 2.5f ? 2.5f : w;
    if (std::fabs(w - g_widen) < 0.002f) return true;
    if (!g_dev || g_targets.empty()) {
        g_widen = w;
        return true;
    }
    if (!refazer_alvos(scale_now(), w)) return false;
    g_widen = w;
    return true;
}
// Os alvos de novo no tamanho da escala s e da largura widen: o conteúdo atual reduzido/ampliado com filtro.
bool refazer_alvos(uint32_t s, float widen) {
    if (!frame_flush(true)) return false;
    vkDeviceWaitIdle(g_dev);
    if (!begin_cmd()) return false;
    std::vector<Image> old;
    std::vector<VkFramebuffer> old_fb;
    for (auto &kv : g_targets) {
        Target &t = kv.second;
        const uint32_t w = t.gw ? host_w(t.gw, t.gh, s, widen) : t.color.w, h = t.gh ? t.gh * s : t.color.h;
        Target n;
        if (!make_image(n.color, w, h, kColor,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) ||
            !make_image(n.depth, w, h, kDepth,
                        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                            VK_IMAGE_USAGE_SAMPLED_BIT))
            return false;
        VkImageView views[2] = {n.color.view, n.depth.att_view};
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass = g_rp;
        fi.attachmentCount = 2;
        fi.pAttachments = views;
        fi.width = w, fi.height = h, fi.layers = 1;
        VKC(vkCreateFramebuffer(g_dev, &fi, nullptr, &n.fb));
        barrier(t.color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        barrier(n.color, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageBlit b{};
        b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        b.srcOffsets[1] = {(int32_t)t.color.w, (int32_t)t.color.h, 1};
        b.dstOffsets[1] = {(int32_t)w, (int32_t)h, 1};
        vkCmdBlitImage(g_cmd, t.color.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, n.color.img,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
        barrier(n.depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearDepthStencilValue dc{1.0f, 0};
        VkImageSubresourceRange dr{kDepthAspects, 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(g_cmd, n.depth.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dc, 1, &dr);
        barrier(n.color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        barrier(n.depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        n.cver = t.cver + 1, n.dver = t.dver + 1, n.gw = t.gw, n.gh = t.gh, n.cena = t.cena, n.le_a_si = t.le_a_si;
        old.push_back(t.color), old.push_back(t.depth), old_fb.push_back(t.fb);
        t = n;
    }
    if (!submit_wait()) return false;
    for (auto &im : old) destroy(im);
    for (auto fb : old_fb) vkDestroyFramebuffer(g_dev, fb, nullptr);
    for (auto &kv : g_snaps) destroy(kv.second.im);
    g_snaps.clear();
    g_tex_sets_stale = true;
    return true;
}

void shutdown() {
    pre::para(); // a thread dos pipelines conhecidos usa o dispositivo
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!g_dev) return;
    frame_flush(true);
    vkDeviceWaitIdle(g_dev);
    save_pcache();
    if (g_pcache) vkDestroyPipelineCache(g_dev, g_pcache, nullptr);
    for (auto dp : g_dpools) vkDestroyDescriptorPool(g_dev, dp, nullptr);
    vkDestroyDescriptorPool(g_dev, g_tex_pool, nullptr);
    for (auto &kv : g_dyn) destroy(kv.second.im);
    rp_destruir_tudo();
    vkUnmapMemory(g_dev, g_ring.mem);
    destroy(g_ring);
    if (g_swap) vkDestroySwapchainKHR(g_dev, g_swap, nullptr);
    if (g_acquired) vkDestroySemaphore(g_dev, g_acquired, nullptr);
    if (g_rendered) vkDestroySemaphore(g_dev, g_rendered, nullptr);
    for (VkSemaphore sm : g_rendered_img) vkDestroySemaphore(g_dev, sm, nullptr);
    g_rendered_img.clear();
    if (g_surface) vkDestroySurfaceKHR(g_inst, g_surface, nullptr);
    for (auto &kv : g_pipes) if (kv.second) vkDestroyPipeline(g_dev, kv.second, nullptr);
    for (auto &kv : g_modules) if (kv.second) vkDestroyShaderModule(g_dev, kv.second, nullptr);
    for (auto &kv : g_textures) destroy(kv.second);
    for (auto &kv : g_snaps) destroy(kv.second.im);
    destroy(g_ovl);
    destroy(g_banner_buf);
    destroy(g_menu_buf);
    for (auto &kv : g_targets) {
        vkDestroyFramebuffer(g_dev, kv.second.fb, nullptr);
        destroy(kv.second.color), destroy(kv.second.depth);
    }
    destroy(g_white);
    destroy(g_white_cube);
    destroy(g_pbr_flat), destroy(g_pbr_none), destroy(g_zero);
    for (auto &kv : g_samplers)
        if (kv.second != g_sampler) vkDestroySampler(g_dev, kv.second, nullptr);
    vkDestroySampler(g_dev, g_sampler, nullptr);
    vkDestroySampler(g_dev, g_sampler_nearest, nullptr);
    vkDestroyPipelineLayout(g_dev, g_layout, nullptr);
    for (auto l : g_dsl) vkDestroyDescriptorSetLayout(g_dev, l, nullptr);
    vkDestroyRenderPass(g_dev, g_rp, nullptr);
    for (auto f : g_fences) vkDestroyFence(g_dev, f, nullptr);
    vkDestroyFence(g_dev, g_pfence, nullptr);
    if (g_qpool) vkDestroyQueryPool(g_dev, g_qpool, nullptr);
    vkDestroyCommandPool(g_dev, g_pool, nullptr);
    vkDestroyDevice(g_dev, nullptr);
    vkDestroyInstance(g_inst, nullptr);
    g_dev = VK_NULL_HANDLE;
}

} // namespace gvk::vkb

namespace gvk {
bool pbr_supported() { return vkb::g_pbr_ok; }
// tela de "Compilando shaders" do Android (jni.cpp): feitos, total e se ainda está compilando
// monitor do Android: resolução interna (a imagem do jogo), a área dela na tela e o modo de ampliação (0 bilinear,
// 1 pixel, 2 FSR)
void resolucao(int out[5]) {
    for (int i = 0; i < 4; i++) out[i] = (int)vkb::g_res_mostrada[i].load();
    out[4] = vkb::up::g_modo;
}
void progresso_shaders(int out[3]) {
    out[0] = vkb::pre::g_comp_feitos, out[1] = vkb::pre::g_comp_total, out[2] = vkb::pre::g_comp_ativo ? 1 : 0;
}
} // namespace gvk

// sceClib* que o GoW não usava e o SFxT usa: memória/strings, vprintf/vsnprintf e o mspace (alocador do kernel
// sobre um bloco que o próprio jogo entrega).
#include "vitart.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

namespace vt {
constexpr uint32_t SCE_OK = 0;

std::string guest_vformat(uint32_t fmt, uint32_t ap); // hle_io.cpp

VT_HLE(sceClibMemcpy) {
    std::memcpy(ptr<uint8_t>(arg(ctx, 0)), ptr<uint8_t>(arg(ctx, 1)), arg(ctx, 2));
    ret(ctx, arg(ctx, 0));
}
VT_HLE(sceClibMemmove) {
    std::memmove(ptr<uint8_t>(arg(ctx, 0)), ptr<uint8_t>(arg(ctx, 1)), arg(ctx, 2));
    ret(ctx, arg(ctx, 0));
}
VT_HLE(sceClibMemcmp) {
    const int r = std::memcmp(ptr<uint8_t>(arg(ctx, 0)), ptr<uint8_t>(arg(ctx, 1)), arg(ctx, 2));
    ret(ctx, (uint32_t)(r < 0 ? -1 : r > 0 ? 1 : 0));
}
VT_HLE(sceClibStrncmp) {
    const int r = std::strncmp(gstr(arg(ctx, 0)), gstr(arg(ctx, 1)), arg(ctx, 2));
    ret(ctx, (uint32_t)(r < 0 ? -1 : r > 0 ? 1 : 0));
}
VT_HLE(sceClibStrncasecmp) {
    const char *a = gstr(arg(ctx, 0)), *b = gstr(arg(ctx, 1));
    uint32_t n = arg(ctx, 2);
    int r = 0;
    for (; n; n--, a++, b++) {
        r = std::tolower((unsigned char)*a) - std::tolower((unsigned char)*b);
        if (r || !*a) break;
    }
    ret(ctx, (uint32_t)(r < 0 ? -1 : r > 0 ? 1 : 0));
}
VT_HLE(sceClibStrncpy) {
    char *d = ptr<char>(arg(ctx, 0));
    const char *s = gstr(arg(ctx, 1));
    const uint32_t n = arg(ctx, 2);
    uint32_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    ret(ctx, arg(ctx, 0));
}
VT_HLE(sceClibStrrchr) {
    const uint32_t s = arg(ctx, 0);
    const char *p = std::strrchr(gstr(s), (int)(arg(ctx, 1) & 0xFF));
    ret(ctx, p ? s + (uint32_t)(p - gstr(s)) : 0);
}
VT_HLE(sceClibVprintf) {
    std::string s = guest_vformat(arg(ctx, 0), arg(ctx, 1));
    while (!s.empty() && s.back() == '\n') s.pop_back();
    log_jogo(s);
    ret(ctx, (uint32_t)s.size());
}
VT_HLE(sceClibVsnprintf) {
    const std::string s = guest_vformat(arg(ctx, 2), arg(ctx, 3));
    const uint32_t dst = arg(ctx, 0), n = arg(ctx, 1);
    if (n) {
        const size_t k = std::min<size_t>(s.size(), n - 1);
        std::memcpy(ptr<char>(dst), s.data(), k);
        ptr<char>(dst)[k] = 0;
    }
    ret(ctx, (uint32_t)s.size());
}

// --------------------------------------------------------------------- mspace
// O jogo dá o bloco (base, capacidade) e recebe um identificador (a própria base). Os metadados ficam no host:
// livres por endereço (para juntar vizinhos) e usados com o tamanho.
namespace {
struct Mspace {
    uint32_t base, cap;
    std::map<uint32_t, uint32_t> livres; // endereço -> tamanho
    std::map<uint32_t, uint32_t> usados;
};
std::mutex g_ms_mutex;
std::map<uint32_t, Mspace> g_ms;

uint32_t ms_alloc(Mspace &m, uint32_t n, uint32_t align) {
    n = std::max<uint32_t>((n + 15u) & ~15u, 16u);
    align = std::max<uint32_t>(align, 16u);
    for (auto it = m.livres.begin(); it != m.livres.end(); ++it) {
        const uint32_t a = it->first, sz = it->second;
        const uint32_t p = (a + align - 1) & ~(align - 1);
        if (p + n > a + sz) continue;
        m.livres.erase(it);
        if (p > a) m.livres[a] = p - a;                     // sobra antes (alinhamento)
        if (p + n < a + sz) m.livres[p + n] = a + sz - (p + n); // sobra depois
        m.usados[p] = n;
        return p;
    }
    return 0;
}
void ms_free(Mspace &m, uint32_t p) {
    auto u = m.usados.find(p);
    if (u == m.usados.end()) return;
    uint32_t a = p, sz = u->second;
    m.usados.erase(u);
    auto nx = m.livres.lower_bound(a);
    if (nx != m.livres.end() && nx->first == a + sz) { sz += nx->second; nx = m.livres.erase(nx); }
    if (nx != m.livres.begin()) {
        auto pv = std::prev(nx);
        if (pv->first + pv->second == a) { a = pv->first; sz += pv->second; m.livres.erase(pv); }
    }
    m.livres[a] = sz;
}
} // namespace

VT_HLE(sceClibMspaceCreate) {
    const uint32_t base = arg(ctx, 0), cap = arg(ctx, 1);
    if (!base || cap < 64) return ret(ctx, 0);
    commit_range(base, cap);
    const std::lock_guard<std::mutex> lock(g_ms_mutex);
    Mspace &m = g_ms[base];
    m.base = base;
    m.cap = cap;
    m.livres.clear();
    m.usados.clear();
    const uint32_t ini = (base + 15u) & ~15u;
    m.livres[ini] = base + cap - ini;
    ret(ctx, base);
}
VT_HLE(sceClibMspaceDestroy) {
    const std::lock_guard<std::mutex> lock(g_ms_mutex);
    g_ms.erase(arg(ctx, 0));
    ret(ctx, SCE_OK);
}
VT_HLE(sceClibMspaceMalloc) {
    const std::lock_guard<std::mutex> lock(g_ms_mutex);
    auto it = g_ms.find(arg(ctx, 0));
    ret(ctx, it == g_ms.end() ? 0 : ms_alloc(it->second, arg(ctx, 1), 16));
}
VT_HLE(sceClibMspaceMemalign) {
    const std::lock_guard<std::mutex> lock(g_ms_mutex);
    auto it = g_ms.find(arg(ctx, 0));
    ret(ctx, it == g_ms.end() ? 0 : ms_alloc(it->second, arg(ctx, 2), arg(ctx, 1)));
}
VT_HLE(sceClibMspaceFree) {
    const std::lock_guard<std::mutex> lock(g_ms_mutex);
    auto it = g_ms.find(arg(ctx, 0));
    if (it != g_ms.end() && arg(ctx, 1)) ms_free(it->second, arg(ctx, 1));
    ret(ctx, SCE_OK);
}

} // namespace vt

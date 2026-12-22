// Decodificação de SceGxmTexture para RGBA8. Porte direto de tools/gxm_tex_dump.py (a referência
// conferida nas texturas do jogo): swizzled = ordem Z com o lado maior em linhas de quadrados; BCn
// swizzled = blocos 4x4 em ordem Z; tiled = ladrilhos 32x32; linear = linhas alinhadas a 8 texels.
#include "gxm_tex.h"

#include <algorithm>
#include <cstring>

namespace gxmtex {
namespace {

uint32_t bits(uint32_t v, int lo, int n) { return (v >> lo) & ((1u << n) - 1); }

uint32_t pow2(uint32_t n) {
    uint32_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

uint32_t part1by1(uint32_t x) {
    x &= 0x0000FFFF;
    x = (x | (x << 8)) & 0x00FF00FF;
    x = (x | (x << 4)) & 0x0F0F0F0F;
    x = (x | (x << 2)) & 0x33333333;
    x = (x | (x << 1)) & 0x55555555;
    return x;
}

// Índice na memória de (x, y) numa grade w x h (potências de 2) em ordem Z do Vita.
uint32_t zorder(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    const uint32_t m = w < h ? w : h;
    uint32_t k = 0;
    while ((1u << (k + 1)) <= m) k++;
    return (((x >> k) | (y >> k)) << (2 * k)) | (part1by1(x & (m - 1)) << 1) | part1by1(y & (m - 1));
}

void rgb565(uint32_t c, int out[3]) {
    out[0] = (int)((c >> 11) & 31) * 255 / 31;
    out[1] = (int)((c >> 5) & 63) * 255 / 63;
    out[2] = (int)(c & 31) * 255 / 31;
}

// 16 texels RGBA de um bloco BC1 (8 bytes); alpha_mode = BC1 com alfa de 1 bit.
void bc1(const uint8_t *b, bool alpha_mode, uint8_t px[16][4]) {
    const uint32_t c0 = b[0] | (b[1] << 8), c1 = b[2] | (b[3] << 8);
    int p[4][3];
    rgb565(c0, p[0]);
    rgb565(c1, p[1]);
    const bool four = (c0 > c1) || !alpha_mode;
    for (int c = 0; c < 3; c++) {
        p[2][c] = four ? (2 * p[0][c] + p[1][c]) / 3 : (p[0][c] + p[1][c]) / 2;
        p[3][c] = four ? (p[0][c] + 2 * p[1][c]) / 3 : 0;
    }
    for (int i = 0; i < 16; i++) {
        const int s = (b[4 + i / 4] >> (2 * (i % 4))) & 3;
        px[i][0] = (uint8_t)p[s][0], px[i][1] = (uint8_t)p[s][1], px[i][2] = (uint8_t)p[s][2];
        px[i][3] = (alpha_mode && !four && s == 3) ? 0 : 255;
    }
}

void bc3_alpha(const uint8_t *b, uint8_t px[16][4]) {
    const int a0 = b[0], a1 = b[1];
    int pal[8] = {a0, a1};
    if (a0 > a1) {
        for (int i = 1; i < 7; i++) pal[i + 1] = ((7 - i) * a0 + i * a1) / 7;
    } else {
        for (int i = 1; i < 5; i++) pal[i + 1] = ((5 - i) * a0 + i * a1) / 5;
        pal[6] = 0, pal[7] = 255;
    }
    uint64_t v = 0;
    for (int i = 0; i < 6; i++) v |= (uint64_t)b[2 + i] << (8 * i);
    for (int i = 0; i < 16; i++) px[i][3] = (uint8_t)pal[(v >> (3 * i)) & 7];
}

void swizzle4(const uint8_t *in, uint32_t swz, uint8_t *out) {
    // SceGxmTextureSwizzle4Mode: 0 ABGR, 1 ARGB, 2 RGBA, 3 BGRA, 4 1BGR, 5 1RGB, 6 RGB1, 7 BGR1.
    static const int order[8][4] = {{0, 1, 2, 3}, {2, 1, 0, 3}, {3, 2, 1, 0}, {1, 2, 3, 0},
                                    {0, 1, 2, -1}, {2, 1, 0, -1}, {3, 2, 1, -1}, {1, 2, 3, -1}};
    const int *o = order[swz & 7];
    out[0] = in[o[0]], out[1] = in[o[1]], out[2] = in[o[2]];
    out[3] = o[3] < 0 ? 255 : in[o[3]];
}

} // namespace

Info describe(const uint32_t w[4]) {
    Info t;
    t.type = bits(w[1], 29, 3);
    t.base = (bits(w[0], 31, 1) << 31) | (bits(w[1], 24, 5) << 24);
    t.swizzle = bits(w[3], 28, 3);
    if (t.type == 0 || t.type == 1) {
        t.width = 1u << bits(w[1], 16, 4), t.height = 1u << bits(w[1], 0, 4);
    } else {
        t.width = bits(w[1], 12, 12) + 1, t.height = bits(w[1], 0, 12) + 1;
    }
    if (t.type == 6) {
        const uint32_t sc = bits(w[0], 9, 1) | (bits(w[0], 10, 2) << 1) | (bits(w[0], 17, 4) << 3) | (bits(w[0], 21, 6) << 7);
        t.stride = (sc + 1) * 4;
    }
    t.data = w[2] & ~3u;
    t.palette = bits(w[3], 0, 26) << 6;
    return t;
}

namespace {
// Formatos "simples" (um texel por endereço, sem bloco): bytes por texel e número de canais. 0 = não suportado.
// P4 e os YUV420 têm tratamento próprio.
struct Fmt {
    uint32_t bpp, comps;
};
Fmt simple(uint32_t fmt) {
    switch (fmt) {
    case 0x00000000u: return {1, 1}; // U8
    case 0x02000000u: return {2, 4}; // U4U4U4U4
    case 0x04000000u: return {2, 4}; // U1U5U5U5
    case 0x05000000u: return {2, 3}; // U5U6U5
    case 0x07000000u: return {2, 2}; // U8U8
    case 0x09000000u: return {2, 1}; // U16
    case 0x0C000000u: return {4, 4}; // U8U8U8U8
    case 0x95000000u: return {1, 4}; // P8 (a paleta é U8U8U8U8)
    case 0x98000000u: return {3, 3}; // U8U8U8
    default: return {0, 0};
    }
}
bool is_yuv420(uint32_t fmt) { return fmt == 0x90000000u || fmt == 0x91000000u; }

// YUV420 linear -> RGBA (ver decode): Y com passo st; croma em st*h (P2: UV intercalado; P3: U e V em planos de st/2).
template <bool P2>
static void yuv420_linhas(const uint8_t *src, uint32_t st, uint32_t w, uint32_t h, bool yvu, bool bt709, uint8_t *rgba) {
    const uint8_t *C = src + (size_t)st * h;
    const int kr = bt709 ? 459 : 409, kgu = bt709 ? 55 : 100, kgv = bt709 ? 136 : 208, kb = bt709 ? 541 : 516;
    const size_t vplano = (size_t)(st / 2) * (h / 2); // P3: do plano U ao V
    // U e V na ordem da memória; no YVU os dois trocam de papel (o std::swap de antes)
    const size_t ou = P2 ? (yvu ? 1 : 0) : (yvu ? vplano : 0), ov = P2 ? (yvu ? 0 : 1) : (yvu ? 0 : vplano);
    // (q < 0 ? 0 : q > 65535 ? 255 : q >> 8) da versão anterior, sem desvio
    auto cl = [](int q) { return (uint32_t)std::min(std::max(q >> 8, 0), 255); };
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *yl = src + (size_t)y * st;
        const uint8_t *cr = P2 ? C + (size_t)(y / 2) * st : C + (size_t)(y / 2) * (st / 2);
        uint8_t *d = rgba + (size_t)y * w * 4;
        uint32_t x = 0;
#if defined(__clang__)
        // 8 pixels por vez em vetores de 32 bits (SSE no PC, NEON no celular): a mesma conta, lane a lane
        typedef int32_t v8i __attribute__((ext_vector_type(8)));
        typedef uint8_t v8b __attribute__((ext_vector_type(8)));
        typedef uint32_t v8u __attribute__((ext_vector_type(8)));
        for (; x + 8 <= w; x += 8) {
            v8b yb, ub, vb;
            std::memcpy(&yb, yl + x, 8);
            if (P2) { // UV intercalado: 4 pares para os 8 pixels
                v8b c8;
                std::memcpy(&c8, cr + x, 8);
                const v8b uu = __builtin_shufflevector(c8, c8, 0, 0, 2, 2, 4, 4, 6, 6), vv = __builtin_shufflevector(c8, c8, 1, 1, 3, 3, 5, 5, 7, 7);
                ub = yvu ? vv : uu, vb = yvu ? uu : vv;
            } else { // planos U e V: 4 de cada, repetidos
                uint8_t q[8] = {}, r4[8] = {};
                std::memcpy(q, cr + x / 2 + ou, 4), std::memcpy(r4, cr + x / 2 + ov, 4);
                v8b a8, b8;
                std::memcpy(&a8, q, 8), std::memcpy(&b8, r4, 8);
                ub = __builtin_shufflevector(a8, a8, 0, 0, 1, 1, 2, 2, 3, 3), vb = __builtin_shufflevector(b8, b8, 0, 0, 1, 1, 2, 2, 3, 3);
            }
            const v8i Yv = 298 * (__builtin_convertvector(yb, v8i) - 16) + 128;
            const v8i u = __builtin_convertvector(ub, v8i) - 128, v = __builtin_convertvector(vb, v8i) - 128;
            auto clv = [](v8i q) { return __builtin_convertvector(__builtin_elementwise_min(__builtin_elementwise_max(q >> 8, (v8i)0), (v8i)255), v8u); };
            const v8u px = clv(Yv + kr * v) | clv(Yv - kgu * u - kgv * v) << 8 | clv(Yv + kb * u) << 16 | (v8u)0xFF000000u;
            std::memcpy(d + (size_t)x * 4, &px, 32);
        }
#endif
        // o resto da linha (e compiladores sem vetores): cada par de pixels (x, x+1) usa o mesmo U e V, os termos de
        // croma uma vez por par (inteiros: a soma é exata em qualquer ordem) e cada pixel numa palavra só (R, G, B, A)
        for (; x < w; x += 2) {
            const size_t c = P2 ? x : x / 2;
            const int u = cr[c + ou] - 128, v = cr[c + ov] - 128;
            const int tr = kr * v, tg = -kgu * u - kgv * v, tb = kb * u;
            const uint32_t n = x + 1 < w ? 2 : 1;
            for (uint32_t k = 0; k < n; k++) {
                const int Yv = 298 * (yl[x + k] - 16) + 128;
                const uint32_t px = cl(Yv + tr) | cl(Yv + tg) << 8 | cl(Yv + tb) << 16 | 0xFF000000u;
                std::memcpy(d + (size_t)(x + k) * 4, &px, 4);
            }
        }
    }
}

// componentes na ordem dos bits (c[0] = bits mais baixos), como o swizzle do GXM os numera
void unpack(uint32_t fmt, const uint8_t *s, int c[4]) {
    const uint32_t v = s[0] | (uint32_t)s[1] << 8;
    switch (fmt) {
    case 0x02000000u: for (int i = 0; i < 4; i++) c[i] = ((v >> (4 * i)) & 15) * 17; break;
    case 0x04000000u:
        c[0] = (v & 31) * 255 / 31, c[1] = ((v >> 5) & 31) * 255 / 31, c[2] = ((v >> 10) & 31) * 255 / 31;
        c[3] = (v >> 15) ? 255 : 0;
        break;
    case 0x05000000u: c[0] = (v & 31) * 255 / 31, c[1] = ((v >> 5) & 63) * 255 / 63, c[2] = (v >> 11) * 255 / 31, c[3] = 255; break;
    case 0x07000000u: c[0] = s[0], c[1] = s[1], c[2] = 0, c[3] = 0; break;
    case 0x09000000u: c[0] = s[1], c[1] = c[2] = c[3] = 0; break;
    case 0x98000000u: c[0] = s[0], c[1] = s[1], c[2] = s[2], c[3] = 255; break;
    case 0x00000000u: c[0] = s[0], c[1] = c[2] = c[3] = 0; break;
    default: c[0] = s[0], c[1] = s[1], c[2] = s[2], c[3] = s[3]; break;
    }
}

// swizzle de saída (Vita3K gxm_to_vulkan.cpp, translate_swizzle1/2/3): -1 = 0, -2 = 255, senão o componente
void apply_swizzle(int comps, uint32_t swz, const int c[4], uint8_t *d) {
    static const int s1[8][4] = {{0, -1, -1, -2}, {0, -1, -1, -1}, {0, -2, -2, -2}, {0, 0, 0, 0},
                                 {0, 0, 0, -1},   {0, 0, 0, -2},   {-1, -1, -1, 0}, {-2, -2, -2, 0}};
    static const int s2[8][4] = {{0, 1, -1, -2}, {0, 1, -1, -1}, {0, 0, 0, 1}, {1, 1, 1, 0},
                                 {0, 1, 0, 1},   {1, 0, -1, -1}, {0, 1, -1, -2}, {0, 1, -1, -2}};
    static const int s3[8][4] = {{0, 1, 2, -2}, {2, 1, 0, -2}, {0, 1, 2, -2}, {0, 1, 2, -2},
                                 {0, 1, 2, -2}, {0, 1, 2, -2}, {0, 1, 2, -2}, {0, 1, 2, -2}};
    if (comps == 4) {
        const uint8_t in[4] = {(uint8_t)c[0], (uint8_t)c[1], (uint8_t)c[2], (uint8_t)c[3]};
        swizzle4(in, swz, d);
        return;
    }
    const int(*t)[4] = comps == 1 ? s1 : comps == 2 ? s2 : s3;
    for (int i = 0; i < 4; i++) {
        const int k = t[swz & 7][i];
        d[i] = (uint8_t)(k == -1 ? 0 : k == -2 ? 255 : c[k]);
    }
}

// passo de linha de textura linear (tipo 3) ou com passo (tipo 6), em bytes, para bpp bytes por texel
uint32_t line_stride(const Info &t, uint32_t bpp) { return t.type == 6 ? t.stride : ((t.width + 7) & ~7u) * bpp; }
} // namespace

size_t data_size(const Info &t) {
    const uint32_t w = t.width, h = t.height, ty = t.type, fmt = t.base;
    if (!w || !h || w > 4096 || h > 4096) return 0;
    const bool swizzled = ty == 0 || ty == 1 || ty == 5 || ty == 7;
    if (fmt == 0x83000000u) {
        const size_t bw = (w + 3) / 4, bh = (h + 3) / 4;
        return (swizzled ? (size_t)pow2((uint32_t)bw) * pow2((uint32_t)bh) : bw * bh) * 8;
    }
    if (ty != 4 && (fmt == 0x80000000u || fmt == 0x81000000u || fmt == 0x82000000u || fmt == 0x83000000u)) {
        const bool bpp2 = (fmt == 0x80000000u || fmt == 0x82000000u);
        const size_t bx_sz = bpp2 ? 8 : 4;
        const size_t bw = (w + bx_sz - 1) / bx_sz, bh = (h + 3) / 4;
        if (swizzled) return (size_t)pow2((uint32_t)bw) * pow2((uint32_t)bh) * 8;
        if (ty == 4) {
            const size_t tx = bpp2 ? 4 : 8;
            return ((bw + tx - 1) / tx) * ((bh + 7) / 8) * (tx * 8) * 8;
        }
        return bw * bh * 8;
    }
    if (fmt == 0x85000000u || fmt == 0x86000000u || fmt == 0x87000000u) {
        const size_t bw = (w + 3) / 4, bh = (h + 3) / 4, bsize = fmt == 0x85000000u ? 8 : 16;
        return (swizzled ? (size_t)pow2((uint32_t)bw) * pow2((uint32_t)bh) : bw * bh) * bsize;
    }
    if (is_yuv420(fmt)) return (size_t)line_stride(t, 1) * h * 3 / 2;
    if (fmt == 0x94000000u) { // P4: dois texels por byte
        if (swizzled) return (size_t)pow2(w) * pow2(h) / 2;
        return (size_t)line_stride(t, 1) / 2 * h;
    }
    const size_t bpp = simple(fmt).bpp;
    if (!bpp) return 0;
    if (swizzled) return (size_t)pow2(w) * pow2(h) * bpp;
    if (ty == 4) return (size_t)((w + 31) / 32) * ((h + 31) / 32) * 1024 * bpp;
    return (size_t)line_stride(t, (uint32_t)bpp) * (h - 1) + (size_t)w * bpp;
}

bool decode(const uint8_t *guest, const Info &t, std::vector<uint8_t> &rgba) {
    const uint32_t w = t.width, h = t.height, ty = t.type, fmt = t.base;
    if (!w || !h || w > 4096 || h > 4096) return false;
    const bool swizzled = ty == 0 || ty == 1 || ty == 5 || ty == 7;
    rgba.assign((size_t)w * h * 4, 255);
    const uint8_t *src = guest + t.data;
    if (fmt == 0x83000000u) {
        const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
        const uint32_t pw = pow2(bw), ph = pow2(bh);
        auto read_w = [&](int bx, int by) -> uint64_t {
            const uint32_t ux = (uint32_t)((bx % (int)bw + (int)bw) % (int)bw);
            const uint32_t uy = (uint32_t)((by % (int)bh + (int)bh) % (int)bh);
            const size_t idx = swizzled ? zorder(ux, uy, pw, ph) : (size_t)uy * bw + ux;
            uint64_t w64 = 0;
            std::memcpy(&w64, src + idx * 8, 8);
            return w64;
        };
        auto dec_ab = [](uint64_t w64, int a[4], int b[4]) {
            if ((w64 >> 63) & 1) {
                a[0] = (int)((w64 >> 42) & 31) * 255 / 31;
                a[1] = (int)((w64 >> 37) & 31) * 255 / 31;
                a[2] = (int)((w64 >> 33) & 15) * 17;
                a[3] = 255;
                b[0] = (int)((w64 >> 58) & 31) * 255 / 31;
                b[1] = (int)((w64 >> 53) & 31) * 255 / 31;
                b[2] = (int)((w64 >> 48) & 31) * 255 / 31;
                b[3] = 255;
            } else {
                a[0] = (int)((w64 >> 40) & 15) * 17;
                a[1] = (int)((w64 >> 36) & 15) * 17;
                a[2] = (int)((w64 >> 33) & 7) * 255 / 7;
                a[3] = (int)((w64 >> 44) & 7) * 255 / 7;
                b[0] = (int)((w64 >> 56) & 15) * 17;
                b[1] = (int)((w64 >> 52) & 15) * 17;
                b[2] = (int)((w64 >> 48) & 15) * 17;
                b[3] = (int)((w64 >> 60) & 7) * 255 / 7;
            }
        };
        static const int mw[4] = {0, 3, 5, 8};
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < w; x++) {
                const int bx = (int)(x >> 2), by = (int)(y >> 2);
                const int px = (int)(x & 3), py = (int)(y & 3);
                const uint64_t w0 = read_w(bx, by);
                const bool hard = (w0 >> 47) & 1;
                const bool mod_flag = (w0 >> 32) & 1;
                const int mod = (int)((w0 >> ((py * 4 + px) * 2)) & 3);
                int ca[4], cb[4];
                if (hard) {
                    dec_ab(w0, ca, cb);
                } else {
                    const int ox = px < 2 ? -1 : 0, oy = py < 2 ? -1 : 0;
                    const int fx = px < 2 ? px + 2 : px - 2, fy = py < 2 ? py + 2 : py - 2;
                    int a00[4], b00[4], a10[4], b10[4], a01[4], b01[4], a11[4], b11[4];
                    dec_ab(read_w(bx + ox, by + oy), a00, b00);
                    dec_ab(read_w(bx + ox + 1, by + oy), a10, b10);
                    dec_ab(read_w(bx + ox, by + oy + 1), a01, b01);
                    dec_ab(read_w(bx + ox + 1, by + oy + 1), a11, b11);
                    for (int c = 0; c < 4; c++) {
                        ca[c] = ((4 - fx) * (4 - fy) * a00[c] + fx * (4 - fy) * a10[c] + (4 - fx) * fy * a01[c] + fx * fy * a11[c] + 8) >> 4;
                        cb[c] = ((4 - fx) * (4 - fy) * b00[c] + fx * (4 - fy) * b10[c] + (4 - fx) * fy * b01[c] + fx * fy * b11[c] + 8) >> 4;
                    }
                }
                uint8_t out[4];
                const bool is_opaque = (w0 >> 63) & 1;
                if (mod_flag && !is_opaque && !hard && mod == 2) {
                    out[0] = out[1] = out[2] = out[3] = 0;
                } else {
                    const int wb = mod_flag ? (mod == 0 ? 0 : mod == 1 ? 4 : 8) : mw[mod];
                    for (int c = 0; c < 4; c++)
                        out[c] = (uint8_t)((ca[c] * (8 - wb) + cb[c] * wb + 4) >> 3);
                }
                uint8_t *d = &rgba[((size_t)y * w + x) * 4];
                if (t.swizzle) swizzle4(out, t.swizzle, d);
                else std::memcpy(d, out, 4);
            }
        }
        return true;
    }
    if (ty != 4 && (fmt == 0x80000000u || fmt == 0x81000000u || fmt == 0x82000000u || fmt == 0x83000000u)) {
        const bool bpp2 = (fmt == 0x80000000u || fmt == 0x82000000u);
        const bool pvrt2 = (fmt == 0x82000000u || fmt == 0x83000000u);
        const uint32_t bx_sz = bpp2 ? 8 : 4;
        const uint32_t bw = std::max(1u, (w + bx_sz - 1) / bx_sz), bh = std::max(1u, (h + 3) / 4);
        const uint32_t pw = pow2(bw), ph = pow2(bh);
        const uint32_t tx = bpp2 ? 4 : 8, tw_blk = (bw + tx - 1) / tx;
        auto read_w = [&](int bx, int by) -> uint64_t {
            const uint32_t ux = (uint32_t)((bx % (int)bw + (int)bw) % (int)bw);
            const uint32_t uy = (uint32_t)((by % (int)bh + (int)bh) % (int)bh);
            size_t idx;
            if (swizzled) idx = zorder(ux, uy, pw, ph);
            else if (ty == 4) idx = (size_t)((ux / tx) + tw_blk * (uy >> 3)) * (tx * 8) + (ux & (tx - 1)) + ((uy & 7) << (bpp2 ? 2 : 3));
            else idx = (size_t)uy * bw + ux;
            uint64_t w64 = 0;
            std::memcpy(&w64, src + idx * 8, 8);
            return w64;
        };
        auto dec_ab = [&](uint64_t w64, int a[4], int b[4]) {
            if (pvrt2) {
                if ((w64 >> 63) & 1) {
                    a[0] = (int)((w64 >> 42) & 31) * 255 / 31;
                    a[1] = (int)((w64 >> 37) & 31) * 255 / 31;
                    a[2] = (int)((w64 >> 33) & 15) * 17;
                    a[3] = 255;
                    b[0] = (int)((w64 >> 58) & 31) * 255 / 31;
                    b[1] = (int)((w64 >> 53) & 31) * 255 / 31;
                    b[2] = (int)((w64 >> 48) & 31) * 255 / 31;
                    b[3] = 255;
                } else {
                    a[0] = (int)((w64 >> 40) & 15) * 17;
                    a[1] = (int)((w64 >> 36) & 15) * 17;
                    a[2] = (int)((w64 >> 33) & 7) * 255 / 7;
                    a[3] = (int)((w64 >> 44) & 7) * 255 / 7;
                    b[0] = (int)((w64 >> 56) & 15) * 17;
                    b[1] = (int)((w64 >> 52) & 15) * 17;
                    b[2] = (int)((w64 >> 48) & 15) * 17;
                    b[3] = (int)((w64 >> 60) & 7) * 255 / 7;
                }
            } else {
                const uint32_t ca_raw = (uint32_t)(w64 >> 32) & 0xFFFFu;
                const uint32_t cb_raw = (uint32_t)(w64 >> 48) & 0xFFFFu;
                if ((ca_raw >> 15) & 1) {
                    a[0] = (int)((ca_raw >> 10) & 31) * 255 / 31;
                    a[1] = (int)((ca_raw >> 5) & 31) * 255 / 31;
                    a[2] = (int)((ca_raw >> 1) & 15) * 17;
                    a[3] = 255;
                } else {
                    a[0] = (int)((ca_raw >> 8) & 15) * 17;
                    a[1] = (int)((ca_raw >> 4) & 15) * 17;
                    a[2] = (int)((ca_raw >> 1) & 7) * 255 / 7;
                    a[3] = (int)((ca_raw >> 12) & 7) * 255 / 7;
                }
                if ((cb_raw >> 15) & 1) {
                    b[0] = (int)((cb_raw >> 10) & 31) * 255 / 31;
                    b[1] = (int)((cb_raw >> 5) & 31) * 255 / 31;
                    b[2] = (int)(cb_raw & 31) * 255 / 31;
                    b[3] = 255;
                } else {
                    b[0] = (int)((cb_raw >> 8) & 15) * 17;
                    b[1] = (int)((cb_raw >> 4) & 15) * 17;
                    b[2] = (int)(cb_raw & 15) * 17;
                    b[3] = (int)((cb_raw >> 12) & 7) * 255 / 7;
                }
            }
        };
        static const int mw[4] = {0, 3, 5, 8};
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < w; x++) {
                const int bx = (int)(bpp2 ? (x >> 3) : (x >> 2)), by = (int)(y >> 2);
                const int px = (int)(bpp2 ? (x & 7) : (x & 3)), py = (int)(y & 3);
                const uint64_t w0 = read_w(bx, by);
                const bool hard = pvrt2 && ((w0 >> 47) & 1);
                const bool mod_flag = (w0 >> 32) & 1;
                int ca[4], cb[4];
                if (hard) {
                    dec_ab(w0, ca, cb);
                } else {
                    const int halfx = bpp2 ? 4 : 2;
                    const int ox = px < halfx ? -1 : 0, oy = py < 2 ? -1 : 0;
                    const int fx = px < halfx ? px + halfx : px - halfx;
                    const int fy = py < 2 ? py + 2 : py - 2;
                    int a00[4], b00[4], a10[4], b10[4], a01[4], b01[4], a11[4], b11[4];
                    dec_ab(read_w(bx + ox, by + oy), a00, b00);
                    dec_ab(read_w(bx + ox + 1, by + oy), a10, b10);
                    dec_ab(read_w(bx + ox, by + oy + 1), a01, b01);
                    dec_ab(read_w(bx + ox + 1, by + oy + 1), a11, b11);
                    const int sx = bpp2 ? 3 : 2;
                    const int div = 1 << (sx + 2);
                    const int mx = (1 << sx) - fx, my = 4 - fy;
                    for (int c = 0; c < 4; c++) {
                        ca[c] = (mx * my * a00[c] + fx * my * a10[c] + mx * fy * a01[c] + fx * fy * a11[c] + div / 2) >> (sx + 2);
                        cb[c] = (mx * my * b00[c] + fx * my * b10[c] + mx * fy * b01[c] + fx * fy * b11[c] + div / 2) >> (sx + 2);
                    }
                }
                int mod = 0;
                if (bpp2) {
                    if (mod_flag) {
                        const int bit = (py * 8 + px) & ~1;
                        mod = (int)((w0 >> bit) & 3);
                    } else {
                        mod = ((w0 >> (py * 8 + px)) & 1) ? 3 : 0;
                    }
                } else {
                    mod = (int)((w0 >> ((py * 4 + px) * 2)) & 3);
                }
                uint8_t out[4];
                const bool is_opaque = pvrt2 && ((w0 >> 63) & 1);
                if (mod_flag && mod == 2 && ((pvrt2 && !is_opaque && !hard) || !bpp2)) {
                    if (pvrt2) out[0] = out[1] = out[2] = out[3] = 0;
                    else {
                        for (int c = 0; c < 3; c++) out[c] = (uint8_t)((ca[c] + cb[c]) >> 1);
                        out[3] = 0;
                    }
                } else {
                    const int wb = mod_flag ? (mod == 0 ? 0 : mod == 1 ? 4 : 8) : mw[mod];
                    for (int c = 0; c < 4; c++)
                        out[c] = (uint8_t)((ca[c] * (8 - wb) + cb[c] * wb + 4) >> 3);
                }
                uint8_t *d = &rgba[((size_t)y * w + x) * 4];
                if (t.swizzle) swizzle4(out, t.swizzle, d);
                else std::memcpy(d, out, 4);
            }
        }
        return true;
    }
    if (fmt == 0x85000000u || fmt == 0x86000000u || fmt == 0x87000000u) {
        const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4, bsize = fmt == 0x85000000u ? 8 : 16;
        const uint32_t pw = pow2(bw), ph = pow2(bh);
        uint8_t px[16][4];
        for (uint32_t by = 0; by < bh; by++)
            for (uint32_t bx = 0; bx < bw; bx++) {
                const uint8_t *b = src + (size_t)(swizzled ? zorder(bx, by, pw, ph) : by * bw + bx) * bsize;
                if (fmt == 0x85000000u) {
                    bc1(b, true, px);
                } else {
                    bc1(b + 8, false, px);
                    if (fmt == 0x86000000u)
                        for (int i = 0; i < 16; i++) px[i][3] = (uint8_t)(((b[i / 2] >> (4 * (i % 2))) & 15) * 17);
                    else
                        bc3_alpha(b, px);
                }
                for (int i = 0; i < 16; i++) {
                    const uint32_t x = bx * 4 + i % 4, y = by * 4 + i / 4;
                    if (x >= w || y >= h) continue;
                    // BCn também tem swizzle de 4 canais (Vita3K aplica o mesmo do U8U8U8U8): no ARGB vermelho e azul
                    // trocam. O GoW só usava o padrão; o SFxT usa os outros (Ryu roxo na história).
                    uint8_t *d = &rgba[((size_t)y * w + x) * 4];
                    if (t.swizzle) swizzle4(px[i], t.swizzle, d);
                    else std::memcpy(d, px[i], 4);
                }
            }
        return true;
    }
    if (is_yuv420(fmt)) {
        // quadros de vídeo (linear): Y com o passo da textura; o croma começa em passo*altura (P2: UV intercalado,
        // P3: U e V em planos de meio passo). Swizzle: 0/2 YUV, 1/3 YVU; CSC0 = BT.601, CSC1 = BT.709 (faixa limitada).
        const uint32_t st = line_stride(t, 1);
        const bool yvu = t.swizzle & 1, bt709 = t.swizzle & 2, p2 = fmt == 0x90000000u;
        // o vídeo de fundo dos menus troca de quadro 30 vezes por segundo: as decisões fixas saem do laço (o compilador
        // vetoriza, NEON no celular); a conta é a mesma de antes, pixel a pixel (tools/fsr_cmp/yuv_cmp.cpp confere)
        if (p2) yuv420_linhas<true>(src, st, w, h, yvu, bt709, rgba.data());
        else yuv420_linhas<false>(src, st, w, h, yvu, bt709, rgba.data());
        return true;
    }
    const bool p4 = fmt == 0x94000000u;
    const Fmt f = p4 ? Fmt{1, 4} : simple(fmt);
    if (!f.bpp) return false;
    const uint32_t bpp = f.bpp;
    const uint32_t pw = pow2(w), ph = pow2(h), tw = (w + 31) / 32;
    const uint32_t stride = line_stride(t, bpp);
    const uint8_t *pal = (fmt == 0x95000000u || p4) ? guest + t.palette : nullptr;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            size_t idx; // em texels
            if (swizzled)
                idx = zorder(x, y, pw, ph);
            else if (ty == 4)
                idx = (((x >> 5) + tw * (y >> 5)) << 10) | (x & 31) | ((y & 31) << 5);
            else
                idx = (size_t)y * (stride / bpp) + x;
            uint8_t *d = &rgba[((size_t)y * w + x) * 4];
            if (p4) {
                const uint8_t b = src[idx / 2];
                swizzle4(pal + 4 * ((idx & 1) ? (b >> 4) : (b & 15)), t.swizzle, d);
                continue;
            }
            const uint8_t *s = src + idx * bpp;
            if (fmt == 0x95000000u) {
                swizzle4(pal + 4 * s[0], t.swizzle, d);
                continue;
            }
            int c[4];
            unpack(fmt, s, c);
            apply_swizzle((int)f.comps, t.swizzle, c, d);
        }
    return true;
}

bool known(uint32_t fmt) {
    return simple(fmt).bpp || is_yuv420(fmt) || fmt == 0x94000000u || fmt == 0x80000000u || fmt == 0x81000000u || fmt == 0x82000000u || fmt == 0x83000000u || fmt == 0x85000000u || fmt == 0x86000000u ||
           fmt == 0x87000000u;
}

static Info face_info(const Info &t) {
    Info f = t;
    f.type = t.type == 7 ? 5 : 0; // cada face é uma textura swizzled comum
    return f;
}
static size_t face_stride(const Info &t, uint32_t levels) {
    const Info f = face_info(t);
    size_t n = 0;
    for (uint32_t l = 0; l < levels; l++) {
        Info m = f;
        m.width = std::max(1u, t.width >> l), m.height = std::max(1u, t.height >> l);
        n += data_size(m);
    }
    return (n + 1023) & ~(size_t)1023;
}
size_t cube_size(const Info &t, uint32_t levels) {
    if (!levels) levels = 1;
    return face_stride(t, levels) * 5 + data_size(face_info(t));
}
bool decode_cube(const uint8_t *guest, const Info &t, uint32_t levels, std::vector<uint8_t> &rgba) {
    if (!levels) levels = 1;
    const size_t stride = face_stride(t, levels), face = (size_t)t.width * t.height * 4;
    rgba.assign(face * 6, 255);
    std::vector<uint8_t> px;
    for (uint32_t k = 0; k < 6; k++) {
        Info f = face_info(t);
        f.data = t.data + (uint32_t)(stride * k);
        if (!decode(guest, f, px) || px.size() < face) return false;
        std::memcpy(rgba.data() + face * k, px.data(), face);
    }
    return true;
}

} // namespace gxmtex

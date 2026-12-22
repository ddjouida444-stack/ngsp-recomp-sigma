// Chave das texturas dos packs feitos para o Vita3K (PNG com o nome = 16 dígitos hexadecimais da chave).
// Implementação própria do esquema de nomes do Vita3K (descrito em palavras, conferido no código dele):
//   chave = metadados XOR XXH3-64(bytes crus do primeiro nível na memória do guest) [XOR XXH3-64(paleta)]
//   metadados = (uint32)(largura << 16 | altura) | (gamma != 0) << 32 | swizzle de componentes << 33,
//   com largura/altura alinhadas ao bloco do formato (4x4 nos BCn...). Só os pixels visíveis entram: textura
//   linear com sobra no passo vai linha a linha; tiled só os pixels dentro da imagem; swizzled de tamanho que
//   não é potência de 2 só os quadrantes que caem na imagem.
#include "vitart.h"

#include <bit>
#include <cstdint>

#define XXH_INLINE_ALL
#define XXH_STATIC_LINKING_ONLY
#include "../../third_party/xxhash/xxhash.h"

namespace vt::v3k {
namespace {

// tipos (3 bits do topo da palavra 1)
enum { T_SWIZZLED = 0, T_CUBE = 2, T_LINEAR = 3, T_TILED = 4, T_SWIZZLED_ARB = 5, T_LINEAR_STRIDED = 6, T_CUBE_ARB = 7 };

uint32_t alinha(uint32_t v, uint32_t a) { return (v + (a - 1)) & ~(a - 1); }
uint32_t alinha_baixo(uint32_t v, uint32_t a) { return v & ~(a - 1); }
bool pot2(uint32_t v) { return (v & (v - 1)) == 0; }

// bits por pixel do formato base (valor com o bit 31, máscara 0x9F000000)
uint32_t bpp(uint32_t f) {
    switch (f) {
    case 0x80000000: case 0x82000000: return 2;                                     // PVRT 2bpp
    case 0x81000000: case 0x83000000: case 0x85000000: case 0x88000000:
    case 0x89000000: case 0x94000000: return 4;                                     // PVRT 4bpp, BC1, BC4, P4
    case 0x86000000: case 0x87000000: case 0x8A000000: case 0x8B000000:
    case 0x95000000: case 0x00000000: case 0x01000000: return 8;                    // BC2/3/5, P8, U8, S8
    case 0x90000000: case 0x91000000: return 12;                                    // YUV420
    case 0x02000000: case 0x03000000: case 0x04000000: case 0x05000000: case 0x06000000: case 0x07000000:
    case 0x08000000: case 0x09000000: case 0x0A000000: case 0x0B000000: case 0x92000000: return 16;
    case 0x98000000: case 0x99000000: return 24;                                    // U8U8U8, S8S8S8
    case 0x0C000000: case 0x0D000000: case 0x0E000000: case 0x0F000000: case 0x10000000: case 0x11000000:
    case 0x12000000: case 0x13000000: case 0x14000000: case 0x15000000: case 0x17000000: case 0x18000000:
    case 0x19000000: case 0x1A000000: case 0x9A000000: return 32;
    case 0x1B000000: case 0x1C000000: case 0x1D000000: case 0x1E000000: case 0x1F000000: return 64;
    default: return 1;
    }
}
void bloco(uint32_t f, uint32_t &bw, uint32_t &bh) {
    bw = bh = 1;
    switch (f) {
    case 0x85000000: case 0x86000000: case 0x87000000: case 0x88000000: case 0x89000000: case 0x8A000000:
    case 0x8B000000: case 0x94000000: case 0x81000000: case 0x83000000: bw = bh = 4; break; // BCn, P4, PVRT 4bpp
    case 0x80000000: case 0x82000000: bw = 8, bh = 4; break;                                // PVRT 2bpp
    case 0x92000000: bw = 2, bh = 1; break;                                                 // YUV422
    case 0x90000000: case 0x91000000: bw = bh = 2; break;                                   // YUV420
    default: break;
    }
}

// swizzled de tamanho arbitrário: quadtree; um quadrante inteiro dentro da imagem entra de uma vez
void quadrantes(XXH3_state_t *st, const uint8_t *d, uint32_t w, uint32_t h, uint32_t qw, uint32_t qh, uint32_t bytes) {
    if (w >= qw && h >= qh) {
        XXH3_64bits_update(st, d, bytes);
        return;
    }
    const uint32_t mw = qw / 2, mh = qh / 2, q = bytes / 4;
    quadrantes(st, d, w, h, mw, mh, q);
    if (h > mh) quadrantes(st, d + q, w, h - mh, mw, mh, q);
    if (w > mw) quadrantes(st, d + 2 * q, w - mw, h, mw, mh, q);
    if (w > mw && h > mh) quadrantes(st, d + 3 * q, w - mw, h - mh, mw, mh, q);
}

// tiled (ladrilhos de 32x32 guardados em sequência): só os pixels visíveis de cada ladrilho
void ladrilhos(XXH3_state_t *st, const uint8_t *d, uint32_t w, uint32_t h, uint32_t bh, uint32_t bpp_) {
    const uint32_t wa = alinha_baixo(w, 32), ha = alinha_baixo(h, 32);
    const uint32_t linhas_bloco = 32 / bh, linha_ladrilho = (32 * bh * bpp_) / 8;
    if (w == wa) {
        const uint32_t n = (w * ha * bpp_) / 8;
        XXH3_64bits_update(st, d, n);
        d += n;
    } else {
        for (uint32_t ty = 0; ty < ha / 32; ty++) {
            const uint32_t cheio = (wa * 32 * bpp_) / 8;
            XXH3_64bits_update(st, d, cheio);
            d += cheio;
            for (uint32_t l = 0; l < linhas_bloco; l++) { // ladrilho da borda direita: só a parte dentro
                XXH3_64bits_update(st, d, ((w & 31) * bh * bpp_) / 8);
                d += linha_ladrilho;
            }
        }
    }
    if (h == ha) return;
    const uint32_t ladrilho = (32 * 32 * bpp_) / 8, usado = (32 * (h & 31) * bpp_) / 8;
    for (uint32_t tx = 0; tx < wa / 32; tx++) { // fileira de baixo: só as linhas dentro
        XXH3_64bits_update(st, d, usado);
        d += ladrilho;
    }
    if (w == wa) return;
    const uint32_t fim = ((w & 31) * bh * bpp_) / 8, n = (h & 31) / bh; // canto de baixo à direita
    for (uint32_t l = 0; l < n; l++) {
        XXH3_64bits_update(st, d, fim);
        d += linha_ladrilho;
    }
}

} // namespace

// d: descritor SceGxmTexture (4 palavras). 0 = sem dados.
uint64_t hash(const uint32_t d[4]) {
    const uint32_t tipo = d[1] >> 29;
    const uint32_t formato = (((d[1] >> 24) & 0x1F) << 24) | (d[0] & 0x80000000u); // base + format0
    const uint32_t dados = d[2] & ~3u;
    if (!dados) return 0;
    uint32_t w, h;
    if (tipo == T_SWIZZLED || tipo == T_CUBE) w = 1u << ((d[1] >> 16) & 0xF), h = 1u << (d[1] & 0xF);
    else w = ((d[1] >> 12) & 0xFFF) + 1, h = (d[1] & 0xFFF) + 1;
    uint32_t bw, bh;
    bloco(formato, bw, bh);
    w = alinha(w, bw), h = alinha(h, bh);
    const uint32_t gamma = (d[0] >> 27) & 3, swz = (d[3] >> 28) & 7;
    uint64_t chave = (uint64_t)(uint32_t)(w << 16 | h) | (uint64_t)(gamma != 0) << 32 | (uint64_t)swz << 33;

    const uint32_t paleta = (d[3] & 0x3FFFFFFu) << 6;
    if (formato == 0x94000000u) { // P4: 16 cores; daqui em diante o "bloco" é 2x1
        if (paleta) chave ^= XXH3_64bits(ptr<uint8_t>(paleta), 16 * 4);
        bw = 2, bh = 1;
    } else if (formato == 0x95000000u) { // P8: 256 cores
        if (paleta) chave ^= XXH3_64bits(ptr<uint8_t>(paleta), 256 * 4);
    }
    const uint8_t *px = ptr<uint8_t>(dados);
    if (formato == 0x90000000u || formato == 0x91000000u || formato == 0x92000000u) { // YUV: o primeiro nível inteiro
        const uint32_t n = formato == 0x92000000u ? w * h * 2 : (w * h * 3) / 2;
        return chave ^ XXH3_64bits(px, n);
    }
    const uint32_t b = bpp(formato);
    bool contiguo = true;
    uint32_t passo_px = w;
    switch (tipo) {
    case T_LINEAR_STRIDED: {
        const uint32_t passo_bytes = (((d[0] >> 9) & 1) | (((d[0] >> 10) & 3) << 1) | (((d[0] >> 17) & 0xF) << 3) |
                                      (((d[0] >> 21) & 0x3F) << 7) | (((d[0] >> 1) & 3) << 13)) + 1;
        passo_px = (passo_bytes * 4 * 8) / b;
        contiguo = passo_px == w;
        break;
    }
    case T_LINEAR: passo_px = alinha(w, 8), contiguo = passo_px == w; break;
    case T_SWIZZLED_ARB: case T_CUBE_ARB: contiguo = pot2(w) && pot2(h); break;
    case T_TILED: passo_px = alinha(w, 32), contiguo = (w & 31) == 0 && (h & 31) == 0; break;
    default: break;
    }
    if (contiguo) return chave ^ XXH3_64bits(px, (size_t)w * h * b / 8);

    XXH3_state_t st;
    XXH3_INITSTATE(&st);
    XXH3_64bits_reset(&st);
    if (tipo == T_LINEAR || tipo == T_LINEAR_STRIDED) {
        const uint32_t passo = (passo_px * bh * b) / 8, linha = (w * bh * b) / 8;
        for (uint32_t y = 0; y < h / bh; y++, px += passo) XXH3_64bits_update(&st, px, linha);
    } else if (tipo == T_TILED) {
        ladrilhos(&st, px, w, h, bh, b);
    } else {
        const uint32_t qw = std::bit_ceil(w), qh = std::bit_ceil(h);
        quadrantes(&st, px, w, h, qw, qh, (uint32_t)(((uint64_t)qw * qh * b) / 8));
    }
    return chave ^ XXH3_64bits_digest(&st);
}

} // namespace vt::v3k

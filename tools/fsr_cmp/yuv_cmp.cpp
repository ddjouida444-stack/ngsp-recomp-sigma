// Confere a conversão YUV420 -> RGBA do gxm_tex.cpp (gxmtex::decode) contra a versão antiga (laço por pixel,
// copiada abaixo como estava), byte a byte, em dados aleatórios, e mede as duas.
//   clang++ -O2 -std=c++17 -I runtime/vitart tools/fsr_cmp/yuv_cmp.cpp runtime/vitart/gxm_tex.cpp -o yuv_cmp.exe
#include "gxm_tex.h"
#include <chrono>
#include <cstdio>
#include <random>
#include <utility>
#include <vector>

static uint32_t passo(const gxmtex::Info &t) { return t.type == 6 ? t.stride : ((t.width + 7) & ~7u); }

// a versão anterior, sem mudança
static void antigo(const uint8_t *src, const gxmtex::Info &t, std::vector<uint8_t> &rgba) {
    const uint32_t w = t.width, h = t.height, fmt = t.base;
    rgba.assign((size_t)w * h * 4, 255);
    const uint32_t st = passo(t);
    const uint8_t *Y = src, *C = src + (size_t)st * h;
    const bool yvu = t.swizzle & 1, bt709 = t.swizzle & 2;
    const int kr = bt709 ? 459 : 409, kgu = bt709 ? 55 : 100, kgv = bt709 ? 136 : 208, kb = bt709 ? 541 : 516;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            int u, v;
            if (fmt == 0x90000000u) {
                const uint8_t *p = C + (size_t)(y / 2) * st + (x & ~1u);
                u = p[0], v = p[1];
            } else {
                const uint8_t *pu = C + (size_t)(y / 2) * (st / 2) + x / 2;
                u = pu[0], v = pu[(size_t)(st / 2) * (h / 2)];
            }
            if (yvu) std::swap(u, v);
            const int Yv = 298 * (Y[(size_t)y * st + x] - 16) + 128;
            u -= 128, v -= 128;
            auto cl = [](int q) { return (uint8_t)(q < 0 ? 0 : q > 65535 ? 255 : q >> 8); };
            uint8_t *d = &rgba[((size_t)y * w + x) * 4];
            d[0] = cl(Yv + kr * v), d[1] = cl(Yv - kgu * u - kgv * v), d[2] = cl(Yv + kb * u), d[3] = 255;
        }
}

int main() {
    struct Caso { uint32_t fmt, w, h, type, stride; } casos[] = {
        {0x90000000u, 960, 544, 6, 960}, {0x90000000u, 752, 416, 6, 768}, {0x90000000u, 961, 545, 6, 976},
        {0x90000000u, 640, 360, 3, 0},   {0x91000000u, 960, 544, 6, 960}, {0x91000000u, 750, 418, 6, 768},
        {0x91000000u, 333, 211, 3, 0},
    };
    std::mt19937 rng(77);
    bool ok = true;
    for (const Caso &k : casos)
        for (uint32_t sw = 0; sw < 4; sw++) {
            gxmtex::Info t;
            t.base = k.fmt, t.width = k.w, t.height = k.h, t.type = k.type, t.stride = k.stride, t.swizzle = sw, t.data = 0;
            const uint32_t st = passo(t);
            std::vector<uint8_t> mem((size_t)st * k.h * 2 + 4096);
            for (auto &b : mem) b = (uint8_t)rng();
            std::vector<uint8_t> a, n;
            const int vezes = 20;
            auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < vezes; i++) antigo(mem.data(), t, a);
            auto t1 = std::chrono::steady_clock::now();
            bool dec = true;
            for (int i = 0; i < vezes; i++) dec &= gxmtex::decode(mem.data(), t, n);
            auto t2 = std::chrono::steady_clock::now();
            const bool igual = dec && a == n;
            ok &= igual;
            std::printf("%s %4ux%-4u tipo %u swizzle %u: %s | antigo %.3f ms, novo %.3f ms\n", k.fmt == 0x90000000u ? "P2" : "P3", k.w, k.h, k.type, sw,
                        igual ? "igual" : "DIFERENTE", std::chrono::duration<double, std::milli>(t1 - t0).count() / vezes,
                        std::chrono::duration<double, std::milli>(t2 - t1).count() / vezes);
        }
    std::printf(ok ? "IGUAL BYTE A BYTE EM TODOS OS CASOS\n" : "HÁ DIFERENÇA\n");
    return ok ? 0 : 1;
}

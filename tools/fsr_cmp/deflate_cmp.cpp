// Confere o deflate do carregador de mods (games/sfxt/mods.cpp): comprime e descomprime com o stb (o mesmo do runtime),
// byte a byte, em dados variados e nos arquivos dados na linha de comando.
//   clang++ -O2 -std=c++17 -I runtime/vitart -I third_party/stb tools/fsr_cmp/deflate_cmp.cpp games/sfxt/mods.cpp -o deflate_cmp.exe
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#include "vitart.h"
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace vt {
void logf(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    std::vprintf(fmt, a);
    va_end(a);
    std::printf("\n");
}
std::string app_path() { return "."; }
std::string data_path() { return "."; }
void watch_import(ImportWatch) {}
std::vector<uint8_t> mods_deflate(const std::vector<uint8_t> &in);
} // namespace vt

static bool confere(const char *nome, const std::vector<uint8_t> &d) {
    const std::vector<uint8_t> z = vt::mods_deflate(d);
    int got = 0;
    char *u = stbi_zlib_decode_malloc_guesssize_headerflag((const char *)z.data(), (int)z.size(), (int)d.size() + 1, &got, 0);
    const bool ok = u && got == (int)d.size() && std::equal(d.begin(), d.end(), (const uint8_t *)u);
    std::printf("%-40s %9zu -> %9zu bytes: %s\n", nome, d.size(), z.size(), ok ? "igual" : "DIFERENTE");
    free(u);
    return ok;
}

int main(int argc, char **argv) {
    bool ok = true;
    std::mt19937 r(5);
    std::vector<uint8_t> v;
    ok &= confere("vazio", v);
    v = {42};
    ok &= confere("1 byte", v);
    v.assign(100000, 7);
    ok &= confere("repetido", v);
    v.resize(300000);
    for (auto &x : v) x = (uint8_t)r();
    ok &= confere("aleatório", v);
    for (size_t i = 0; i < v.size(); i++) v[i] = (uint8_t)((i * 31) ^ (i >> 7) ^ (r() & 3));
    ok &= confere("misto", v);
    for (int i = 1; i < argc; i++) {
        std::ifstream f(argv[i], std::ios::binary);
        std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        ok &= confere(argv[i], d);
    }
    std::printf(ok ? "TUDO IGUAL\n" : "HÁ DIFERENÇA\n");
    return ok ? 0 : 1;
}

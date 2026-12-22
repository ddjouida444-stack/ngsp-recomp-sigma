// aviso de troféu e painel de opções no tema do SFxT, desenhados na mão (GDI)
#include "trophy_banner.h"

#include <algorithm>
#include <cmath>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#pragma comment(lib, "gdi32.lib")

#define STBI_ONLY_PNG
#include "stb_image.h" // implementação em hle_gxm.cpp

namespace gvk {

static std::wstring widen(const std::string &s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

static HFONT make_font(int px, int weight) {
    return CreateFontW(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                       ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

static HFONT make_font_it(int px, int weight) {
    return CreateFontW(-px, 0, 0, 0, weight, TRUE, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                       ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

// Aviso de troféu no tema do SFxT (o mesmo visual do menu de gráficos): faixa inclinada de jogo de luta, preto puxando
// para o vinho com riscos diagonais, friso laranja em cima e na cor do nível embaixo, barra inclinada na cor do nível à
// esquerda, ícone emoldurado, "TROFÉU DESBLOQUEADO" em itálico sobre a faixa dourada, o nível à direita e o nome grande.
// A forma sai dos trechos de cada linha (row_from/row_to): o renderizador copia sem misturar, então tudo dentro é opaco.
bool render_trophy_banner(const TrophyBanner &t, uint32_t screen_h, BannerImage &out) {
    const double k = std::max(0.75, screen_h / 544.0);
    const int W = (int)(430 * k), H = (int)(74 * k) & ~1, inc = (int)(18 * k), icon = (int)(52 * k); // altura par: ver radius
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = W, bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1, bi.bmiHeader.biBitCount = 32, bi.bmiHeader.biCompression = BI_RGB;
    void *bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) return DeleteDC(dc), false;
    HGDIOBJ oldbmp = SelectObject(dc, bmp);
    uint32_t *px = static_cast<uint32_t *>(bits);
    auto mix = [](uint32_t a, uint32_t b, double f) { // 0xRRGGBB
        f = std::clamp(f, 0.0, 1.0);
        auto c = [&](int sh) { return (uint32_t)(((a >> sh) & 255) * (1 - f) + ((b >> sh) & 255) * f + 0.5) << sh; };
        return c(16) | c(8) | c(0);
    };
    const uint32_t nivel = t.tier == 'P' ? 0x9fc6f0 : t.tier == 'G' ? 0xf0c24a : t.tier == 'S' ? 0xc9ced6 : 0xd6884a;
    // borda esquerda da faixa em cada linha (a inclinação)
    auto esq = [&](int y) { return (int)std::lround(inc * (1.0 - (double)y / std::max(1, H - 1))); };
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint32_t c = mix(0x0b0b10, 0x2a0d08, (double)x / W * 0.8 + (double)y / H * 0.2);
            const int d = (x + y) % (int)(46 * k); // riscos diagonais de velocidade, só na metade direita
            if (x > W / 2 && d < (int)(3 * k)) c = mix(c, 0x5a1a0c, 0.55 * (double)(x - W / 2) / (W / 2));
            px[(size_t)y * W + x] = c;
        }
    const int friso = std::max(2, (int)(2 * k));
    for (int y = 0; y < friso; y++)
        for (int x = 0; x < W; x++) px[(size_t)y * W + x] = 0xe2501c, px[(size_t)(H - 1 - y) * W + x] = nivel;
    // barra inclinada na cor do nível, colada à borda esquerda
    const int barra = (int)(7 * k);
    for (int y = 0; y < H; y++)
        for (int x = esq(y); x < esq(y) + barra && x < W; x++) px[(size_t)y * W + x] = mix(nivel, 0xffffff, 0.25 * (1.0 - (double)y / H));
    // ícone emoldurado
    const int ix = inc + barra + (int)(10 * k), iy = (H - icon) / 2, mold = std::max(2, (int)(2 * k));
    for (int y = iy - mold; y < iy + icon + mold; y++)
        for (int x = ix - mold; x < ix + icon + mold; x++)
            if (y >= 0 && y < H && x >= 0 && x < W) px[(size_t)y * W + x] = nivel;
    int iw = 0, ih = 0, ic = 0;
    stbi_uc *img = t.icon_png.empty() ? nullptr
                                      : stbi_load_from_memory(t.icon_png.data(), (int)t.icon_png.size(), &iw, &ih, &ic, 4);
    for (int y = 0; y < icon; y++)
        for (int x = 0; x < icon; x++) {
            uint32_t c = 0x14090a;
            if (img) {
                const float fx = (x + 0.5f) * iw / icon - 0.5f, fy = (y + 0.5f) * ih / icon - 0.5f;
                const int x0 = std::clamp((int)fx, 0, iw - 1), y0 = std::clamp((int)fy, 0, ih - 1);
                const int x1 = std::min(x0 + 1, iw - 1), y1 = std::min(y0 + 1, ih - 1);
                const float ax = std::clamp(fx - x0, 0.f, 1.f), ay = std::clamp(fy - y0, 0.f, 1.f);
                float v[4];
                for (int ch = 0; ch < 4; ch++) {
                    auto at = [&](int xx, int yy) { return (float)img[((size_t)yy * iw + xx) * 4 + ch]; };
                    v[ch] = (at(x0, y0) * (1 - ax) + at(x1, y0) * ax) * (1 - ay) + (at(x0, y1) * (1 - ax) + at(x1, y1) * ax) * ay;
                }
                const float a = v[3] / 255.f;
                const uint32_t R = (uint32_t)(v[0] * a + 0x14 * (1 - a)), G = (uint32_t)(v[1] * a + 0x09 * (1 - a)),
                               B = (uint32_t)(v[2] * a + 0x0a * (1 - a));
                c = R << 16 | G << 8 | B;
            }
            px[(size_t)(iy + y) * W + ix + x] = c;
        }
    if (img) stbi_image_free(img);
    // faixa dourada sob o título (amarelo claro -> laranja -> some no fundo)
    const int tx = ix + icon + (int)(14 * k), fy0 = (int)(30 * k), fy1 = fy0 + std::max(2, (int)(3 * k));
    const int fx1 = W - (int)(16 * k);
    for (int x = tx; x < fx1; x++) {
        const double f = (double)(x - tx) / std::max(1, fx1 - tx);
        const uint32_t ouro = f < 0.45 ? mix(0xffe27a, 0xf3a51c, f / 0.45) : mix(0xf3a51c, 0xd9561a, (f - 0.45) / 0.35);
        for (int y = fy0; y < fy1; y++) px[(size_t)y * W + x] = mix(px[(size_t)y * W + x], ouro, f < 0.8 ? 1.0 : 1.0 - (f - 0.8) / 0.2);
    }
    // textos
    SetBkMode(dc, TRANSPARENT);
    const char *nome_nivel = t.tier == 'P' ? "PLATINA" : t.tier == 'G' ? "OURO" : t.tier == 'S' ? "PRATA" : "BRONZE";
    HFONT f1 = make_font_it((int)(14 * k), FW_HEAVY), f2 = make_font_it((int)(20 * k), FW_BOLD), f3 = make_font_it((int)(13 * k), FW_HEAVY);
    HGDIOBJ of = SelectObject(dc, f1);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT r1{tx, (int)(9 * k), fx1, fy0};
    DrawTextW(dc, L"TROFÉU DESBLOQUEADO", -1, &r1, DT_LEFT | DT_BOTTOM | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, f3);
    SetTextColor(dc, RGB((nivel >> 16) & 255, (nivel >> 8) & 255, nivel & 255));
    DrawTextW(dc, widen(nome_nivel).c_str(), -1, &r1, DT_RIGHT | DT_BOTTOM | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, f2);
    SetTextColor(dc, RGB(255, 246, 236));
    RECT r2{tx, fy1 + (int)(4 * k), W - (int)(12 * k), H - friso - (int)(4 * k)};
    DrawTextW(dc, widen(t.name).c_str(), -1, &r2, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, of);
    DeleteObject(f1), DeleteObject(f2), DeleteObject(f3);
    GdiFlush();

    out.w = (uint32_t)W, out.h = (uint32_t)H, out.radius = (uint32_t)H / 2; // o compositor usa os trechos nas "radius" linhas de cima e de baixo: todas
    out.px.assign(px, px + (size_t)W * H);
    for (uint32_t &q : out.px) q |= 0xFF000000u;
    out.row_from.assign(H, 0), out.row_to.assign(H, (uint32_t)W);
    for (int y = 0; y < H; y++) out.row_from[y] = (uint32_t)esq(y), out.row_to[y] = (uint32_t)(W - (inc - esq(y)));
    SelectObject(dc, oldbmp), DeleteObject(bmp), DeleteDC(dc);
    return true;
}

// Painel do menu de opções (menu_opcoes.h): caixa escura com friso laranja, título, itens com o valor à direita
// entre setas, o selecionado numa faixa laranja e a dica dele embaixo.
bool render_menu_panel(const vt::menu::Painel &p, uint32_t screen_h, BannerImage &out) {
    // No estilo das telas de menu do SFxT: título grande em branco com a faixa dourada embaixo, itens em branco com
    // a faixa dourada (amarelo -> laranja -> some) no escolhido e texto escuro em cima dela, valores entre setas
    // laranja como nas opções do Arcade, frisos finos laranja-avermelhados e a faixa de descrição embaixo.
    const int n = (int)p.nomes.size();
    // pela altura da tela, limitada para o painel caber (140 + 36 por item unidades)
    const double k = std::min(std::max(0.75, screen_h / 544.0), screen_h * 0.94 / (140.0 + 36.0 * n));
    const int W = (int)(600 * k), pad = (int)(22 * k), row = (int)(36 * k), title_h = (int)(62 * k), hint_h = (int)(58 * k);
    const int H = title_h + (int)(10 * k) + row * n + (int)(10 * k) + hint_h, r = (int)(6 * k);
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = W, bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1, bi.bmiHeader.biBitCount = 32, bi.bmiHeader.biCompression = BI_RGB;
    void *bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) return DeleteDC(dc), false;
    HGDIOBJ oldbmp = SelectObject(dc, bmp);
    uint32_t *px = static_cast<uint32_t *>(bits);
    auto fill = [&](int x0, int y0, int x1, int y1, uint32_t rgb) { // rgb 0xRRGGBB
        for (int y = std::max(0, y0); y < std::min(H, y1); y++)
            for (int x = std::max(0, x0); x < std::min(W, x1); x++) px[(size_t)y * W + x] = rgb;
    };
    auto mix = [](uint32_t a, uint32_t b, double t) {
        t = std::clamp(t, 0.0, 1.0);
        auto c = [&](int sh) { return (uint32_t)(((a >> sh) & 255) * (1 - t) + ((b >> sh) & 255) * t + 0.5) << sh; };
        return c(16) | c(8) | c(0);
    };
    // fundo: quase preto, puxando para o vinho embaixo
    for (int y = 0; y < H; y++) fill(0, y, W, y + 1, mix(0x0b0b10, 0x1c0a0a, (double)y / H));
    // faixa dourada (título e item escolhido): amarelo claro -> laranja -> some no fundo
    auto faixa = [&](int y0, int y1, int x0, int x1) {
        for (int x = x0; x < x1; x++) {
            const double t = (double)(x - x0) / std::max(1, x1 - x0);
            const uint32_t ouro = t < 0.45 ? mix(0xffe27a, 0xf3a51c, t / 0.45) : mix(0xf3a51c, 0xd9561a, (t - 0.45) / 0.35);
            for (int y = y0; y < y1; y++) {
                const uint32_t fundo = px[(size_t)std::clamp(y, 0, H - 1) * W + std::clamp(x, 0, W - 1)];
                const double vy = 1.0 - std::abs((y - (y0 + y1) / 2.0) / ((y1 - y0) / 2.0)) * 0.25; // brilho no meio
                fill(x, y, x + 1, y + 1, mix(fundo, mix(0x000000, ouro, vy), t < 0.8 ? 1.0 : 1.0 - (t - 0.8) / 0.2));
            }
        }
    };
    const int friso = std::max(2, (int)(2 * k));
    fill(0, 0, W, friso, 0xe2501c);
    fill(0, H - friso, W, H, 0xe2501c);
    faixa(title_h - (int)(12 * k), title_h - (int)(4 * k), 0, (int)(W * 0.62));
    const int sel = std::clamp(p.sel, 0, n - 1);
    const int y_itens = title_h + (int)(10 * k);
    faixa(y_itens + row * sel + (int)(2 * k), y_itens + row * sel + row - (int)(2 * k), 0, W);
    const int y_dica = y_itens + row * n + (int)(10 * k);
    fill(0, y_dica, W, y_dica + friso, 0xb83a18);
    fill(0, y_dica + friso, W, H - friso, 0x0d0d12);
    SetBkMode(dc, TRANSPARENT);
    HFONT ft = make_font((int)(34 * k), FW_HEAVY), fi = make_font((int)(23 * k), FW_BOLD), fh = make_font((int)(16 * k), FW_NORMAL);
    HGDIOBJ of = SelectObject(dc, ft);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT rt{pad, (int)(4 * k), W - pad, title_h - (int)(12 * k)};
    DrawTextW(dc, widen(p.titulo).c_str(), -1, &rt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, fi);
    for (int i = 0; i < n; i++) {
        const int y0 = y_itens + row * i;
        const bool s_ = i == sel;
        SetTextColor(dc, s_ ? RGB(24, 14, 6) : RGB(255, 255, 255));
        RECT rn{pad, y0, W / 2 + (int)(30 * k), y0 + row};
        DrawTextW(dc, widen(p.nomes[i]).c_str(), -1, &rn, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        if (p.valores[i].empty()) continue;
        // valor entre setas laranja (as setas ficam fixas; o texto centrado entre elas)
        const int xa = W / 2 + (int)(40 * k), xb = W - pad;
        SetTextColor(dc, s_ ? RGB(150, 40, 0) : RGB(255, 120, 30));
        RECT ra{xa, y0, xa + (int)(24 * k), y0 + row}, rb{xb - (int)(24 * k), y0, xb, y0 + row};
        DrawTextW(dc, L"\x25C0", -1, &ra, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        DrawTextW(dc, L"\x25B6", -1, &rb, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SetTextColor(dc, s_ ? RGB(24, 14, 6) : RGB(255, 255, 255));
        RECT rv{xa + (int)(24 * k), y0, xb - (int)(24 * k), y0 + row};
        DrawTextW(dc, widen(p.valores[i]).c_str(), -1, &rv, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    SelectObject(dc, fh);
    SetTextColor(dc, RGB(235, 235, 240));
    RECT rh{pad + (int)(10 * k), y_dica + friso + (int)(8 * k), W - pad, H - friso - (int)(4 * k)};
    if (sel < (int)p.dicas.size()) DrawTextW(dc, widen(p.dicas[sel]).c_str(), -1, &rh, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, of);
    DeleteObject(ft), DeleteObject(fi), DeleteObject(fh);
    GdiFlush();
    out.w = (uint32_t)W, out.h = (uint32_t)H, out.radius = (uint32_t)r;
    out.px.assign(px, px + (size_t)W * H);
    for (uint32_t &q : out.px) q |= 0xFF000000u;
    out.row_from.assign(H, 0), out.row_to.assign(H, (uint32_t)W);
    for (int y = 0; y < r && y < H / 2; y++) {
        const double dy = r - y - 0.5;
        const uint32_t cut = (uint32_t)std::ceil(r - std::sqrt(std::max(0.0, (double)r * r - dy * dy)));
        out.row_from[y] = out.row_from[H - 1 - y] = cut;
        out.row_to[y] = out.row_to[H - 1 - y] = (uint32_t)W - cut;
    }
    SelectObject(dc, oldbmp), DeleteObject(bmp), DeleteDC(dc);
    return true;
}

} // namespace gvk

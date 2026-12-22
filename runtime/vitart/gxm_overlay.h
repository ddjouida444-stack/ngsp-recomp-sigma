// Imagens desenhadas por cima do jogo, comuns aos renderizadores: o aviso de troféu (fila e animação), o contador
// de FPS e as barras de vida dos inimigos. Aqui só se calcula o quê e onde (pixels BGRA/RGBA na CPU); cada
// renderizador copia para a imagem dele.
#pragma once
#include "gxm_vk.h"
#include "trophy_banner.h"

#include <cstdint>
#include <vector>

namespace gvk::ovl {

// Aviso de troféu igual ao do PS Vita: entra deslizando pela direita, fica ~4 s (2 s com fila) e sai.
void trophy_push(const TrophyBanner &t);
// celular: o toque em (x, y) da tela caiu no aviso? Se sim, ele abre com a descrição e fica mais um pouco
bool trophy_touch(int32_t x, int32_t y);
// Celular: onde acaba (fração da altura da tela) a fileira de controles na tela que cruza o meio de cima; o aviso
// desce para logo abaixo dela em vez de cobrir os botões. 0 = nada no caminho.
void trophy_top(float frac);
// Na apresentação, para a área da imagem do jogo na tela: a imagem do aviso e o canto superior esquerdo (pode
// sair da tela à direita durante a animação). false se não há aviso agora.
bool trophy_frame(int32_t area_x, int32_t area_y, int32_t area_w, int32_t area_h, const BannerImage *&img, int32_t &x0,
                  int32_t &y0);

// Contador de FPS: a cada apresentação mede (quadros por segundo a cada meio segundo) e, ligado, monta o texto
// "NN FPS" em BGRA para uma tela de altura screen_h.
void set_fps_counter(bool on);
uint32_t measured_fps();
void fps_stats(float out[3]); // ligado (1/0), quadros/s, pior intervalo em ms (monitor do Android)
bool fps_frame(uint32_t screen_h, std::vector<uint32_t> &px, uint32_t &w, uint32_t &h);

// Barra de vida de um inimigo num alvo de im_w x im_h (RGBA na memória); false se cai fora da imagem.
bool enemy_bar(uint32_t im_w, uint32_t im_h, const EnemyBar &bar, std::vector<uint32_t> &px, uint32_t &bw, uint32_t &bh,
               int32_t &x0, int32_t &y0, std::vector<Span> &spans);

} // namespace gvk::ovl

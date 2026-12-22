// Menu de opções gráficas dentro do jogo (resolução interna, ampliação FSR/bilinear/pixel, nitidez, contador de
// FPS). Abre com F1 ou Select+Start (PC) e pelo menu Ω (celular); navega com direcionais, cruz e círculo do
// controle, do teclado ou dos botões na tela. Aberto, o jogo não recebe os botões. Cada mudança vale na hora e
// fica no vitart_options.ini.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace vt::menu {

bool aberto();
bool contorno(); // opção "Contorno (cel shading)" (ini contorno=, desligada por padrão: experimental)
void abrir(); // celular: item do menu Ω (jni.cpp)
// Aberto pelo menu do próprio jogo (Opções > Gráficos, no lugar de "Versão"): a janela de versão que o jogo abre por
// trás recebe uma cruz sozinha e fecha.
void abrir_do_jogo();
// Toque no painel (celular): item tocado e ação -1/+1 (setas do valor) ou 0 (nome: escolhe; no já escolhido, avança
// o valor; em "Fechar", fecha).
void toque(int item, int acao);
// Botões do Vita lidos neste quadro -> o que o jogo vê (0 com o menu aberto).
uint32_t filtra(uint32_t botoes);
// Opções salvas que precisam valer desde o início (contador de FPS).
void aplica_salvas();

struct Painel {
    std::string titulo;
    std::vector<std::string> nomes, valores; // um por item; valor vazio = item de ação
    std::vector<std::string> dicas;          // uma linha de ajuda por item
    std::string aviso;                       // Android: faixa anti-reupload (notice.cpp), vazio no PC
    int sel = 0;
    uint32_t versao = 0; // muda a cada alteração (o renderizador redesenha a imagem só então)
};
Painel painel();

} // namespace vt::menu

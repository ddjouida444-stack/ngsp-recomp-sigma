// Aviso anti-reupload (APKVISION) cifrado com XOR e preso à assinatura do APK. O texto em claro não existe no
// binário: vive em notice_data.h como bytes XOR (tools/gera_aviso.py). aviso_painel() devolve o aviso normal quando
// a assinatura do APK bate com o pino, ou um aviso de adulteração quando não bate (apk_assinatura_ok, em jni.cpp no
// Android). O painel de opções (menu_opcoes.cpp) põe isso em Painel.aviso, que só o lado Android desenha.
#include "notice_data.h"

#include <cstddef>
#include <string>

namespace vt {

std::string ini_language(); // hle_io.cpp
bool apk_assinatura_ok();   // jni.cpp (Android); abaixo no PC

static std::string deobf(const unsigned char *d, std::size_t n) {
    std::string s(n, '\0');
    for (std::size_t i = 0; i < n; i++)
        s[i] = (char)(d[i] ^ NOTICE_KEY[i % sizeof NOTICE_KEY] ^ (unsigned char)((i * 0x9D + 0x3B) & 0xFF));
    return s;
}

// Pino esperado (SHA-256 do certificado, 64 hex maiúsculo). Usado pela verificação de assinatura.
std::string notice_pino() { return deobf(NOTICE_PINO, sizeof NOTICE_PINO); }

#ifndef __ANDROID__
bool apk_assinatura_ok() { return true; } // no PC não há APK para conferir
#endif

// Texto do aviso para o painel de opções. Assinatura íntegra -> aviso normal (pt/en conforme o idioma do jogo);
// adulterada -> aviso de adulteração.
std::string aviso_painel() {
    const bool pt = ini_language() == "pt-BR";
    if (apk_assinatura_ok())
        return pt ? deobf(NOTICE_AVISO_PT, sizeof NOTICE_AVISO_PT) : deobf(NOTICE_AVISO_EN, sizeof NOTICE_AVISO_EN);
    // marcador \x01: o lado Android pinta a faixa em vermelho de alerta (GameActivity.renderMenu)
    return "\x01" + (pt ? deobf(NOTICE_ADULT_PT, sizeof NOTICE_ADULT_PT) : deobf(NOTICE_ADULT_EN, sizeof NOTICE_ADULT_EN));
}

} // namespace vt

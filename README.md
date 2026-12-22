<div align="center">

<img src="docs/icone.png" width="160" alt="Street Fighter X Tekken - Android">

# Street Fighter X Tekken · Android

**PS Vita → Android arm64 · recompilação estática / static recompilation · Vulkan**

🇧🇷 O SFxT do PS Vita no seu celular, nativo, com controles na tela, troféus, mods e texturas HD.<br>
🇺🇸 PS Vita's SFxT on your phone, running natively, with touch controls, trophies, mods and HD textures.

![Android](https://img.shields.io/badge/Android-9%2B%20(API%2028)-3DDC84?logo=android&logoColor=white)
![ABI](https://img.shields.io/badge/ABI-arm64--v8a-0A84FF)
![Vulkan](https://img.shields.io/badge/Vulkan-1.1-AC162C?logo=vulkan&logoColor=white)
![Grátis](https://img.shields.io/badge/gr%C3%A1tis%20%2F%20free-%F0%9F%92%9B-FFD60A)
![Idiomas](https://img.shields.io/badge/idiomas%20%2F%20languages-6-5856D6)

[🇧🇷 Português](#-português) · [🇺🇸 English](#-english)

</div>

> [!IMPORTANT]
> **🇧🇷 🔒 Baixe sempre por aqui.** Este repositório é o único lugar oficial. APKs de outros sites, do APKVISION ou de canais do YouTube com links encurtados podem conter vírus.
>
> **🇺🇸 🔒 Always download from here.** This repository is the only official source. APKs from other sites, APKVISION or YouTube channels with shortened links may contain malware.

---

## 💛 Apoie o projeto

O projeto é feito com carinho no tempo livre e é de graça. Se ele te divertiu e você quiser ajudar a mantê-lo vivo,
qualquer valor ajuda. Obrigado! 💛

<div align="center">

[![LivePix](https://img.shields.io/badge/LivePix-doe%20via%20Pix-00c2a8?style=for-the-badge)](https://livepix.gg/luisxl15) [![PayPal](https://img.shields.io/badge/PayPal-doe%20com%20cart%C3%A3o%20ou%20PayPal-003087?style=for-the-badge&logo=paypal&logoColor=white)](https://www.paypal.com/donate/?business=7MWMRNN92Z464&no_recurring=0&item_name=Street+Fighter+X+Tekken+Android)

<a href="https://livepix.gg/luisxl15"><img src="docs/img/livepix-qr.png" width="180" alt="QR Code do LivePix: livepix.gg/luisxl15"></a>

**[livepix.gg/luisxl15](https://livepix.gg/luisxl15)**: Pix, e a sua mensagem aparece na live.

**[PayPal](https://www.paypal.com/donate/?business=7MWMRNN92Z464&no_recurring=0&item_name=Street+Fighter+X+Tekken+Android)**: cartão ou saldo do PayPal, de qualquer país.

</div>

---

## 🇧🇷 Português

### O que é

O Street Fighter X Tekken do PS Vita rodando **nativo** no Android: o código ARM do jogo foi recompilado para C e roda sobre o runtime **vitart**, com a GPU do Vita (GXM) traduzida para **Vulkan**. Não há emulação. É a mesma base do porte do God of War Collection para Android.

**Nada do jogo está neste repositório nem no APK.** Você precisa do seu próprio jogo: o PKG americano (PCSE00005) e o `work.bin` da sua licença. Os pacotes das releases (textos traduzidos, shaders e texturas HD) são cifrados e só abrem com esses dois arquivos.

### Recursos

| | |
|---|---|
| 🎮 **Lançador** | visual do PS Vita, troféus, idiomas, proporção da tela, drivers de vídeo e apoio ao projeto |
| 🔄 **Atualização automática** | o botão **Atualizações** mostra a versão instalada e busca a nova; o lançador também confere sozinho, baixa das releases com barra de progresso e instala (Android 12 ou mais novo) |
| 🧩 **Mods** | mods de roupa do SFxT de PC entram sozinhos: são convertidos para o formato do Vita na abertura do jogo e vão para as vagas Trocada e Alternativa (a roupa original fica) |
| 📥 **Instalador** | tira o jogo do seu PKG com o seu `work.bin` e baixa os dados cifrados das releases, gravando enquanto baixa (sem pedir o dobro de espaço) e continuando de onde parou se a internet cair |
| 📦 **Extras** | **texturas HD** (painel **Tela**, cifradas como os dados) e o **pack de mods** (tela **Mods**), baixados e instalados pelo lançador |
| 🕹️ **Controles na tela** | arraste os botões, ajuste tamanho, opacidade e visual, e escolha um layout pronto (Padrão, Arcade de 8 ou de 6 botões); controles físicos também funcionam |
| 🖼️ **Gráficos** | resolução interna, ampliação FSR (ou desativada, para celulares mais fracos), nitidez, contorno e desfoque da versão de PS3, texturas HD, limite de 30 ou 60 FPS |
| 📊 **Monitor de desempenho** | FPS, GPU, CPU, temperaturas, resolução, RAM e bateria num painel de vidro que você move e redimensiona |
| ⏱️ **Sem travadas** | os shaders são preparados antes de o jogo começar, com uma tela de progresso na primeira vez |
| 🏆 **Troféus** | notificação durante o jogo e lista completa no lançador |
| ⚡ **GPUs** | Adreno, Mali, Xclipse e PowerVR, com apresentação por render pass e pré-rotação da tela |

### Como instalar

1. Baixe o APK em **[Releases](../../releases)** e instale.
2. Ponha no celular o PKG americano do jogo (PCSE00005, 2,2 GB) e o `work.bin` da sua licença, na raiz do armazenamento, em `Download` ou em `Documents`.
3. Abra o app, permita o acesso aos arquivos e toque em **Instalar o jogo**. O lançador acha os dois arquivos (ou toque para escolher), confere a licença, baixa os dados e tira o jogo do PKG. As texturas HD são opcionais.
4. Toque em **Jogar**.

Já tem a pasta `Street Fighter X Tekken` montada no PC? Copie para o celular e use **Já tenho a pasta copiada do PC**.

### Como compilar

Precisa do Android NDK (clang), do JDK 17 e do Git Bash ou de um shell POSIX.

```bash
scripts/build-android-runtime.sh   # libvitart.so
scripts/build-android-pfs.sh       # libpfs_extrair.so (o extrator do PKG usado pelo instalador)
scripts/build-android-modules.sh   # módulos do jogo (gerados a partir do SEU jogo, fora deste repositório)
cd android && ./gradlew assembleRelease
```

Os módulos do jogo saem do seu próprio jogo pelo recompilador (`vitarecomp/` e `tools/vr.py`); eles não são distribuídos aqui. A assinatura do release fica fora do repositório, em `android/assinatura.properties` (sem ele, o APK sai com a chave de depuração).

### Estrutura

```
android/          app (lançador, instalador, jogo, controles, mods, atualização)
runtime/vitart/   runtime: HLE do Vita, GXM → Vulkan, áudio, troféus
runtime/vkshim/   camada Vulkan
runtime/arm/      suporte ao código ARM recompilado
games/sfxt/       perfil do Street Fighter X Tekken (mods, 30 FPS, ajustes do jogo)
vitarecomp/       recompilador do código ARM e dos shaders do Vita
third_party/      bibliotecas usadas (cada uma com a sua licença)
tools/            traduções, shaders, recompilação, pacotes cifrados do instalador e testes
traducao/         textos traduzidos
scripts/          compilação para Android e PC
```

---

## 🇺🇸 English

### 💛 Support the project

This project is made with care in my free time and is free to use. If you enjoyed it and would like to help keep it
alive, any amount helps. Thank you! 💛

<div align="center">

[![PayPal](https://img.shields.io/badge/PayPal-donate%20with%20card%20or%20PayPal-003087?style=for-the-badge&logo=paypal&logoColor=white)](https://www.paypal.com/donate/?business=7MWMRNN92Z464&no_recurring=0&item_name=Street+Fighter+X+Tekken+Android) [![LivePix](https://img.shields.io/badge/LivePix-Pix%20(Brazil)-00c2a8?style=for-the-badge)](https://livepix.gg/luisxl15)

<a href="https://livepix.gg/luisxl15"><img src="docs/img/livepix-qr.png" width="180" alt="LivePix QR code: livepix.gg/luisxl15"></a>

**[PayPal](https://www.paypal.com/donate/?business=7MWMRNN92Z464&no_recurring=0&item_name=Street+Fighter+X+Tekken+Android)**: card or PayPal balance, from any country.

**[livepix.gg/luisxl15](https://livepix.gg/luisxl15)**: Brazilian Pix, and your message shows up on the live stream.

</div>

---

### What it is

PS Vita's Street Fighter X Tekken running **natively** on Android: the game's ARM code was recompiled to C and runs on the **vitart** runtime, with the Vita GPU (GXM) translated to **Vulkan**. There is no emulation. It shares its base with the God of War Collection Android port.

**Nothing from the game is in this repository or in the APK.** You need your own copy: the US PKG (PCSE00005) and your license's `work.bin`. The release packages (translated text, shaders and HD textures) are encrypted and only open with those two files.

### Features

| | |
|---|---|
| 🎮 **Launcher** | PS Vita look, trophies, languages, aspect ratio, video drivers and project support |
| 🔄 **Auto update** | the **Updates** button shows the installed version and checks for a new one; the launcher also checks by itself, downloads from the releases with a progress bar and installs it (Android 12 or newer) |
| 🧩 **Mods** | PC SFxT costume mods just work: they are converted to the Vita format when the game starts and go to the Swap and Alternate slots (the original costume stays) |
| 📥 **Installer** | extracts the game from your PKG with your `work.bin` and downloads the encrypted data from the releases, writing while it downloads (no double space needed) and resuming where it stopped if the connection drops |
| 📦 **Extras** | **HD textures** (**Screen** panel, encrypted like the data) and the **mod pack** (**Mods** screen), downloaded and installed by the launcher |
| 🕹️ **Touch controls** | drag the buttons, adjust size, opacity and style, and pick a preset layout (Default, 8-button or 6-button Arcade); physical controllers work too |
| 🖼️ **Graphics** | internal resolution, FSR upscaling (or disabled, for weaker phones), sharpness, PS3-version outline and depth of field, HD textures, 30 or 60 FPS cap |
| 📊 **Performance monitor** | FPS, GPU, CPU, temperatures, resolution, RAM and battery in a glass panel you can move and resize |
| ⏱️ **No stutter** | shaders are prepared before the game starts, with a progress screen the first time |
| 🏆 **Trophies** | in-game notification and a full list in the launcher |
| ⚡ **GPUs** | Adreno, Mali, Xclipse and PowerVR, with render-pass presentation and surface pre-rotation |

### How to install

1. Download the APK from **[Releases](../../releases)** and install it.
2. Put the game's US PKG (PCSE00005, 2.2 GB) and your license's `work.bin` on the phone, in the storage root, `Download` or `Documents`.
3. Open the app, allow file access and tap **Install the game**. The launcher finds both files (or tap to choose them), checks the license, downloads the data and extracts the game from the PKG. HD textures are optional.
4. Tap **Play**.

Already have the `Street Fighter X Tekken` folder built on the PC? Copy it to the phone and use **I already have the folder copied from the PC**.

### How to build

Requires the Android NDK (clang), JDK 17 and Git Bash or a POSIX shell.

```bash
scripts/build-android-runtime.sh   # libvitart.so
scripts/build-android-pfs.sh       # libpfs_extrair.so (the PKG extractor used by the installer)
scripts/build-android-modules.sh   # game modules (generated from YOUR game, outside this repository)
cd android && ./gradlew assembleRelease
```

The game modules come from your own game through the recompiler (`vitarecomp/` and `tools/vr.py`); they are not distributed here. Release signing lives outside the repository, in `android/assinatura.properties` (without it, the APK is signed with the debug key).

### Layout

```
android/          app (launcher, installer, game, controls, mods, updater)
runtime/vitart/   runtime: Vita HLE, GXM → Vulkan, audio, trophies
runtime/vkshim/   Vulkan layer
runtime/arm/      support for the recompiled ARM code
games/sfxt/       Street Fighter X Tekken profile (mods, 30 FPS, game tweaks)
vitarecomp/       recompiler for the Vita's ARM code and shaders
third_party/      libraries used (each with its own license)
tools/            translations, shaders, recompilation, encrypted installer packages and tests
traducao/         translated texts
scripts/          Android and PC build
```

---

<div align="center">

Port feito e mantido por / made and maintained by **Luis Santos "DESANTA"** · [github.com/luisxl15](https://github.com/luisxl15)

<sub>Street Fighter é marca da Capcom e Tekken é marca da Bandai Namco Entertainment. Este projeto não tem ligação com a Capcom, a Bandai Namco ou a Sony. · Street Fighter is a trademark of Capcom and Tekken is a trademark of Bandai Namco Entertainment. This project is not affiliated with Capcom, Bandai Namco or Sony.</sub>

</div>

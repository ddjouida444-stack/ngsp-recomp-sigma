@echo off
rem Street Fighter X Tekken no PC (vitart + Vulkan). F1 ou Select+Start: opções gráficas. F11 ou Alt+Enter: tela cheia.
rem Teclado: U I O = socos, J K L = chutes, setas = direcional, Enter = START, Backspace = SELECT. Controle USB também vale.
setlocal
set "AQUI=%~dp0"
cd /d "%AQUI%build\pc\rt" || (echo Pasta build\pc\rt nao encontrada. & pause & exit /b 1)
set VITART_VULKAN=1
set VITART_SPV_DIR=spv
start "" vitart.exe --app "%AQUI%..\sfxt-dump\app\PCSE00005" --data "%AQUI%build\pc\data" --hle-vars link.hlevars.txt --log "%AQUI%build\pc\jogo.log" eboot.dll libc.dll libfios2.dll libsmart.dll libult.dll
endlocal

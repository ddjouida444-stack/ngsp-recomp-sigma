@echo off
rem Abre DUAS janelas do SFxT no mesmo PC para testar o online:
rem   A = anfitriao (cria o lobby: Rede > PlayStation Network > Luta Online > Batalha Sem Fim > Criar)
rem   B = convidado (ja vem com o codigo da sala de A: Batalha Sem Fim > Procurar lobby)
rem Cada janela tem a sua pasta de dados (data e data_b). Teclado/controle vale na janela que estiver em foco.
setlocal
set "AQUI=%~dp0"
cd /d "%AQUI%build\pc\rt" || (echo Pasta build\pc\rt nao encontrada. & pause & exit /b 1)
copy /y vitart.exe vitart_ta.exe >nul
copy /y vitart.exe vitart_tb.exe >nul
if not exist "%AQUI%build\pc\data_b" xcopy /e /i /q "%AQUI%build\pc\data" "%AQUI%build\pc\data_b" >nul
for /f "usebackq delims=" %%c in (`python -X utf8 "%AQUI%tools\codigo_sala.py" 3658 4242`) do set "COD=%%c"
echo Codigo da sala de A: %COD%
set VITART_VULKAN=1
set VITART_SPV_DIR=spv
set VITART_LOG_NET=1

set VITART_ONLINE_ID=Anfitriao_A
set VITART_TOKEN=4242
set VITART_SALA=
start "SFxT A (anfitriao)" vitart_ta.exe --app "%AQUI%..\sfxt-dump\app\PCSE00005" --data "%AQUI%build\pc\data" --hle-vars link.hlevars.txt --log "%AQUI%build\pc\jogoA.log" eboot.dll libc.dll libfios2.dll libsmart.dll libult.dll

timeout /t 3 /nobreak >nul
set VITART_ONLINE_ID=Convidado_B
set VITART_TOKEN=
set VITART_SALA=%COD%
set VITART_MUTE=1
start "SFxT B (convidado)" vitart_tb.exe --app "%AQUI%..\sfxt-dump\app\PCSE00005" --data "%AQUI%build\pc\data_b" --hle-vars link.hlevars.txt --log "%AQUI%build\pc\jogoB.log" eboot.dll libc.dll libfios2.dll libsmart.dll libult.dll
endlocal

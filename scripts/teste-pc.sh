#!/usr/bin/env bash
# roda o SFxT escondido no PC por N segundos (sem janela de renderizador e sem som, a menos que VITART_VULKAN=1),
# com o vitart_teste.exe (nunca o vitart.exe) e mata só ele no fim.
#   scripts/teste-pc.sh <nome do log> [segundos]
set -u
HERE="$(cd "$(dirname "$0")/.." && pwd)"; RT="$HERE/build/pc/rt"
cd "$RT"; cp -f vitart.exe vitart_teste.exe
APP=$(cygpath -w "$HERE/../sfxt-dump/app/PCSE00005"); DATA=$(cygpath -w "$HERE/build/pc/data"); mkdir -p "$HERE/build/pc/data"
LOG="$HERE/build/pc/$1.log"
VITART_VULKAN="${VITART_VULKAN:-0}" VITART_MUTE=1 VITART_WINRECT="${VITART_WINRECT:--3000,0,960,544}" ./vitart_teste.exe --app "$APP" --data "$DATA" \
  --hle-vars link.hlevars.txt --log "$LOG" eboot.dll libc.dll libfios2.dll libsmart.dll libult.dll > "${LOG%.log}.out" 2>&1 &
sleep "${2:-30}"; taskkill //F //IM vitart_teste.exe >/dev/null 2>&1; sleep 1
grep -v "ausentes em" "$LOG" | grep -v "^\[hle\|^\[exp" | tail -${LINHAS:-25}

#!/usr/bin/env bash
# SFxT no PC (laboratório antes do celular): C gerado -> uma DLL por módulo, e o vitart.exe com games/sfxt.
#   scripts/build-pc.sh [módulos...]       (padrão: todos; RT=0 pula o vitart.exe)
# Lê ../sfxt-dump/gen/<módulo> (tools/vr.py recomp) e grava em build/pc/rt.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
DUMP="$HERE/../sfxt-dump"
OUT="$HERE/build/pc"; RT="$OUT/rt"
mkdir -p "$RT"
CC="/c/Program Files/LLVM/bin/clang.exe"; CXX="/c/Program Files/LLVM/bin/clang++.exe"
VK="${VULKAN_SDK:-C:/VulkanSDK/latest}"
JOBS="${JOBS:-4}"   # 8 GB de RAM: mais que 4 o clang fica sem memória no eboot
export CC CFLAGS="-c ${OPT:--O1} -w -fwrapv -fno-strict-aliasing -ffp-contract=off -fno-math-errno -I $HERE/runtime/arm"
MODS=("$@"); [ ${#MODS[@]} -gt 0 ] || MODS=(libult libc libfios2 libsmart eboot)

for m in "${MODS[@]}"; do
  gen="$DUMP/gen/$m"; obj="$OUT/obj-$m"
  [ -d "$gen" ] || { echo "falta $gen"; exit 1; }
  mkdir -p "$obj"
  cp "$HERE/runtime/arm/arc_runtime.c" "$HERE/runtime/arm/arc_dll.c" "$gen/"
  t0=$(date +%s)
  # só recompila o .c mais novo que o .o (o eboot leva muito tempo)
  ( cd "$gen" && ls *.c | xargs -P "$JOBS" -I{} sh -c \
      'o="'"$obj"'/$(basename {} .c).o"; [ "$o" -nt {} ] && exit 0; "$CC" $CFLAGS {} -o "$o" 2> "${o%.o}.err" || { echo "   FALHOU {}"; head -5 "${o%.o}.err"; }' )
  [ "$(ls "$gen"/*.c | wc -l)" -eq "$(ls "$obj"/*.o 2>/dev/null | wc -l)" ] || { echo "== $m: faltam objetos"; exit 1; }
  "$CC" -shared -o "$RT/$m.dll" "$obj"/*.o
  echo "== $m: $(( $(date +%s)-t0 ))s, $(du -h "$RT/$m.dll" | cut -f1)"
done
cp "$DUMP/sfxt-link.hlevars.txt" "$RT/link.hlevars.txt"

if [ "${RT_EXE:-1}" = 1 ]; then
  ob="$OUT/obj"; mkdir -p "$ob" "$OUT/at9"
  for c in "$HERE"/third_party/libatrac9/src/*.c; do
    o="$OUT/at9/$(basename "${c%.c}").o"; [ "$o" -nt "$c" ] || "$CC" -std=c99 -O2 -w -D_CRT_SECURE_NO_WARNINGS -c "$c" -o "$o"
  done
  F="-std=c++20 -O1 -g -gcodeview -w -D_CRT_SECURE_NO_WARNINGS -I$HERE/runtime/arm -I$HERE/runtime/vitart -I$HERE/third_party/libatrac9/src -I$HERE/third_party/stb -I$HERE/third_party/font8x8 -I$HERE/third_party/ffmpeg-pc/include -I$VK/Include"
  for f in "$HERE"/runtime/vitart/*.cpp "$HERE"/games/sfxt/*.cpp; do
    o="$ob/$(basename "${f%.cpp}").o"; [ "$o" -nt "$f" ] || "$CXX" $F -c "$f" -o "$o" &
  done; wait
  FF="$HERE/third_party/ffmpeg-pc"; cp -u "$FF"/bin/*.dll "$RT/"
  "$CXX" -o "$RT/vitart.exe" "$ob"/*.o "$OUT"/at9/*.o "$VK/Lib/vulkan-1.lib" -L"$FF/lib" -lavformat -lavcodec -lavutil -lswscale -lswresample -Xlinker /DELAYLOAD:vulkan-1.dll -ldelayimp -Xlinker -debug
  echo "== vitart.exe"
fi

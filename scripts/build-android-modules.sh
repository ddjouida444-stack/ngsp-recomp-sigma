#!/usr/bin/env bash
# Módulos do SFxT para Android arm64: o C gerado em ../sfxt-dump/gen/<módulo> (tools/vr.py recomp, o mesmo do PC)
# compilado pelo NDK em build/android/lib/libvt_<módulo>.so (o Android só carrega código nosso que venha do APK).
#   scripts/build-android-modules.sh [módulos...]      (padrão: os cinco; JOBS=3, OPT=-O2)
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
DUMP="$HERE/ngsp-dump"
OUT="$HERE/build/android"
NDK="${ANDROID_NDK:-$LOCALAPPDATA/Android/Sdk/ndk/29.0.14206865}"
TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
CC="$TC/clang"; STRIP="$TC/llvm-strip"
JOBS="${JOBS:-3}"   # 8 GB de RAM: o eboot come memória
export CC CFLAGS="--target=aarch64-linux-android28 -c -fPIC ${OPT:--O2} -w -fwrapv -fno-strict-aliasing -ffp-contract=off -fno-math-errno -fvisibility=hidden -ffunction-sections -I $HERE/runtime/arm"
mkdir -p "$OUT/lib"
# só os pontos de entrada da cola ficam visíveis (dois módulos com o mesmo arc_mem trocariam de símbolo)
printf '{ global: arc_bind; arc_get_table; arc_get_module_name; arc_get_module; arc_get_segments; arc_hook; local: *; };\n' > "$OUT/exports.map"
MODS=("$@"); [ ${#MODS[@]} -gt 0 ] || MODS=(libult libc libfios2 eboot)
for m in "${MODS[@]}"; do
  gen="$DUMP/gen/$m"; obj="$OUT/obj-$m"; so="$OUT/lib/libvt_$m.so"
  mkdir -p "$obj"
  cp "$HERE/runtime/arm/arc_runtime.c" "$HERE/runtime/arm/arc_dll.c" "$gen/"
  t0=$(date +%s)
  ( cd "$gen" && ls *.c | xargs -P "$JOBS" -I{} sh -c \
      'o="'"$obj"'/$(basename {} .c).o"; [ "$o" -nt {} ] && exit 0; "$CC" $CFLAGS {} -o "$o" 2> "${o%.o}.err" || { echo "   FALHOU {}"; head -5 "${o%.o}.err"; }' )
  [ "$(ls "$gen"/*.c | wc -l)" -eq "$(ls "$obj"/*.o 2>/dev/null | wc -l)" ] || { echo "== $m: faltam objetos"; exit 1; }
  "$CC" --target=aarch64-linux-android28 -shared -fPIC -o "$so" "$obj"/*.o \
    -Wl,--version-script="$OUT/exports.map" -Wl,-soname,"libvt_$m.so" -Wl,--gc-sections \
    -Wl,-z,max-page-size=16384 -Wl,-z,noexecstack -Wl,--no-undefined -lm
  "$STRIP" --strip-unneeded "$so"
  # o Gradle só copia de build/lib para o APK (copyNative): sem isto o APK seguia com módulos velhos (sem arc_hook,
  # os ganchos do jogo, como o modo 30 FPS, sumiam em silêncio no Android)
  mkdir -p "$HERE/build/lib"; cp -f "$so" "$HERE/build/lib/"
  echo "== $m: $(( $(date +%s)-t0 ))s, $(du -h "$so" | cut -f1)"
done
echo "pronto: $OUT/lib"

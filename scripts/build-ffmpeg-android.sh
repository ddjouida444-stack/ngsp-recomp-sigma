#!/usr/bin/env bash
# FFmpeg 9.0.1 estático para Android arm64 só com o que o SFxT usa: demux MP4 (mov), H.264 e AAC.
# Receita do RE5 (memória ffmpeg-android-no-windows), agora no Git Bash com o make.exe do NDK (o devkitPro saiu do
# PC): pasta SEM espaços, TMPDIR em caminho do Windows, --host-cc em nome curto 8.3, -fvisibility=hidden.
#   bash scripts/build-ffmpeg-android.sh
# Saída: third_party/ffmpeg-android/{include,lib}
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
SRC0=/c/Users/Luis/re5-ffmpeg-android/ffmpeg-9.0.1
W=/c/Users/Luis/sfxt-ffmpeg-android
NDK=/c/Users/Luis/AppData/Local/Android/Sdk/ndk/27.2.12479018/toolchains/llvm/prebuilt/windows-x86_64/bin
mkdir -p "$W/tmp"
if [ ! -f "$W/src/configure" ]; then
  echo "== copiando a fonte"
  mkdir -p "$W/src"
  (cd "$SRC0" && tar cf - --exclude='*.o' --exclude='*.a' --exclude='*.d' .) | (cd "$W/src" && tar xf -)
  rm -f "$W/src/config.h" "$W/src/config_components.h" "$W/src/ffbuild/config.mak"
fi
export TMPDIR="C:/Users/Luis/sfxt-ffmpeg-android/tmp"
cd "$W/src"
echo "== configure"
./configure --prefix="$W/out" --host-cc='/c/PROGRA~1/LLVM/bin/clang.exe' --target-os=android --arch=aarch64 \
  --cpu=armv8-a --enable-cross-compile --cc="$NDK/clang.exe" --cxx="$NDK/clang++.exe" --ar="$NDK/llvm-ar" \
  --nm="$NDK/llvm-nm" --ranlib="$NDK/llvm-ranlib" --strip="$NDK/llvm-strip" \
  --extra-cflags='--target=aarch64-linux-android28 -O3 -fPIC -fvisibility=hidden -DANDROID' \
  --extra-ldflags='--target=aarch64-linux-android28' --enable-static --disable-shared --enable-pic \
  --disable-programs --disable-doc --disable-avdevice --disable-avfilter --disable-network --disable-debug \
  --disable-everything --enable-swscale --enable-swresample --enable-protocol=file --enable-demuxer=mov \
  --enable-parser='h264,aac' --enable-decoder='h264,aac' > "$W/configure.log" 2>&1 || { tail -20 "$W/configure.log"; exit 1; }
echo "== make"
MAKE=/c/Users/Luis/AppData/Local/Android/Sdk/ndk/27.2.12479018/prebuilt/windows-x86_64/bin/make.exe
"$MAKE" -j4 > "$W/make.log" 2>&1 || { tail -30 "$W/make.log"; exit 1; }
"$MAKE" install > "$W/install.log" 2>&1
mkdir -p "$HERE/third_party/ffmpeg-android"
cp -r "$W/out/include" "$W/out/lib" "$HERE/third_party/ffmpeg-android/"
rm -rf "$HERE/third_party/ffmpeg-android/lib/pkgconfig"
ls -la "$HERE/third_party/ffmpeg-android/lib"
echo "pronto"

#!/usr/bin/env bash
# Duas instâncias escondidas no mesmo PC: A anfitrião (sem código) e B convidado (código de rede local de A).
# Com servidor de partidas: SALA_B= (vazio: B procura pelo servidor) e VITART_SERVIDOR=127.0.0.1:3660 exportado.
#   scripts/teste-online.sh <segundos> "<VITART_INPUT de A>" "<VITART_INPUT de B>"
# Logs em build/pc/onlineA.log e onlineB.log; cada uma com a sua pasta de dados (data e data_b).
set -u
HERE="$(cd "$(dirname "$0")/.." && pwd)"
RT="$HERE/build/pc/rt"
cd "$RT"; cp -f vitart.exe vitart_ta.exe; cp -f vitart.exe vitart_tb.exe
APP=$(cygpath -w "$HERE/../sfxt-dump/app/PCSE00005")
mkdir -p "$HERE/build/pc/data_b"; cp -ru "$HERE/build/pc/data/." "$HERE/build/pc/data_b/"
DA=$(cygpath -w "$HERE/build/pc/data"); DB=$(cygpath -w "$HERE/build/pc/data_b")
LA="$HERE/build/pc/onlineA.log"; LB="$HERE/build/pc/onlineB.log"; rm -f "$LA" "$LB"
COMUM="VITART_VULKAN=0 VITART_MUTE=1 VITART_INPUT_QUADROS=1"
env VITART_VULKAN=1 VITART_SPV_DIR=spv VITART_VK_SCALE=1 VITART_VK_DUMP=${DUMPA:-200} VITART_VK_DUMP_PREFIXO=A_ VITART_MUTE=1 VITART_INPUT_QUADROS=1 VITART_ONLINE_ID=Anfitriao_A VITART_TOKEN=4242 VITART_LOG_NET=1 VITART_TRACE=${TRACEA:-} VITART_WINRECT=-3000,0,960,544 \
  VITART_INPUT="$2" ./vitart_ta.exe --app "$APP" --data "$DA" --hle-vars link.hlevars.txt --log "$LA" \
  eboot.dll libc.dll libfios2.dll libsmart.dll libult.dll > "${LA%.log}.out" 2>&1 &
# código de A calculado antes (token fixo 4242, porta 3658, IP local): B abre junto
COD=$(python -X utf8 "$HERE/tools/codigo_sala.py" 3658 4242)
echo "código de A: ${COD:-nenhum}"
rm -f "$RT"/vkframe_*.ppm "$RT"/A_vkframe_*.ppm
sleep "${ATRASOB:-0}" # B parte depois (a sala de A tem de existir quando B procurar)
env VITART_VULKAN=1 VITART_SPV_DIR=spv VITART_VK_SCALE=1 VITART_VK_DUMP=${DUMPB:-200} VITART_MUTE=1 VITART_INPUT_QUADROS=1 VITART_ONLINE_ID=Convidado_B VITART_TRACE=${TRACEB:-} VITART_LOG_NET=1 VITART_WINRECT=-4000,0,960,544 \
  VITART_SALA="${SALA_B-$COD}" VITART_INPUT="$3" ./vitart_tb.exe --app "$APP" --data "$DB" --hle-vars link.hlevars.txt --log "$LB" \
  eboot.dll libc.dll libfios2.dll libsmart.dll libult.dll > "${LB%.log}.out" 2>&1 &
sleep "$1"
taskkill //F //IM vitart_ta.exe >/dev/null 2>&1; taskkill //F //IM vitart_tb.exe >/dev/null 2>&1; sleep 1
for L in "$LA" "$LB"; do echo "=== $(basename "$L") ==="; grep -E "vitart: np: |vitart: net: socket" "$L" | grep -v "GetNpId\|AccountRegion\|InetGetInfo\|ServiceState\|NpBasic\|NetCtlInit\|Matching2Init" | head -25; done
# folhas de contato (B e A): 48 quadros espalhados pelo teste inteiro
cat > "$RT/_folha.py" <<'EOF2'
import glob, os, sys
from PIL import Image, ImageDraw, ImageFile
ImageFile.LOAD_TRUNCATED_IMAGES = True
fs = sorted(glob.glob(os.path.join(sys.argv[1], sys.argv[3] + "vkframe_*.ppm")))
if len(fs) > 48: fs = [fs[round(i * (len(fs) - 1) / 47)] for i in range(48)]
if not fs: sys.exit(0)
W, H, C = 320, 181, 6
sheet = Image.new("RGB", (W * C, H * ((len(fs) + C - 1) // C)))
for i, f in enumerate(fs):
    im = Image.open(f).convert("RGB").resize((W, H)); ImageDraw.Draw(im).text((4, 4), os.path.basename(f)[-9:-4], fill=(255, 255, 0))
    sheet.paste(im, ((i % C) * W, (i // C) * H))
for f in glob.glob(os.path.join(sys.argv[1], sys.argv[3] + "vkframe_*.ppm")): os.remove(f)
sheet.save(sys.argv[2])
EOF2
python "$RT/_folha.py" "$RT" "$HERE/build/pc/capturas/onlineB.png" ""
python "$RT/_folha.py" "$RT" "$HERE/build/pc/capturas/onlineA.png" "A_"

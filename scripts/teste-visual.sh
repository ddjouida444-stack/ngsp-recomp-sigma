#!/usr/bin/env bash
# Roda o SFxT escondido com Vulkan, aperta botões por roteiro e monta uma folha de contato dos quadros.
#   scripts/teste-visual.sh <nome> <segundos> "<VITART_INPUT>" [a cada N quadros, padrão 120]
# Saída: build/pc/capturas/<nome>.png (quadros reduzidos com o número) e build/pc/<nome>.log
set -u
HERE="$(cd "$(dirname "$0")/.." && pwd)"
RT="$HERE/build/pc/rt"
rm -f "$RT"/vkframe_*.ppm
VITART_VULKAN=1 VITART_SPV_DIR=spv VITART_VK_SCALE=1 VITART_VK_DUMP="${4:-120}" VITART_INPUT="$3" LINHAS=0 \
  bash "$HERE/scripts/teste-pc.sh" "$1" "$2" > /dev/null
mkdir -p "$HERE/build/pc/capturas"
python - "$RT" "$HERE/build/pc/capturas/$1.png" <<'EOF'
import glob, os, sys
from PIL import Image, ImageDraw, ImageFile
ImageFile.LOAD_TRUNCATED_IMAGES = True
fs = sorted(glob.glob(os.path.join(sys.argv[1], "vkframe_*.ppm")))
if not fs:
    print("nenhum quadro"); sys.exit(0)
W, H, C = 320, 181, 4
rows = (len(fs) + C - 1) // C
sheet = Image.new("RGB", (W * C, H * rows))
for i, f in enumerate(fs):
    im = Image.open(f).convert("RGB").resize((W, H))
    ImageDraw.Draw(im).text((4, 4), os.path.basename(f)[8:13], fill=(255, 255, 0))
    sheet.paste(im, ((i % C) * W, (i // C) * H))
    os.remove(f)
sheet.save(sys.argv[2])
print(len(fs), "quadros ->", sys.argv[2])
EOF
grep -v "ausentes em\|sceIoOpen.*falhou\|travada\|tempo por quadro\|hle por quadro\|gvk por quadro\|apresentado ->\|swapchain" \
  "$HERE/build/pc/$1.log" | tail -${LINHAS:-15}

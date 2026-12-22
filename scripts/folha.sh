#!/usr/bin/env bash
# Folha de contato dos quadros salvos (VITART_VK_DUMP) e os .ppm saem logo depois (cada um tem ~14 MB em 3x: não acumular).
#   scripts/folha.sh <nome> [quadro_inicial] [quadro_final] [máximo]
# Saída: build/pc/capturas/<nome>.png
set -u
HERE="$(cd "$(dirname "$0")/.." && pwd)"
RT="$HERE/build/pc/rt"
mkdir -p "$HERE/build/pc/capturas"
python - "$RT" "$HERE/build/pc/capturas/$1.png" "${2:-0}" "${3:-999999}" "${4:-25}" <<'EOF'
import glob, os, sys
from PIL import Image, ImageDraw, ImageFile
ImageFile.LOAD_TRUNCATED_IMAGES = True
rt, saida, q0, q1, mx = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])
todos = sorted(glob.glob(os.path.join(rt, "vkframe_*.ppm")))
fs = [f for f in todos if q0 <= int(os.path.basename(f)[8:13]) <= q1][:mx]
if fs:
    W, H, C = 384, 218, 5
    rows = (len(fs) + C - 1) // C
    sheet = Image.new("RGB", (W * C, H * rows))
    for i, f in enumerate(fs):
        im = Image.open(f).convert("RGB").resize((W, H))
        ImageDraw.Draw(im).text((4, 4), os.path.basename(f)[8:13], fill=(255, 255, 0))
        sheet.paste(im, ((i % C) * W, (i // C) * H))
    sheet.save(saida)
for f in todos:
    os.remove(f)
print(len(fs), "quadros na folha,", len(todos), "ppm removidos ->", saida)
EOF

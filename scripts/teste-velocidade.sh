#!/usr/bin/env bash
# Velocidade da luta no modo 30 contra o 60: a mesma luta automática (roteiro do vaga2), 1 quadro salvo por segundo
# de tempo real e o recorte do relógio do round (alto, centro) numa tira por modo. Se o relógio do modo 30 anda
# menos que o do 60 no mesmo tempo, a luta está em câmera lenta.
#   scripts/teste-velocidade.sh            -> build/pc/capturas/vel60.png e vel30.png
set -u
HERE="$(cd "$(dirname "$0")/.." && pwd)"; cd "$HERE"
f(){ echo $(( $1 * 16667 / 1000 )); }
IN="10000:4000:200,13000:4000:200,16000:4000:200,19000:4000:200,22000:4000:200,25000:4000:200,28000:4000:200,31000:4000:200,34000:4000:200,37000:4000:200,46000:8:250,50000:800:200,53000:800:200,56000:4000:200,59000:4000:200,62000:4000:200,65000:4000:200,68000:4000:200,71000:4000:200,74000:4000:200"
SEL="$(f 87):80:150,$(f 107):80:150,$(f 160):4000:200,$(f 240):4000:200,$(f 323):10:150,$(f 349):20:150"
for q in $(seq 470 150 9000); do SEL="$SEL,$(f $q):4000:200"; done
for modo in ${MODOS:-60 30}; do
  VITART_FPS_LIMITE=$modo VITART_VULKAN=1 VITART_SPV_DIR=spv VITART_VK_DUMP=$modo VITART_INPUT="$IN" VITART_INPUT_SEL="$SEL" \
    VITART_INPUT_SEL_QUADROS=1 LINHAS=0 bash scripts/teste-pc.sh vel$modo 230 >/dev/null
  luta=$(grep -oE "contexto luta \(quadro [0-9]+\)" build/pc/vel$modo.log | head -1 | grep -oE "[0-9]+")
  # no 30 por pulo (padrão) o índice da luta conta quadros do jogo (60/s) e as capturas, quadros na tela (30/s)
  [ "$modo" = 30 ] && [ -z "${VITART_30_ANTIGO:-}" ] && [ -n "$luta" ] && luta=$(( luta / 2 ))
  echo "modo $modo: luta no quadro ${luta:-?}; $(grep -E '30 FPS:|30 por pulo:' build/pc/vel$modo.log | tail -2 | tr '\n' ' ')"
  python - "$HERE/build/pc/rt" "$HERE/build/pc/capturas/vel$modo.png" "${luta:-0}" "$modo" <<'EOF'
import glob, os, sys
from PIL import Image, ImageDraw
rt, saida, luta, fps = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
fs = sorted(glob.glob(os.path.join(rt, "vkframe_*.ppm")))
sel = []
for f in fs:
    q = int(os.path.basename(f)[8:13])
    t = (q - luta) / fps
    if 3 <= t <= 63: sel.append((t, f))
sel = sel[::3][:20]  # 1 a cada ~3 s
W, H = 200, 90
tira = Image.new("RGB", (W * 5, H * ((len(sel) + 4) // 5) or H))
for i, (t, f) in enumerate(sel):
    im = Image.open(f).convert("RGB")
    w, h = im.size
    c = im.crop((int(w * 0.40), 0, int(w * 0.60), int(h * 0.16))).resize((W, H))
    ImageDraw.Draw(c).text((3, 3), "%.0fs" % t, fill=(255, 255, 0))
    tira.paste(c, ((i % 5) * W, (i // 5) * H))
tira.save(saida)
if not os.environ.get("FOLHA"):
    for f in fs: os.remove(f)
print(len(sel), "recortes ->", saida)
EOF
  # FOLHA=1: folha de contato de quadros inteiros da luta (e os .ppm saem)
  [ -n "${FOLHA:-}" ] && bash scripts/folha.sh vel$modo-luta $(( ${luta:-0} + 10 * modo )) $(( ${luta:-0} + 40 * modo )) 10
done

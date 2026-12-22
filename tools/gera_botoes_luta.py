"""Gera os botões de luta da tela do celular (android/app/src/main/assets/luta/*.png).

    python tools/gera_botoes_luta.py [pasta de saída]

Cada botão: cúpula de vidro fumê com iluminação (difusa, especular e brilho de vidro no alto), aro cromado que
reflete um ambiente (céu claro, horizonte escuro, chão quente), brilho interno na cor da força do golpe (fraco azul,
médio âmbar, forte vermelho, atalhos roxo/verde) e o golpe em itálico com relevo. "_1" = apertado: afunda, acende e
ganha halo. O direcional é um octógono cromado com setas em relevo; "dpad_N" acende o setor N (0 = cima, horário).
A imagem tem 2,7 raios de lado (folga para sombra e halo), como o DesenhoLuta.novo(r) do app.
"""
import math, os, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

SS = 3              # supersampling
R = 120             # raio do botão na imagem final (px)
LADO = int(2.7 * R)  # 324
FONTES = [r"C:\Windows\Fonts\segoeuiz.ttf", r"C:\Windows\Fonts\arialbi.ttf"]


def fonte(px):
    for f in FONTES:
        if os.path.exists(f):
            return ImageFont.truetype(f, int(px))
    return ImageFont.load_default()


def smooth(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def ambiente(ry, rx):
    """Mapa de ambiente para o cromo: céu claro em cima, faixa escura no horizonte, chão quente embaixo."""
    ceu = np.stack([0.80 + 0.2 * (-ry), 0.86 + 0.14 * (-ry), 1.0 + 0 * ry], -1)
    chao = np.stack([0.32 + 0.1 * ry, 0.22 + 0.06 * ry, 0.16 + 0 * ry], -1)
    t = smooth(-0.15, 0.2, ry)[..., None]
    cor = ceu * (1 - t) + chao * t
    faixa = np.exp(-((ry - 0.05) / 0.06) ** 2)[..., None] * 0.75  # horizonte escuro e nítido
    cor = cor * (1 - faixa)
    brilho = np.exp(-((ry + 0.55) / 0.12) ** 2 - ((rx + 0.35) / 0.5) ** 2)[..., None] * 0.9  # janela de luz
    return np.clip(cor + brilho, 0, 1.4)


def grade(lado):
    n = lado * SS
    c = n / 2
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    return (xx + 0.5 - c) / (R * SS), (yy + 0.5 - c) / (R * SS)


def para_imagem(rgba):
    img = Image.fromarray((np.clip(rgba, 0, 1) * 255).astype(np.uint8), "RGBA")
    return img.resize((img.width // SS, img.height // SS), Image.LANCZOS)


def sobrepor(base, cima):
    """alfa 'over' entre arrays RGBA premultiplicados? Não: RGBA comum (0..1)."""
    a1 = cima[..., 3:4]
    a0 = base[..., 3:4]
    a = a1 + a0 * (1 - a1)
    rgb = np.where(a > 1e-6, (cima[..., :3] * a1 + base[..., :3] * a0 * (1 - a1)) / np.maximum(a, 1e-6), 0)
    return np.concatenate([rgb, a], -1)


def camada(rgb, alfa):
    return np.concatenate([np.broadcast_to(rgb, alfa.shape + (3,)).astype(np.float64), alfa[..., None]], -1)


LUZ = np.array([-0.45, -0.75, 0.55])
LUZ = LUZ / np.linalg.norm(LUZ)


def cupula(x, y, raio_vidro, tinta, aceso, forma_d):
    """Vidro: normal de uma cúpula baixa; d_forma = distância normalizada da borda (0 centro, 1 borda)."""
    d = forma_d
    h = np.sqrt(np.clip(1 - d ** 2, 0, 1))
    # gradiente da altura da cúpula (aproximado pela direção radial)
    rr = np.hypot(x, y) + 1e-9
    k = 0.55  # quão abaulada
    nx = (x / rr) * d * k / np.maximum(h, 0.15)
    ny = (y / rr) * d * k / np.maximum(h, 0.15)
    n = np.stack([nx, ny, np.ones_like(x)], -1)
    n /= np.linalg.norm(n, axis=-1, keepdims=True)
    difusa = np.clip((n * LUZ).sum(-1), 0, 1)
    meio = LUZ + np.array([0, 0, 1.0])
    meio /= np.linalg.norm(meio)
    espec = np.clip((n * meio).sum(-1), 0, 1) ** 60
    fresnel = (1 - n[..., 2]) ** 2
    vidro = np.array([0.07, 0.075, 0.09]) if not aceso else np.array([0.16, 0.12, 0.10])
    cor = vidro * (0.55 + 0.6 * difusa[..., None])
    # brilho interno na cor: forte perto da borda de baixo (cáustica) e um anel fino junto ao aro
    caustica = smooth(0.15, 0.95, y / raio_vidro)[..., None] * smooth(0.35, 0.95, d)[..., None]
    anel = np.exp(-((d - 0.93) / 0.05) ** 2)[..., None]
    forca = 0.55 if not aceso else 1.25
    cor = cor + tinta * (caustica * 0.55 + anel * 0.35) * forca
    if aceso:
        cor = cor + tinta * 0.35 * (1 - d[..., None]) ** 1.5
    cor = cor + fresnel[..., None] * 0.18 + espec[..., None] * 1.1
    # brilho de vidro clássico: elipse no alto, degradê de cima para baixo
    gx, gy = x / (raio_vidro * 0.78), (y + raio_vidro * 0.42) / (raio_vidro * 0.46)
    dentro = (gx ** 2 + gy ** 2) < 1
    lustro = np.where(dentro, smooth(0.6, -0.9, gy) * 0.42 * np.sqrt(np.clip(1 - gx ** 2, 0, 1)), 0)[..., None]
    cor = cor * (1 - lustro) + lustro * 1.0
    alfa = 0.92 + 0 * d
    return cor, alfa


def cromo(x, y, t, direcao_x, direcao_y):
    """Aro cromado: t = posição na seção do toro (-1 dentro .. 1 fora)."""
    nz = np.sqrt(np.clip(1 - t ** 2, 0, 1))
    n = np.stack([t * direcao_x, t * direcao_y, nz], -1)
    n /= np.linalg.norm(n, axis=-1, keepdims=True)
    # reflexão do olhar (0,0,-1) na normal
    v = np.array([0, 0, 1.0])
    refl = 2 * (n * v).sum(-1, keepdims=True) * n - v
    cor = ambiente(refl[..., 1], refl[..., 0]) * 0.95
    meio = LUZ + v
    meio /= np.linalg.norm(meio)
    cor = cor + (np.clip((n * meio).sum(-1), 0, 1) ** 80)[..., None] * 0.9
    return cor


def texto_mascaras(texto, tam, lado_ss, dy=0):
    f = fonte(tam * SS)
    m = Image.new("L", (lado_ss, lado_ss), 0)
    ImageDraw.Draw(m).text((lado_ss / 2, lado_ss / 2 + dy), texto, font=f, anchor="mm", fill=255)
    return np.asarray(m).astype(np.float64) / 255, f


def botao(texto, tinta, aceso):
    x, y = grade(LADO)
    afunda = 0.03 if aceso else 0.0
    y2 = y - afunda
    d = np.hypot(x, y2)
    n = x.shape[0]
    img = np.zeros((n, n, 4))
    # sombra
    s = Image.fromarray((np.clip(1 - smooth(0.92, 1.02, np.hypot(x, y - 0.09)), 0, 1) * 255).astype(np.uint8), "L")
    s = s.filter(ImageFilter.GaussianBlur(R * SS * (0.07 if aceso else 0.12)))
    sa = np.asarray(s).astype(np.float64) / 255 * (0.55 if not aceso else 0.35)
    img = sobrepor(img, camada(np.zeros(3), sa))
    if aceso:  # halo na cor
        halo = np.exp(-((d - 1.0) / 0.22) ** 2) * 0.85 + np.clip(1 - d, 0, 1) * 0.2
        img = sobrepor(img, camada(tinta, np.clip(halo, 0, 1) * (d > 0.7)))
    # aro cromado de 0,82 a 1,0
    aro_in, aro_out = 0.82, 1.0
    t = (d - (aro_in + aro_out) / 2) / ((aro_out - aro_in) / 2)
    dx, dy = x / (d + 1e-9), y2 / (d + 1e-9)
    cor_aro = cromo(x, y2, np.clip(t, -1, 1), dx, dy)
    if aceso:
        cor_aro = cor_aro * 0.75 + tinta * 0.35
    mask_aro = smooth(aro_in - 0.012, aro_in + 0.004, d) * (1 - smooth(aro_out - 0.008, aro_out + 0.006, d))
    # vidro dentro
    rv = aro_in
    cor_v, _ = cupula(x, y2, rv, tinta, aceso, np.clip(d / rv, 0, 1))
    mask_v = 1 - smooth(rv - 0.01, rv + 0.004, d)
    img = sobrepor(img, camada(cor_v, mask_v * 0.94))
    # sulco escuro entre vidro e aro
    sulco = np.exp(-((d - aro_in) / 0.012) ** 2) * 0.8
    img = sobrepor(img, camada(np.zeros(3), sulco))
    img = sobrepor(img, camada(cor_aro, mask_aro))
    # texto com relevo: extrusão escura, contorno, preenchimento em degradê, reflexo no alto
    if texto:
        tam = R * (0.78 if len(texto) <= 2 else 0.58)
        off = int(afunda * R * SS)
        prof = int(R * SS * 0.045)
        ext = np.zeros((n, n))
        for k in range(prof, 0, -1):
            mk, _ = texto_mascaras(texto, tam, n, off + k)
            ext = np.maximum(ext, mk)
        mt, f = texto_mascaras(texto, tam, n, off)
        contorno = np.asarray(Image.fromarray((mt * 255).astype(np.uint8)).filter(ImageFilter.MaxFilter(2 * int(R * SS * 0.03) + 1))).astype(np.float64) / 255
        img = sobrepor(img, camada(np.array([0.02, 0.02, 0.03]), np.maximum(contorno, ext) * 0.92))
        img = sobrepor(img, camada(tinta * 0.35, ext * (1 - mt) * 0.9))
        topo = y2.min()
        grad = np.clip((y2 + 0.32) / 0.64, 0, 1)[..., None]  # claro em cima, prata embaixo
        claro = np.array([1.0, 1.0, 1.0]) if not aceso else np.array([1.0, 0.97, 0.9])
        prata = np.array([0.62, 0.64, 0.70]) if not aceso else tinta * 0.6 + 0.4
        cor_t = claro * (1 - grad) + prata * grad
        faixa = (np.abs(y2 - 0.02) < 0.035)[..., None] * 0.25  # linha de reflexo cortando as letras
        cor_t = cor_t * (1 - faixa) + faixa
        img = sobrepor(img, camada(cor_t, mt))
        if aceso:
            brilho_t = np.asarray(Image.fromarray((mt * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(R * SS * 0.05))).astype(np.float64) / 255
            img = sobrepor(img, camada(tinta, brilho_t * 0.45 * (1 - mt)))
    return para_imagem(img)


def octogono_d(x, y):
    """'Raio' de um octógono regular (vértices a 22,5°): max das projeções nas 8 normais das faces."""
    m = np.zeros_like(x)
    for i in range(8):
        a = math.radians(-90 + 45 * i)
        m = np.maximum(m, x * math.cos(a) + y * math.sin(a))
    return m / math.cos(math.radians(22.5))


def dpad(setor):
    x, y = grade(LADO)
    n = x.shape[0]
    img = np.zeros((n, n, 4))
    d = octogono_d(x, y)
    s = Image.fromarray((np.clip(1 - smooth(0.93, 1.0, octogono_d(x, y - 0.06)), 0, 1) * 255).astype(np.uint8), "L")
    s = s.filter(ImageFilter.GaussianBlur(R * SS * 0.1))
    img = sobrepor(img, camada(np.zeros(3), np.asarray(s).astype(np.float64) / 255 * 0.55))
    # aro cromado octogonal (0,88..1,0): normal na direção da face mais próxima
    ang = np.arctan2(y, x)
    face = np.round((ang + math.pi / 2) / (math.pi / 4)) * (math.pi / 4) - math.pi / 2
    fx, fy = np.cos(face), np.sin(face)
    aro_in = 0.88
    t = (d - 0.94) / 0.06
    cor_aro = cromo(x, y, np.clip(t, -1, 1), fx, fy)
    mask_aro = smooth(aro_in - 0.01, aro_in + 0.004, d) * (1 - smooth(0.993, 1.006, d))
    # vidro do miolo
    rd = np.hypot(x, y)
    cor_v, _ = cupula(x, y, aro_in, np.array([0.35, 0.55, 0.9]), False, np.clip(d / aro_in, 0, 1))
    img = sobrepor(img, camada(cor_v, (1 - smooth(aro_in - 0.01, aro_in + 0.004, d)) * 0.92))
    # setor aceso
    if setor >= 0:
        a_sec = math.radians(-90 + 45 * setor)
        dif = np.angle(np.exp(1j * (ang - a_sec)))
        fatia = (1 - smooth(math.radians(19), math.radians(23.5), np.abs(dif))) * smooth(0.22, 0.3, rd) * (1 - smooth(aro_in - 0.04, aro_in, d))
        tinta = np.array([1.0, 0.55, 0.15])
        img = sobrepor(img, camada(tinta * 1.15 + 0.1, fatia * 0.7))
        borda_luz = np.asarray(Image.fromarray((fatia * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(R * SS * 0.06))).astype(np.float64) / 255
        img = sobrepor(img, camada(tinta, borda_luz * 0.5))
    # divisões dos 8 setores
    div = np.zeros_like(x)
    for i in range(8):
        a = math.radians(-90 + 22.5 + 45 * i)
        dist = np.abs(-math.sin(a) * x + math.cos(a) * y)
        along = math.cos(a) * x + math.sin(a) * y
        div = np.maximum(div, np.exp(-(dist / 0.012) ** 2) * (along > 0.3) * (d < aro_in - 0.03))
    img = sobrepor(img, camada(np.zeros(3), div * 0.6))
    # setas cromadas em relevo nas 4 direções
    for i in range(4):
        a = math.radians(-90 + 90 * i)
        cx, cy = math.cos(a) * 0.6, math.sin(a) * 0.6
        # triângulo apontando para fora
        px, py = x - cx, y - cy
        u = px * math.cos(a) + py * math.sin(a)       # ao longo
        v = -px * math.sin(a) + py * math.cos(a)      # transversal
        tri = (u < 0.15) & (u > -0.11) & (np.abs(v) < (0.15 - u) * 0.85)
        tri_f = np.asarray(Image.fromarray((tri * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(SS))).astype(np.float64) / 255
        aceso = setor in (2 * i, (2 * i + 1) % 8, (2 * i - 1) % 8)
        # metal escovado: claro em cima, mais escuro embaixo, com um fio de luz
        g = np.clip((y + 0.7) / 1.4, 0, 1)[..., None]
        cor_seta = np.array([0.97, 0.98, 1.0]) * (1 - g) + np.array([0.55, 0.57, 0.63]) * g
        cor_seta = cor_seta + (np.exp(-((v / 0.02) ** 2)) * (u > -0.08) * 0.15)[..., None]
        if aceso:
            cor_seta = cor_seta * 0.5 + np.array([1.0, 0.7, 0.35]) * 0.7
        sombra_seta = np.asarray(Image.fromarray((tri * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(SS * 4))).astype(np.float64) / 255
        img = sobrepor(img, camada(np.zeros(3), np.roll(sombra_seta, SS * 4, axis=0) * 0.6))
        img = sobrepor(img, camada(cor_seta, tri_f))
    # pino central cromado
    t_c = np.clip(rd / 0.17, 0, 1)
    cor_c = cromo(x, y, t_c, x / (rd + 1e-9), y / (rd + 1e-9))
    img = sobrepor(img, camada(np.zeros(3), np.exp(-((rd - 0.18) / 0.03) ** 2) * 0.7))
    img = sobrepor(img, camada(cor_c, 1 - smooth(0.165, 0.175, rd)))
    img = sobrepor(img, camada(cor_aro, mask_aro))
    return para_imagem(img)


TINTAS = {"LP": (0.25, 0.75, 1.0), "LK": (0.25, 0.75, 1.0), "MP": (1.0, 0.68, 0.18), "MK": (1.0, 0.68, 0.18),
          "HP": (1.0, 0.25, 0.2), "HK": (1.0, 0.25, 0.2), "3P": (0.75, 0.4, 1.0), "3K": (0.75, 0.4, 1.0),
          "TAG": (0.35, 1.0, 0.55)}


def main():
    saida = sys.argv[1] if len(sys.argv) > 1 else "android/app/src/main/assets/luta"
    os.makedirs(saida, exist_ok=True)
    for nome, t in TINTAS.items():
        for aceso in (0, 1):
            botao(nome, np.array(t), bool(aceso)).save(os.path.join(saida, f"{nome.lower()}_{aceso}.png"), optimize=True)
            print(nome, aceso)
    dpad(-1).save(os.path.join(saida, "dpad.png"), optimize=True)
    for s in range(8):
        dpad(s).save(os.path.join(saida, f"dpad_{s}.png"), optimize=True)
    print("dpad ok")


if __name__ == "__main__":
    main()

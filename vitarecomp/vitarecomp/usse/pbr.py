"""Variantes de efeito dos fragment shaders traduzidos: a água nova do GoW2 (.agua) e as partículas suaves (.suave).

O shader original roda inteiro e o fim ganha o efeito. A posição do pixel em espaço de câmera é reconstruída de
gl_FragCoord (x, y, profundidade) com a inversa de g_Projection, que o runtime já combina com o viewport
(params[0..15]); a normal geométrica sai das derivadas da posição.

Contrato com o renderizador (gxm_vk.cpp), além do contrato do translate.py:
  set 3: bindings 0 e 1 = mapas neutros (declarados, não lidos), 2 = cópia da cena (água), 3 = profundidade da cena;
  set 4: binding 0 = storage buffer de floats por desenho (layout em PARAMS abaixo).
"""
from . import spirv as S

OpFNegate, OpFAdd, OpFSub, OpFMul, OpFDiv = 127, 129, 131, 133, 136
OpSelect, OpFOrdEqual, OpFOrdLessThan = 169, 180, 184
OpDPdx, OpDPdy = 207, 208
G_FABS, G_POW, G_SQRT, G_INVSQRT, G_FMIN, G_FMAX, G_FCLAMP, G_FMIX, G_SMOOTHSTEP, G_EXP2 = 4, 26, 31, 32, 37, 40, 43, 46, 49, 29
G_SIN, G_COS = 13, 14

# Layout do buffer de parâmetros (índice do float). O runtime preenche (hle_gxm.cpp, pbr_params).
PARAMS = dict(
    screen_to_view=0,  # mat4 coluna a coluna: (fragx, fragy, fragz, 1) -> câmera (homogêneo)
    l0_dir=16, l0_col=20,  # luz 0: direção PARA a luz em espaço de câmera; cor
    l1_dir=24, l1_col=28,  # luz 1
    ambient=32,            # rgb
    sky=44, ground=48,     # cores do ambiente (lineares)
    up=52,                 # "para cima" em espaço de câmera
    # Luz-chave (nas sobras .w dos vec4 acima): a luz do cenário do GoW vem assada nos vértices; a luz-chave fixa
    # (espaço de câmera) dá o brilho do sol na água, na escala da luz assada do lugar
    key_x=19, key_y=23, key_z=27,  # direção PARA a luz-chave
    key_spec=35,           # brilho da luz-chave
    # Água (variante .agua, docs/agua-gow2.md): x modo (1 = mistura normal/opaca, 2 = somada à tela), y tempo em
    # segundos, z força das ondas, w frequência (ondas por unidade de UV da textura)
    agua_a=56,
    agua_b=60,             # x força do reflexo, y brilho do sol, z intensidade da cor original, w reserva
    agua_c=64,             # x 1/largura e y 1/altura do alvo (pixels da GPU), z força da refração, w cáusticas
    agua_d=68,             # x profundidade (absorção), y espuma na borda, z ondas miúdas, w reserva
    view_to_screen=72,     # mat4 coluna a coluna: câmera -> pixel (homogêneo); a inversa de screen_to_view (reflexo)
    agua_e=88,             # x e y reserva, z 1 = há a matriz do mundo, w reserva
    agua_w=92,             # mat4 coluna a coluna: câmera -> mundo (as ondas ficam presas ao mundo, não à UV da malha)
)
PARAM_FLOATS = 108
PBR_SETS = (3, 4)
DIFFUSE_SAMPLER = "sTextureSampler"


def diffuse_resource(prog):
    """Recurso (binding) da textura difusa, ou None se o programa não serve para as variantes de efeito."""
    if not prog.fragment:
        return None
    res = [q["resource"] for q in prog.params if q["category"] == 2 and q["name"] == DIFFUSE_SAMPLER]
    if not res:
        return None
    for inp in prog.frag_inputs or []:
        if inp["kind"] == "tex" and inp["sampler"] == res[0] and inp["proj"] is None and inp["coord"] <= 9:
            return res[0]
    return None


class V:
    """Vetor de 1 a 4 componentes float (ids SPIR-V). Os operadores emitem as instruções."""

    def __init__(self, m, ids):
        self.m, self.c = m, list(ids)

    def __len__(self):
        return len(self.c)

    def __getattr__(self, name):
        if name and set(name) <= set("xyzw") and len(name) <= 4:
            return V(self.m, [self.c["xyzw".index(ch)] for ch in name])
        raise AttributeError(name)

    def _bin(self, other, op, rev=False):
        a, b = self, self.m.lift(other)
        if rev:
            a, b = b, a
        return self.m.zipmap(lambda x, y: self.m.emit(op, x, y), a, b)

    def __add__(self, o): return self._bin(o, OpFAdd)
    def __radd__(self, o): return self._bin(o, OpFAdd, True)
    def __sub__(self, o): return self._bin(o, OpFSub)
    def __rsub__(self, o): return self._bin(o, OpFSub, True)
    def __mul__(self, o): return self._bin(o, OpFMul)
    def __rmul__(self, o): return self._bin(o, OpFMul, True)
    def __truediv__(self, o): return self._bin(o, OpFDiv)
    def __rtruediv__(self, o): return self._bin(o, OpFDiv, True)
    def __neg__(self): return V(self.m, [self.m.emit(OpFNegate, x) for x in self.c])


class Math:
    """Funções vetoriais sobre o Builder do tradutor (escalares por componente, como o resto do tradutor)."""

    def __init__(self, tr):
        self.tr, self.b, self.f32 = tr, tr.b, tr.f32

    def emit(self, op, *args):
        return self.b.emit(op, self.f32, *args)

    def const(self, *vals):
        return V(self, [self.tr.const(v) for v in vals])

    def lift(self, o):
        return o if isinstance(o, V) else self.const(o)

    def vec(self, *parts):
        ids = []
        for p in parts:
            ids += self.lift(p).c
        return V(self, ids)

    def zipmap(self, fn, *vs):
        n = max(len(v) for v in vs)
        comps = [v.c if len(v) == n else v.c * n if len(v) == 1 else None for v in vs]
        if any(c is None for c in comps):
            raise ValueError("tamanhos incompatíveis")
        return V(self, [fn(*args) for args in zip(*comps)])

    def ext(self, code, *vs):
        vs = [self.lift(v) for v in vs]
        return self.zipmap(lambda *a: self.b.emit(S.OpExtInst, self.f32, self.tr.glsl, code, *a), *vs)

    def dot(self, a, b):
        p = a * b
        acc = V(self, p.c[:1])
        for k in range(1, len(p)):
            acc = acc + V(self, [p.c[k]])
        return acc

    def rsqrt(self, x): return self.ext(G_INVSQRT, x)
    def sqrt(self, x): return self.ext(G_SQRT, x)
    def max(self, a, b): return self.ext(G_FMAX, a, b)
    def min(self, a, b): return self.ext(G_FMIN, a, b)
    def clamp(self, x, lo, hi): return self.ext(G_FCLAMP, x, lo, hi)
    def saturate(self, x): return self.clamp(x, 0.0, 1.0)
    def mix(self, a, b, t): return self.ext(G_FMIX, a, b, t)
    def pow(self, a, b): return self.ext(G_POW, a, b)
    def smoothstep(self, e0, e1, x): return self.ext(G_SMOOTHSTEP, e0, e1, x)
    def exp2(self, x): return self.ext(G_EXP2, x)
    def sin(self, x): return self.ext(G_SIN, x)
    def cos(self, x): return self.ext(G_COS, x)
    def abs(self, x): return self.ext(G_FABS, x)

    def normalize(self, v):
        return v * self.rsqrt(self.max(self.dot(v, v), 1e-30))

    def cross(self, a, b):
        return self.vec(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x)

    def dfdx(self, v): return V(self, [self.emit(OpDPdx, x) for x in v.c])
    def dfdy(self, v): return V(self, [self.emit(OpDPdy, x) for x in v.c])

    def less(self, a, b):
        return self.b.emit(OpFOrdLessThan, self.tr.boolt, self.lift(a).c[0], self.lift(b).c[0])

    def equal(self, a, b):
        return self.b.emit(OpFOrdEqual, self.tr.boolt, self.lift(a).c[0], self.lift(b).c[0])

    def select(self, cond, a, b):
        return self.zipmap(lambda x, y: self.emit(OpSelect, cond, x, y), self.lift(a), self.lift(b))

    def luminance(self, c):
        return self.dot(c, self.const(0.2126, 0.7152, 0.0722))

    def srgb_to_linear(self, c):
        return self.pow(self.max(c, 0.0), 2.2)

    def linear_to_srgb(self, c):
        return self.pow(self.max(c, 0.0), 1.0 / 2.2)

    def from_vec4(self, vid, n=4):
        return V(self, [self.b.emit(S.OpCompositeExtract, self.f32, vid, k) for k in range(n)])

    def sample(self, var, uv):
        b = self.b
        img = b.load(b.sampled_image(), var)
        coord = b.emit(S.OpCompositeConstruct, self.tr.v2, *uv.c[:2])
        return self.from_vec4(b.emit(S.OpImageSampleImplicitLod, self.tr.v4, img, coord))


class PbrEmitter:
    """Prólogo (derivadas e mapas, em fluxo uniforme, antes de qualquer kill) e epílogo (a luz)."""

    def __init__(self, tr, ifaces, fragcoord_var, texel, coord, agua=False, suave=False):
        self.tr, self.b, self.m = tr, tr.b, Math(tr)
        self.agua, self.suave = agua, suave
        b = self.b
        self.texel, self.coord = texel, coord
        self.fragcoord = fragcoord_var
        simg = b.sampled_image()
        d3d = tr.d3d  # Direct3D 11: registradores t/s 14 e 15, parâmetros em t22 (translate.py, D3D_*)
        self.normal_map = b.variable(simg, S.SCUniformConstant, "pbr_normal")
        b.decorate(self.normal_map, S.DecDescriptorSet, 0 if d3d else PBR_SETS[0])
        b.decorate(self.normal_map, S.DecBinding, 14 if d3d else 0)
        self.orm_map = b.variable(simg, S.SCUniformConstant, "pbr_orm")
        b.decorate(self.orm_map, S.DecDescriptorSet, 0 if d3d else PBR_SETS[0])
        b.decorate(self.orm_map, S.DecBinding, 15 if d3d else 1)
        if suave:  # partículas suaves: só a profundidade da cena, set 3 binding 3
            self.prof = b.variable(simg, S.SCUniformConstant, "suave_prof")
            b.decorate(self.prof, S.DecDescriptorSet, 0 if d3d else PBR_SETS[0])
            b.decorate(self.prof, S.DecBinding, 12 if d3d else 3)
        if agua:  # água: cópia da cena já desenhada (refração), set 3 binding 2
            self.cena = b.variable(simg, S.SCUniformConstant, "agua_cena")
            b.decorate(self.cena, S.DecDescriptorSet, 0 if d3d else PBR_SETS[0])
            b.decorate(self.cena, S.DecBinding, 13 if d3d else 2)
            self.prof = b.variable(simg, S.SCUniformConstant, "agua_prof")  # profundidade da cena, binding 3
            b.decorate(self.prof, S.DecDescriptorSet, 0 if d3d else PBR_SETS[0])
            b.decorate(self.prof, S.DecBinding, 12 if d3d else 3)
        rta = b.runtime_array(tr.f32, 4)
        st = b.struct("pbr_params", rta)
        b.decorate(st, S.DecBlock)
        b.member_decorate(st, 0, S.DecOffset, 0)
        self.params = b.variable(st, S.SCStorageBuffer, "pbr_params")
        b.decorate(self.params, S.DecDescriptorSet, 0 if d3d else PBR_SETS[1])
        b.decorate(self.params, S.DecBinding, 22 if d3d else 0)
        b.decorate(self.params, S.DecNonWritable)

    def param(self, name, n=1, k=0):
        b, tr = self.b, self.tr
        base = PARAMS[name] + k
        ids = []
        for i in range(n):
            at = b.const(tr.i32, base + i)
            if tr.d3d:
                at = b.emit(S.OpIAdd, tr.i32, at, tr.dbase["p"])
            ptr = b.chain(S.SCStorageBuffer, tr.f32, self.params, b.const(tr.i32, 0), at)
            ids.append(b.load(tr.f32, ptr))
        return V(self.m, ids)

    def prologue(self):
        m = self.m
        fc = m.from_vec4(self.b.load(self.tr.v4, self.fragcoord), 3)
        self.fc = fc
        # Posição em espaço de câmera: params[0..15] já leva o pixel (com escala e meio pixel do
        # viewport) ao NDC do GXM e o NDC à câmera.
        cols = [self.param("screen_to_view", 4, 4 * j) for j in range(4)]
        self.cols = cols
        ph = cols[0] * fc.x + cols[1] * fc.y + cols[2] * fc.z + cols[3]
        self.P = ph.xyz / ph.w
        if self.suave:  # partícula: só a posição do pixel (é barata, há muita sobreposição)
            return
        self.uv = m.from_vec4(self.coord, 2)
        dp1, dp2 = m.dfdx(self.P), m.dfdy(self.P)
        ng = m.normalize(m.cross(dp1, dp2))
        if self.agua:
            # água: as ondas ficam presas ao MUNDO (a posição do pixel levada da câmera para o mundo, no plano da
            # superfície), não à UV da malha. A piscina é feita de vários pedaços, cada um com a sua UV: pela UV a onda
            # mudava de tamanho e de direção em cada pedaço (os quadrados) e era esticada (as facetas, o ar de plástico).
            # Sem a matriz do mundo (agua_e.z = 0) fica a UV.
            E = self.param("agua_e", 4)
            Wm = [self.param("agua_w", 4, 4 * j) for j in range(4)]
            wp = Wm[0] * self.P.x + Wm[1] * self.P.y + Wm[2] * self.P.z + Wm[3]
            nw = m.abs(Wm[0] * ng.x + Wm[1] * ng.y + Wm[2] * ng.z)
            # o plano da superfície: os dois eixos do mundo que não são o da normal
            y_cima = m.less(m.max(nw.x, nw.z), nw.y)
            z_cima = m.less(m.max(nw.x, nw.y), nw.z)
            c1 = m.select(y_cima, wp.x, m.select(z_cima, wp.x, wp.y))
            c2 = m.select(y_cima, wp.z, m.select(z_cima, wp.y, wp.z))
            tem_mundo = m.less(0.5, E.z)
            self.uv = m.vec(m.select(tem_mundo, c1 * (1.0 / 300.0), self.uv.x), m.select(tem_mundo, c2 * (1.0 / 300.0), self.uv.y))
        duv1, duv2 = m.dfdx(self.uv), m.dfdy(self.uv)
        # Cotangent frame com a normal crua (não orientada): T e B saem como dP/du e dP/dv qualquer
        # que seja o sentido do eixo y da tela.
        dp2perp, dp1perp = m.cross(dp2, ng), m.cross(ng, dp1)
        t = dp2perp * duv1.x + dp1perp * duv2.x
        bt = dp2perp * duv1.y + dp1perp * duv2.y
        inv = m.rsqrt(m.max(m.max(m.dot(t, t), m.dot(bt, bt)), 1e-30))
        self.T, self.B = t * inv, bt * inv
        self.V = m.normalize(-self.P)
        self.Ng = m.select(m.less(m.dot(ng, self.V), 0.0), -ng, ng)
    def epilogue(self, color_id):
        if self.suave:
            return self.epilogue_suave(color_id)
        if self.agua:
            return self.epilogue_agua(color_id)
        raise ValueError("variante de efeito sem água nem partícula")


def _epilogue_agua(self, color_id):
    """Água: o shader original roda inteiro (cor, textura, transparência e névoa do jogo) e o fim ganha a superfície
    física (docs/agua-gow2.md). Técnicas de água de tempo real: ondas procedurais presas ao mundo, Fresnel de Schlick (F0 0,02),
    brilho do sol concentrado (GGX), reflexo do céu com horizonte, refração da cena de trás com a correção do que está
    na frente da água, espessura pela profundidade da cena (absorção de Beer-Lambert: o vermelho some primeiro) e
    espuma onde a água é rasa."""
    m = self.m
    c = m.from_vec4(color_id)
    A, Bq = self.param("agua_a", 4), self.param("agua_b", 4)
    Cq, Dq = self.param("agua_c", 4), self.param("agua_d", 4)
    uv = self.uv * A.w
    t = A.y
    duv = m.abs(m.dfdx(uv)) + m.abs(m.dfdy(uv))
    px = m.max(duv.x, duv.y)  # tamanho do pixel na UV: apaga as ondas menores que um pixel
    # Ondas procedurais, sem textura (não há emenda nem repetição): cada onda tem a crista pontuda de exp(sin(x) - 1)
    # e arrasta um pouco o ponto onde a seguinte é lida, então as cristas se juntam e se partem como numa água de
    # verdade em vez de formar um padrão regular. Uma direção diferente por onda (passo de ~1232 rad), a frequência
    # sobe e o peso cai a cada uma; as que ficam menores que um pixel somem (sem cintilar). A inclinação é a soma das
    # derivadas; o arrasto entra só na posição.
    import math
    p = uv
    f, peso, vel, ang = 6.0, 1.0, 1.0, 0.0
    gx = gy = hm = None
    soma = 0.0
    for n in range(14):
        dx, dy = math.sin(ang), math.cos(ang)
        x = (p.x * dx + p.y * dy) * f + t * (math.sqrt(f) * 0.85 * vel) + n * 0.37
        sx = m.sin(x)
        onda = m.exp2((sx - 1.0) * 1.4427)
        dfase = onda * m.cos(x)  # d(onda)/dx
        aa = m.saturate(1.0 - px * (f * 0.33))
        h = onda * (peso * aa)
        g = dfase * (peso * f) * aa
        gx = g * dx if gx is None else gx + g * dx
        gy = g * dy if gy is None else gy + g * dy
        hm = h if hm is None else hm + h
        soma += peso
        # arrasto: o ponto da próxima anda contra a inclinação desta (em UV: 0,38 do comprimento da primeira onda)
        arr = dfase * (peso * 0.063)
        p = m.vec(p.x - arr * dx, p.y - arr * dy)
        ang += 1232.399963
        f *= 1.3
        vel *= 1.04
        peso *= 0.74
    hm = hm * (2.0 / soma) - 0.6  # altura em torno de 0, faixa ~[-0.6, 1]: a espuma procedural usa
    dist = m.sqrt(m.dot(self.P, self.P))
    # longe, a câmera vê a água rasante e as ondas viram um brilho só: a força cai pouco (no GoW a câmera fica longe)
    forca = A.z * m.clamp(1.0 / (1.0 + dist * 0.0003), 0.45, 1.0) * 0.012
    tex_x, tex_y = gx * 0.05, gy * 0.05  # inclinação crua em ~[-1, 1]: as cáusticas
    gx, gy = gx * forca, gy * forca
    N = m.normalize(self.Ng - (self.T * gx + self.B * gy))
    Vv = self.V
    superficie = m.less(2.5, A.x)
    NoV = m.max(m.dot(N, Vv), 1e-3)
    F = m.pow(1.0 - NoV, 5.0) * 0.98 + 0.02

    lights = [(m.normalize(self.param("l0_dir", 3)), self.param("l0_col", 3)),
              (m.normalize(self.param("l1_dir", 3)), self.param("l1_col", 3))]
    texel = m.from_vec4(self.texel)
    albedo = m.srgb_to_linear(texel.xyz)
    orig = m.srgb_to_linear(m.saturate(c.xyz))
    # luz do lugar: a que o jogo pôs na água (cor original / textura); num lugar escuro a água reflete escuro
    local = m.clamp(m.luminance(m.min(orig / m.max(albedo, 0.03), 3.0)), 0.0, 1.2)

    R = N * (2.0 * NoV) - Vv
    up = self.param("up", 3)
    sky, ground = self.param("sky", 3), self.param("ground", 3)
    horiz = m.smoothstep(-0.08, 0.45, m.dot(R, up))
    env = m.mix(ground, sky, horiz * horiz * (3.0 - 2.0 * horiz)) * local

    # brilho do sol concentrado: GGX de rugosidade 0,045 nas luzes do desenho e na luz-chave
    a2 = 0.045 ** 4
    Lk = m.normalize(m.vec(self.param("key_x"), self.param("key_y"), self.param("key_z")))
    spec = m.const(0.0, 0.0, 0.0)
    key_col = m.vec(local, local, local) * self.param("key_spec")
    for L, col in lights + [(Lk, key_col)]:
        H = m.normalize(Vv + L)
        NoL = m.max(m.dot(N, L), 0.0)
        NoH = m.max(m.dot(N, H), 0.0)
        d = NoH * NoH * (a2 - 1.0) + 1.0
        D = m.min(a2 / (3.14159265 * d * d), 1500.0)
        spec = spec + col * (D * NoL * 0.25)
    spec = spec * F * Bq.y

    orig = orig * Bq.z
    tinta = m.mix(m.const(1.0, 1.0, 1.0), albedo / m.max(m.luminance(albedo), 0.05), 0.35)
    refl = env * tinta * Bq.x
    soma = orig * (1.0 - F * 0.4) + refl * (F * 0.6) + spec   # água somada à tela (camadas de cima)
    normal = m.mix(orig, refl, F * 0.85) + spec                # mistura normal (ou opaca)
    aditivo = m.less(1.5, A.x)
    rgb = m.select(aditivo, soma, normal)
    a0 = V(m, c.c[3:4])
    alfa = m.select(aditivo, a0, m.saturate(a0 + (F * 0.6) * (1.0 - a0)))

    # ---- superfície (modo 3): a cena de trás refratada, com espessura, absorção e espuma
    inclina = N - self.Ng
    perto = m.clamp(1500.0 / (dist + 500.0), 0.35, 1.0)
    du = inclina.x * (Cq.z * perto)
    dv = inclina.y * (Cq.z * perto)
    su0, sv0 = self.fc.x * Cq.x, self.fc.y * Cq.y
    su, sv = m.saturate(su0 + du), m.saturate(sv0 - dv)
    cols = self.cols

    def ponto(fx, fy, z):  # pixel (no tamanho da cópia) e profundidade -> câmera
        ph = cols[0] * fx + cols[1] * fy + cols[2] * z + cols[3]
        return ph.xyz / ph.w

    # reflexo de verdade: o raio refletido marcha pela cena já desenhada (a cópia de cor e a de profundidade); onde ele
    # acha uma parede, uma coluna, uma lanterna, a água reflete aquilo. Onde não acha, fica o ambiente genérico.
    Mv = [self.param("view_to_screen", 4, 4 * j) for j in range(4)]
    hu, hv, achou = su0, sv0, m.const(0.0)
    passo = 9.0
    um, zero = m.const(1.0), m.const(0.0)
    for i in range(6):
        passo *= 2.2
        q = self.P + R * passo
        qh = Mv[0] * q.x + Mv[1] * q.y + Mv[2] * q.z + Mv[3]
        qx, qy = qh.x / qh.w, qh.y / qh.w
        qu, qv = qx * Cq.x, qy * Cq.y
        ps = ponto(qx, qy, m.sample(self.prof, m.vec(m.saturate(qu), m.saturate(qv))).x)
        dq, ds = m.sqrt(m.dot(q, q)), m.sqrt(m.dot(ps, ps))
        na_tela = m.select(m.less(m.abs(qu - 0.5), 0.5), um, zero) * m.select(m.less(m.abs(qv - 0.5), 0.5), um, zero) * \
            m.select(m.less(0.0, qh.w), um, zero)
        bate = m.select(m.less(ds, dq), um, zero) * m.select(m.less(dq - ds, passo * 0.6 + 20.0), um, zero) * na_tela * \
            (1.0 - achou)
        hu, hv = m.mix(hu, qu, bate), m.mix(hv, qv, bate)
        achou = m.max(achou, bate)
    borda = m.saturate(m.min(m.min(hu, 1.0 - hu), m.min(hv, 1.0 - hv)) * 10.0)
    espelho = m.srgb_to_linear(m.saturate(m.sample(self.cena, m.vec(hu, hv)).xyz))
    refl = m.mix(refl, espelho * Bq.x, achou * borda)

    zr = m.sample(self.prof, m.vec(su, sv)).x
    pr = ponto(su / Cq.x, sv / Cq.y, zr)
    # o que foi lido está na frente da água (o Kratos, a borda): sem deslocamento ali
    frente = m.less(m.sqrt(m.dot(pr, pr)), dist)
    su, sv = m.select(frente, su0, su), m.select(frente, sv0, sv)
    z0 = m.sample(self.prof, m.vec(su0, sv0)).x
    zr = m.select(frente, z0, zr)
    pr = ponto(su / Cq.x, sv / Cq.y, zr)
    espessura = m.max(m.sqrt(m.dot(pr, pr)) - dist, 0.0)
    cena = m.srgb_to_linear(m.saturate(m.sample(self.cena, m.vec(su, sv)).xyz))
    # cáusticas: a luz que as ondas concentram no fundo. As linhas saem das
    # mesmas normais das ondas (onde as inclinações se cancelam), com a borda levemente colorida; aparecem onde a
    # água tem alguma espessura e somem no fundo. Cq.w = força.
    def linhas(k):
        l1 = 1.0 - m.saturate(m.abs(tex_x + tex_y) * k)
        l2 = 1.0 - m.saturate(m.abs(tex_x - tex_y) * k)
        return l1 * l1 * l1 + l2 * l2 * l2

    caus = m.vec(linhas(5.5), linhas(6.5), linhas(7.5))
    perfil = m.smoothstep(2.0, 25.0, espessura) * m.exp2(espessura * -0.012)
    forca_c = Cq.w * perfil
    cena = cena * (caus * forca_c + 1.0)
    # Beer-Lambert: o vermelho é absorvido primeiro; nunca opaca de vez (o reflexo espelhado do jogo fica atrás)
    # leve: o jogo já pinta a cor de dentro da água (o retângulo de névoa azul) e o reflexo espelhado conta como
    # fundo; forte, a água escurecia duas vezes
    sigma = m.const(0.0021, 0.0008, 0.0005) * Dq.x
    transm = m.mix(m.const(0.8, 0.84, 0.86), m.const(1.0, 1.0, 1.0),
                   m.exp2(sigma * (espessura * -1.4427)))
    funda = m.const(0.020, 0.070, 0.085) * m.max(local, 0.25) * tinta
    corpo = cena * transm + funda * (1.0 - transm)
    corpo = m.select(aditivo, corpo + orig, m.mix(corpo, orig, a0 * 0.5))
    # espuma: onde a água é rasa (encosta no chão, na parede), desenhada pelas ondas miúdas
    raso = 1.0 - m.smoothstep(0.0, 22.0, espessura)
    # o desenho da espuma: as cristas das ondas
    desenho = m.smoothstep(0.15, 0.95, hm * 0.5 + 0.5)
    espuma = m.saturate(raso * desenho * Dq.y) * 0.85
    sup = corpo * (1.0 - F) + refl * F + spec
    sup = m.mix(sup, m.vec(local, local, local) * m.const(0.92, 0.96, 1.0), espuma)
    rgb = m.select(superficie, sup, rgb)
    alfa = m.select(superficie, m.const(1.0), alfa)
    rgb = m.saturate(m.linear_to_srgb(rgb))
    return self.b.emit(S.OpCompositeConstruct, self.tr.v4, *(rgb.c + alfa.c))


PbrEmitter.epilogue_agua = _epilogue_agua


def _epilogue_suave(self, color_id):
    """Partículas suaves (soft particles): a partícula esmaece onde encosta na geometria, pela distância até a cena
    atrás dela (profundidade da cena, set 3 binding 3). Sem isso o fogo, a fumaça e a névoa cortam o chão e as
    paredes numa linha dura. agua_a.x = distância de esmaecimento (unidades do jogo), agua_a.y = 2 na mistura somada
    (esmaece a cor), 1 na normal (esmaece a transparência)."""
    m = self.m
    c = m.from_vec4(color_id)
    A, Cq = self.param("agua_a", 4), self.param("agua_c", 4)
    zs = m.sample(self.prof, m.vec(self.fc.x * Cq.x, self.fc.y * Cq.y)).x
    cols = self.cols
    ph = cols[0] * self.fc.x + cols[1] * self.fc.y + cols[2] * zs + cols[3]
    ps = ph.xyz / ph.w
    dif = m.sqrt(m.dot(ps, ps)) - m.sqrt(m.dot(self.P, self.P))
    f = m.saturate(dif / m.max(A.x, 1e-3))
    f = f * f * (3.0 - 2.0 * f)
    somada = m.less(1.5, A.y)
    rgb = m.select(somada, c.xyz * f, c.xyz)
    alfa = m.select(somada, V(m, c.c[3:4]), V(m, c.c[3:4]) * f)
    return self.b.emit(S.OpCompositeConstruct, self.tr.v4, *(rgb.c + alfa.c))


PbrEmitter.epilogue_suave = _epilogue_suave

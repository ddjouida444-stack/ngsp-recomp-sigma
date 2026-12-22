"""Gera traducao/ptbr/ui_gem_nomes.json: os nomes de Gema com nível (Lv.N / Lv. N, EX) a partir das bases."""
import json, re, sys
BASES = {
    "Immense Power": "Força Imensa", "Iron Wall": "Muralha de Ferro", "Fortitude": "Firmeza",
    "Divine Speed": "Velocidade Divina", "Life Force": "Força Vital", "Harmonize": "Harmonia",
    "Onslaught": "Investida", "Proficiency": "Perícia", "Resolution": "Determinação", "Motivation": "Motivação",
    "Easy Input": "Comando Fácil", "Super Easy Input": "Comando Superfácil", "Cancel Assist": "Cancelamento Fácil",
    "Auto Throw Escape": "Escape Automático", "Auto Block": "Defesa Automática", "Ultimate Defense": "Defesa Suprema",
    "Life Increase": "Mais Vida", "Assault Extend": "Assault Prolongado", "Pandora Extend": "Pandora Prolongada",
    "Air Combo Assist": "Combo Aéreo Fácil", "Air Combo Defense": "Defesa de Combo Aéreo",
    "Recoverable Assist": "Dano Recuperável", "Chip Damage Boost": "Mais Dano de Defesa",
    "Boost Effect Extend": "Reforço Prolongado", "Super Boost Effect": "Super Reforço",
    "Assault Partner Assist": "Parceiro no Assault", "Counter Plus": "Contra-Ataque Plus",
}
src = json.load(open(sys.argv[1], encoding="utf-8"))
out = {}
for t in src:
    m = re.match(r"^(EX )?(.*?) Lv\.( ?)(\d)$", t)
    if m and m.group(2) in BASES:
        out[t] = (m.group(1) or "") + BASES[m.group(2)] + " Nv." + m.group(3) + m.group(4)
    elif t in BASES:
        out[t] = BASES[t]
json.dump(out, open("traducao/ptbr/ui_gem_nomes.json", "w", encoding="utf-8"), ensure_ascii=False, indent=0)
print(len(out), "nomes de Gema")

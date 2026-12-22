"""Traduz por regras os trechos repetidos da Lista de Comandos e do editor de combos.

    python tools/frases_comandos.py <pendentes.json> [<pendentes.json> ...] <saída.json>

Os nomes dos golpes ficam em inglês, como nas versões oficiais; só as indicações em volta deles mudam
("(in air)", "OR", "Stance info: ...", etc.). As tags <img ...> nunca são tocadas: as regras valem só para o
texto entre elas.
"""
import json, re, sys

R = [(re.compile(a), b) for a, b in [
    # editor de combos
    (r"^Requires 1 block of the Cross Gauge(\.?)$", r"Exige 1 bloco da Cross Gauge\1"),
    (r"^Requires (\d+) blocks of the Cross Gauge(\.?)$", r"Exige \1 blocos da Cross Gauge\2"),
    (r"^COMBO EDITOR$", "EDITOR DE COMBOS"),
    (r"^EDITOR MENU$", "MENU DO EDITOR"),
    (r"^AUTO$", "AUTO"),
    (r"^Add$", "Adicionar"),
    (r"^Cancel Edit$", "Cancelar Edição"),
    (r"^Normal Action$", "Ação Normal"),
    (r"^Techniques$", "Técnicas"),
    (r"^Stop on Block: The Quick Combo will stop if it is blocked while in progress\.$",
     "Parar na Defesa: o Combo Rápido para se for bloqueado no meio."),
    (r"^Stop on Miss: The Quick Combo will stop if it misses while in progress\.$",
     "Parar no Erro: o Combo Rápido para se errar no meio."),
    (r"^Stop on Hit: The Quick Combo will stop if it hits while in progress\.$",
     "Parar no Acerto: o Combo Rápido para se acertar no meio."),
    (r"^Enter a name for the Quick Combo\.$", "Digite um nome para o Combo Rápido."),
    (r"\(begin with standing ", "(comece em pé com "),
    (r"\(begin with forward (\w+)\)", r"(comece com \1 para frente)"),
    (r"\(begin with (\w+)\)", r"(comece com \1)"),
    (r"^Note: This move will change to (.+?) ?$", r"Obs.: Este golpe vira \1"),
    (r"^depending on the distance to the opponent\.$", "dependendo da distância do adversário."),
    (r"^Note: Follow-?up attack to (.+)", r"Obs.: Continuação de \1"),
    (r"^Note: If this move hits an opponent while they are in the air,$", "Obs.: Se este golpe acertar o adversário no ar,"),
    (r"^Note: Depending on the distance to the enemy, move will shift to (.+)",
     r"Obs.: Dependendo da distância do inimigo, o golpe vira \1"),
    (r"^Note: Will shift to (.+?) depending on the distance to the opponent\.$",
     r"Obs.: Vira \1 dependendo da distância do adversário."),
    (r"^it will shift to (.+)", r"vira \1"),
    (r"^Situational: During vertical jump only$", "Situação: Só no pulo vertical"),
    (r"^Note: If this attack hits, (.+?) will execute automatically", r"Obs.: Se este ataque acertar, sai o \1 automaticamente"),
    (r"^Note: Follow-up input for H kick$", "Obs.: Comando seguinte para o chute H"),
    (r"Situational: Only while in the air", "Situação: Só no ar"),
    (r"Situational: Only while in close quarters", "Situação: Só de perto"),
    (r"Situational: Only during forward angled jump", "Situação: Só no pulo diagonal para frente"),
    (r"Situational: Only during backward angled jump", "Situação: Só no pulo diagonal para trás"),
    (r"Situational: Only during angled jump", "Situação: Só no pulo diagonal"),
    (r"Situational: Only during vertical jump", "Situação: Só no pulo vertical"),
    (r"Situational: Only when far from opponent", "Situação: Só longe do adversário"),
    (r"Situational: Only when near opponent", "Situação: Só perto do adversário"),
    (r"Situational: Only while close to the opponent", "Situação: Só perto do adversário"),
    (r"Situational: Only at the peak of a forward angled jump", "Situação: Só no alto do pulo diagonal para frente"),
    (r"Situational: Only when down, face to the ground", "Situação: Só caído de bruços"),
    (r"Situational: Only when in possession of the knife", "Situação: Só com a faca na mão"),
    (r"Situational: Only when landing", "Situação: Só ao pousar"),
    (r"Situational: Only when standing over knife", "Situação: Só sobre a faca"),
    (r"Stance info: Only during normal, ", "Postura: Só durante normal, "),
    (r"Situational: Only during (.+)", r"Situação: Só durante \1"),
    (r"Situational: Only (.+)", r"Situação: Só \1"),
    (r"Stance info: Only during normal stance", "Postura: Só na postura normal"),
    (r"Stance info: Only during (.+?)(?: stance)?$", r"Postura: Só durante \1"),
    (r"Note: Shifts to normal stance", "Obs.: Volta à postura normal"),
    (r"Note: Shifts to (.+?)(?: stance)?$", r"Obs.: Passa para \1"),
    (r"Note: Becomes (.+?) when close to the opponent", r"Obs.: Vira \1 perto do adversário"),
    (r"Note: When the attack is successful at close range,", "Obs.: Quando o ataque acerta de perto,"),
    (r"^Follow-up attack to (.+)", r"Continuação de \1"),
    (r"^QUICK COMBOS$", "COMBOS RÁPIDOS"),
    (r"^Preset Combo$", "Combo Predefinido"),
    (r"^Custom Combo$", "Combo Personalizado"),
    (r"^Preset( \d+)?$", r"Predefinido\1"),
    (r"\(Stand\)", "(Em Pé)"),
    (r"\(Crouch\)", "(Agachado)"),
    # lista de comandos: legenda dos ícones
    (r": Charge directional buttons away from opponent", ": Segure o direcional para longe do adversário"),
    (r": Move can be Super Charged", ": O golpe aceita Super Charge"),
    (r": Move has an EX version \(consumes 1 block of the Cross Gauge\)",
     ": O golpe tem versão EX (gasta 1 bloco da Cross Gauge)"),
    # lista de comandos: frases únicas (antes das regras gerais)
    (r"Note: After this attack, if (.+?) has not been set,", r"Obs.: Após este ataque, se o \1 não estiver definido,"),
    (r"^(.+?) will be executed\.$", r"sai o \1."),
    (r"Note: After this move, if (.+?), (.+?) or (.+)$", r"Obs.: Após este golpe, se \1, \2 ou \3"),
    (r"^are not set, then (.+?) will be executed\.$", r"não estiverem definidos, sai o \1."),
    (r"\(hold down buttons after activation to cause a miss\)", "(segure os botões após ativar para errar de propósito)"),
    (r"\(press L, M, or H up to two times for followup, up to 3 times for EX\)",
     "(aperte L, M ou H até duas vezes para continuar, até 3 vezes na EX)"),
    (r"\((?:if|when) (.+?) hits or is blocked\)", r"(se o \1 acertar ou for bloqueado)"),
    (r"\(before the first hit of (.+?) hits\)", r"(antes do primeiro acerto do \1)"),
    (r"\(Cannot be used\)", "(Não pode ser usado)"),
    (r"\(while landing\)", "(ao pousar)"),
    (r"\(only when your opponent is standing\)", "(só com o adversário em pé)"),
    (r"\(only when your opponent is crouching\)", "(só com o adversário agachado)"),
    (r"\(can be special move canceled\)", "(pode ser cancelado num golpe especial)"),
    (r"\(can be performed during (.+?)\)", r"(pode ser feito durante \1)"),
    (r"\(EX version can be done with any jump\)", "(a versão EX sai com qualquer pulo)"),
    (r"\(EX version can be performed three times in sequence\)", "(a versão EX pode ser feita três vezes seguidas)"),
    (r"\(EX version can be followed up with (.+?)\)", r"(a versão EX pode seguir com \1)"),
    (r"\(at top of forward jump arc\)", "(no alto do pulo para frente)"),
    (r"\(becomes (.+?) when close\)", r"(vira \1 de perto)"),
    (r"\(follow up w/ (.+?) possible at apex of jump arc\)", r"(dá para seguir com \1 no alto do pulo)"),
    (r"\(follow up w/ (.+?) during downward arc after attack\)", r"(siga com \1 na descida após o ataque)"),
    (r"\(follow up with (.+?) during descent\)", r"(siga com \1 na descida)"),
    (r"\(follow up attack possible by tapping the Kick buttons\)", "(dá para continuar tocando os botões de Chute)"),
    (r"\(when opponent is far, (.+?) replaced with (.+?)\)", r"(com o adversário longe, o \1 vira \2)"),
    (r"\(possible to cancel during (.+?)\)", r"(pode ser cancelado durante \1)"),
    (r"\(The properties of the first (.+?) after (.+?) will change\)", r"(as propriedades do primeiro \1 após o \2 mudam)"),
    (r"\(only M or H,", "(só M ou H,"),
    (r"to increase the power of the move up to 3 levels\)", "para aumentar a força do golpe em até 3 níveis)"),
    (r"on hit to shift to a throw\)", "ao acertar para passar a um arremesso)"),
    (r"on hit or block for multiple attacks\)", "ao acertar ou ser bloqueado para vários ataques)"),
    (r"up to three times after hit for followup\)", "até três vezes após acertar para continuar)"),
    (r"before contact to go into (.+?)\)", r"antes do contato para entrar no \1)"),
    (r"^for followup attack\)", "para continuar o ataque)"),
    (r"^for throw\)", "para arremessar)"),
    (r"^for high attack,", "para ataque alto,"),
    (r"^for low\)", "para baixo)"),
    (r"^for (.+? Stance)\)", r"para a \1)"),
    (r"^to feint\)", "para fintar)"),
    (r"^to change effect,", "para mudar o efeito,"),
    (r"^to cancel$", "para cancelar"),
    (r", near opponent\)", ", perto do adversário)"),
    (r"\(after 2 successful hits\)", "(após 2 acertos)"),
    (r"\(after (.+?)\)", r"(após \1)"),
    # lista de comandos: regras gerais
    (r"\((?:in air near opponent|near opponent in air)\)", "(no ar, perto do adversário)"),
    (r"\(in air\)", "(no ar)"),
    (r"\(near opponent\)", "(perto do adversário)"),
    (r"\(far from opponent\)", "(longe do adversário)"),
    (r"\(mid-jump, near wall\)", "(no meio do pulo, perto da parede)"),
    (r"\(during forward jump\)", "(no pulo para frente)"),
    (r"\(during angled jump\)", "(no pulo diagonal)"),
    (r"\(during vertical jump\)", "(no pulo vertical)"),
    (r"\(during backward jump\)", "(no pulo para trás)"),
    (r"\(During Quick Recovery\)", "(durante a Recuperação Rápida)"),
    (r"\(only during (?:the )?normal form\)", "(só na forma normal)"),
    (r"\(only during normal stance\)", "(só na postura normal)"),
    (r"\(only during (.+?)\)", r"(só durante \1)"),
    (r"\(during (.+?)\)", r"(durante \1)"),
    (r"\(while holding knife\)", "(segurando a faca)"),
    (r"\(while jumping\)", "(pulando)"),
    (r"\(after 2 successful hits\)", "(após 2 acertos)"),
    (r"\(charge and release\)", "(carregue e solte)"),
    (r"\(if (.+?) hits\)", r"(se o \1 acertar)"),
    (r"\(when down on the ground\)", "(quando caído no chão)"),
    (r"\(when lying face down on the ground\)", "(quando caído de bruços)"),
    (r"\(can be canceled into a dash on hit or block\)", "(pode virar corrida ao acertar ou ser bloqueado)"),
    (r"\(possible to cancel into a dash\)", "(pode ser cancelado numa corrida)"),
    (r"\(only against certain attacks\)", "(só contra certos ataques)"),
    (r"\(continuously perform directional input\)", "(mova o direcional sem parar)"),
    (r"\(EX version removes mask\)", "(a versão EX tira a máscara)"),
    (r"\(when M, H or EX version hits\)", "(quando a versão M, H ou EX acerta)"),
    (r"\(can be performed three times in sequence\)", "(pode ser feito três vezes seguidas)"),
    (r"\(can be performed two times\)", "(pode ser feito duas vezes)"),
    (r"\(only when standing over knife\)", "(só sobre a faca)"),
    (r"\(only when soft landing possible\)", "(só quando der para pousar suave)"),
    (r"\(not possible when holding knife, hold", "(não dá segurando a faca; segure"),
    (r"\(not possible when holding knife\)", "(não dá segurando a faca)"),
    (r"\(press repeatedly for followup attacks\)", "(aperte várias vezes para continuar o ataque)"),
    (r"\(possible to transition to", "(pode passar para"),
    (r"simultaneously when you have Cross Gauge for EX\)", "juntos, com Cross Gauge, para EX)"),
    (r"simultaneously for EX\)", "juntos para EX)"),
    (r"after a two hit Max Level attack to modify the attack\)",
     "após um ataque de Nível Máximo de dois acertos para mudar o ataque)"),
    (r"after wall jump for followup\)", "após o pulo na parede para continuar)"),
    (r"to change attack timing, press", "para mudar o tempo do ataque, aperte"),
    (r"to change timing of dash\)", "para mudar o tempo da corrida)"),
    (r"to cancel the attack\)", "para cancelar o ataque)"),
    (r"to cancel\)", "para cancelar)"),
    (r"to change effect\)", "para mudar o efeito)"),
    (r"to transition to ", "para passar para "),
    (r"for increased power\)", "para mais força)"),
    (r"at the same time", "ao mesmo tempo"),
    (r"\(press\b", "(aperte"),
    (r"\(hold\b", "(segure"),
    (r"^hold$", "segure"),
    (r"^and\b", "e"),
    (r"^Pick up Knife$", "Pegar a Faca"),
    (r"No input", "Sem comando"),
    (r"\bOR\b", "OU"),
]]

TAG = re.compile(r"(<[^>]*>)")


def troca(t):
    partes = TAG.split(t)
    for i in range(0, len(partes), 2):  # posições pares = texto; ímpares = tags
        linhas = partes[i].split("\n")
        for j, s in enumerate(linhas):
            for rx, rep in R:
                s = rx.sub(rep, s)
            linhas[j] = s
        partes[i] = "\n".join(linhas)
    return "".join(partes)


def main():
    *ents, saida = sys.argv[1:]
    out = {}
    for p in ents:
        for t in json.load(open(p, encoding="utf-8")):
            n = troca(t)
            if n != t:
                out[t] = n
    json.dump(out, open(saida, "w", encoding="utf-8"), ensure_ascii=False, indent=0)
    print(len(out), "textos trocados ->", saida)


if __name__ == "__main__":
    main()

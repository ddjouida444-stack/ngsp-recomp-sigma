#!/usr/bin/env bash
# Publica o commit atual no GitHub (luisxl15/STREET-FIGHTER-X-TEKKEN-ANDROID-PORT, privado por enquanto).
# O repositório do GitHub é SHA-256 e este é SHA-1: o envio sai de uma cópia em build/github (SHA-256), que recebe os
# arquivos do commit atual (só o que o git rastreia: sem a chave de assinatura, sem arquivos do jogo) e acumula a
# história do GitHub. O histórico local não sobe.
#   scripts/publicar-github.sh "mensagem do commit"
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
ESP="$HERE/build/github"
URL="https://github.com/luisxl15/STREET-FIGHTER-X-TEKKEN-ANDROID-PORT.git"
MSG="${1:?mensagem do commit}"
cd "$HERE"
[ -z "$(git status --porcelain --untracked-files=no)" ] || { echo "há mudanças sem commit: faça o commit antes"; exit 1; }
if [ ! -d "$ESP/.git" ]; then
  mkdir -p "$ESP"
  git -C "$ESP" init -q --object-format=sha256 -b main
  git -C "$ESP" config core.autocrlf false
  git -C "$ESP" remote add origin "$URL"
  git -C "$ESP" fetch -q origin main 2>/dev/null && git -C "$ESP" reset -q --soft origin/main || true
fi
# a árvore do commit atual, trocada por inteiro (o que saiu daqui sai de lá também)
git -C "$ESP" rm -rq --cached . 2>/dev/null || true
find "$ESP" -mindepth 1 -maxdepth 1 ! -name .git -exec rm -rf {} +
git archive --format=tar HEAD | tar -x -C "$ESP"
git -C "$ESP" add -A
if git -C "$ESP" diff --cached --quiet 2>/dev/null; then echo "nada mudou"; exit 0; fi
git -C "$ESP" commit -q -m "$MSG"
git -C "$ESP" push -q origin main
echo "publicado: $(git -C "$ESP" log --oneline -1)"

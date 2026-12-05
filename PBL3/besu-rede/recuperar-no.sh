#!/usr/bin/env bash
# Reintegra um nó cujo histórico foi adulterado/corrompido: apaga o banco local e deixa o nó ressincronizar a cadeia
# correta a partir dos demais validadores (a chave do nó e o genesis permanecem). Uso: ./recuperar-no.sh N
set -euo pipefail
N="${1:?uso: $0 N (1..4)}"
C="besu-no$N"; V="besu-data-no$N"
docker stop "$C" >/dev/null 2>&1 || true
docker run --rm -v "$V":/d alpine sh -c 'rm -rf /d/database /d/caches'
docker start "$C" >/dev/null
echo "nó $N reiniciado sem o banco antigo; ele ressincroniza com os pares. Confira:  node verificar-nos.js <urls>"

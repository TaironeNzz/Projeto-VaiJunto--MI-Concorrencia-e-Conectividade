#!/usr/bin/env bash
# Reintegra um nó cujo histórico foi adulterado/corrompido: apaga o banco local, restaura a configuração/genesis
# oficiais e deixa o nó ressincronizar a cadeia correta a partir dos demais validadores (a chave do nó permanece).
# Uso: ./recuperar-no.sh N      (variável COMPOSE_ARQ como em adulterar-no.sh)
set -euo pipefail
cd "$(dirname "$0")"
N="${1:?uso: $0 N (1..4)}"
C="besu-no$N"; V="besu-data-no$N"; ARQ="${COMPOSE_ARQ:-docker-compose.no.yml}"
case "$ARQ" in *local*) SERV="no$N";; *) SERV="besu";; esac
MEU_IP="${MEU_IP:-$(docker inspect -f '{{range .Config.Cmd}}{{println .}}{{end}}' "$C" 2>/dev/null | sed -n 's/^--p2p-host=//p')}"
docker stop "$C" >/dev/null 2>&1 || true
docker run --rm -v "$V":/d alpine sh -c 'rm -rf /d/database /d/caches'
rm -rf "adulterado/no$N"
unset CONFIG_DIR CONFIG_NO1 CONFIG_NO2 CONFIG_NO3 CONFIG_NO4
# recria o contêiner com a configuração OFICIAL (se foi criado de outro modo, apenas religa)
NO="$N" MEU_IP="$MEU_IP" docker compose -f "$ARQ" up -d --force-recreate --no-deps "$SERV" >/dev/null 2>&1 || docker start "$C" >/dev/null
echo "nó $N reiniciado com a configuração oficial e sem o banco antigo; ele ressincroniza com os pares."
echo "Confira:  node verificar-nos.js <urls>"

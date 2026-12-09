#!/usr/bin/env bash
# Simula um nó que ADULTERA O PRÓPRIO HISTÓRICO. Rodar NO computador do nó:   ./adulterar-no.sh N [historico|disco]
#
#  historico (padrão)  O nó REESCREVE a própria cadeia desde a origem: apaga o banco e reinicia com um genesis em que
#                      um saldo foi alterado (conta inventada com 1 ETH-wei de saldo). O hash do bloco 0 muda e, como cada
#                      bloco inclui o hash do pai, TODOS os blocos seguintes seriam diferentes dos da rede.
#                      O que acontece (testado com Besu 26.2.0): os demais validadores recusam o nó (genesis diferente
#                      => 0 pares), ele não obtém as assinaturas de 2/3+ dos validadores e fica parado no bloco 0,
#                      enquanto a rede continua produzindo blocos. Nada disso depende de intervenção manual.
#  disco               Sobrescreve bytes do banco (RocksDB). ATENÇÃO: o Besu costuma tolerar isso (reaplica o log) e o nó
#                      volta normal; serve só para mostrar que corrupção acidental não vira histórico falso.
#
# Prove com:  node verificar-nos.js URL_DE_CADA_NO     (aponta o nó com histórico diferente; saída 2)
# Reintegrar: ./recuperar-no.sh N
# Variável COMPOSE_ARQ (padrão docker-compose.no.yml; use docker-compose.local.yml no ensaio com 4 nós numa máquina).
# Funciona também com 2 nós no mesmo computador: o projeto Compose e as portas do nó N são lidos do próprio contêiner.
set -euo pipefail
cd "$(dirname "$0")"
N="${1:?uso: $0 N (1..4) [historico|disco]}"; MODO="${2:-historico}"
C="besu-no$N"; V="besu-data-no$N"; ARQ="${COMPOSE_ARQ:-docker-compose.no.yml}"
case "$ARQ" in *local*) SERV="no$N"; VAR="CONFIG_NO$N";; *) SERV="besu"; VAR="CONFIG_DIR";; esac

if [ "$MODO" = "disco" ]; then
  docker stop "$C" >/dev/null
  docker run --rm -v "$V":/d alpine sh -c '
    f=$(find /d/database -type f \( -name "*.sst" -o -name "*.log" \) -size +1k 2>/dev/null | head -1)
    [ -n "$f" ] || { echo "nenhum arquivo de banco encontrado (o nó já produziu blocos?)"; exit 1; }
    dd if=/dev/urandom of="$f" bs=1 count=2048 seek=512 conv=notrunc 2>/dev/null
    echo "banco corrompido em: $f"'
  docker start "$C" >/dev/null
  echo "nó $N reiniciado com o banco corrompido; acompanhe:  docker logs -f $C"
  exit 0
fi
[ "$MODO" = "historico" ] || { echo "modo inválido: $MODO (use historico|disco)" >&2; exit 1; }

# Dados do contêiner atual, lidos ANTES de pará-lo: IP anunciado, porta P2P, porta RPC no host e nome do projeto Compose
# (necessários para recriá-lo igual; com 2 nós no mesmo computador cada um tem portas e projeto próprios).
_cmd() { docker inspect -f '{{range .Config.Cmd}}{{println .}}{{end}}' "$C" 2>/dev/null; }
MEU_IP="${MEU_IP:-$(_cmd | sed -n 's/^--p2p-host=//p')}"
P2P_PORT="${P2P_PORT:-$(_cmd | sed -n 's/^--p2p-port=//p')}"; P2P_PORT="${P2P_PORT:-30303}"
RPC_PORT="${RPC_PORT:-$(docker inspect -f '{{with index .HostConfig.PortBindings "8545/tcp"}}{{(index . 0).HostPort}}{{end}}' "$C" 2>/dev/null)}"; RPC_PORT="${RPC_PORT:-8545}"
PROJ="$(docker inspect -f '{{index .Config.Labels "com.docker.compose.project"}}' "$C" 2>/dev/null || true)"
COMPOSE=(docker compose); [ -n "$PROJ" ] && COMPOSE=(docker compose -p "$PROJ")
docker stop "$C" >/dev/null
docker run --rm -v "$V":/d alpine sh -c 'rm -rf /d/database /d/caches'      # o nó "apaga" o histórico verdadeiro...

# ...e escreve outro: copia a config e altera o genesis (acrescenta uma conta com saldo inventado).
rm -rf "adulterado/no$N"; mkdir -p "adulterado/no$N"; cp -r config/. "adulterado/no$N/"
if command -v node >/dev/null 2>&1; then
  node -e 'const f=process.argv[1],fs=require("fs");const g=JSON.parse(fs.readFileSync(f));g.alloc["00000000000000000000000000000000000000aa"]={balance:"0xde0b6b3a7640000"};fs.writeFileSync(f,JSON.stringify(g,null,2))' "adulterado/no$N/genesis.json"
else
  python3 - "adulterado/no$N/genesis.json" <<'PY'
import json,sys
g=json.load(open(sys.argv[1])); g["alloc"]["00000000000000000000000000000000000000aa"]={"balance":"0xde0b6b3a7640000"}
json.dump(g,open(sys.argv[1],"w"),indent=2)
PY
fi
export NO="$N" MEU_IP="$MEU_IP" P2P_PORT="$P2P_PORT" RPC_PORT="$RPC_PORT" "$VAR=$PWD/adulterado/no$N"
"${COMPOSE[@]}" -f "$ARQ" up -d --force-recreate --no-deps "$SERV" >/dev/null
echo "nó $N reiniciado com o histórico REESCRITO (genesis alterado). Esperado: 0 pares, parado no bloco 0, demais nós seguem."
echo "Conferir:  node verificar-nos.js <urls dos nós>     |     docker logs -f $C"
